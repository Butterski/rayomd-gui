// SPDX-License-Identifier: Apache-2.0
#include "pdf/interpreter.h"
#include "pdf/numeric.h"

#include <algorithm>

namespace rgui::pdf {
namespace {

using RayoMd::ExactMath::Sqrt;

constexpr int kMaxFormDepth = 16;
// Resampled images a rendering thread keeps (an image page re-renders by blending only).
constexpr size_t kSampledBytes = 32u << 20;

} // namespace

void Interpreter::Do(std::string_view name, const PdfValue& resources, int depth) {
    const PdfValue* entry = nullptr;
    const PdfValue& object = Resource(resources, "XObject", name, &entry);
    const std::string_view subtype = file_.Get(object, "Subtype").Name();
    if (!entry || !object.IsStream()) {
        stats_.AddUnknown("xobject:missing");
    } else if (subtype == "Image") {
        DrawImage({entry, &resources, {}, false});
    } else if (subtype == "Form") {
        DrawForm(object, *entry, resources, depth);
    } else {
        stats_.AddUnknown("xobject:" + std::string(subtype.empty() ? "?" : subtype));
    }
}

void Interpreter::DrawImage(const ImageSource& source) {
    const bool stencil = IsStencil(file_, source);
    if (gs_.fill.alpha == 0 || (stencil && !gs_.fill.paintable)) return;
    // Image space: row 0 at the top of the unit square, (0, 1) in user space.
    const Matrix flip{1, 0, 0, -1, 0, 1};
    const Matrix m = flip.Multiply(gs_.ctm);
    if (fill_ && !open_.empty()) NoteSquare(m);
    // Wholly outside the clip (another band of a tall page): not decoded.
    if (OutsideClip(m)) return;
    // The level whose pixels are still at least as many as the device pixels it covers, or the finest that is not too
    // large to draw.
    int width = 0, height = 0, level = 0;
    if (ImageSize(file_, source, width, height)) {
        level = ImageLevel(width, height, Sqrt(m.a * m.a + m.b * m.b), Sqrt(m.c * m.c + m.d * m.d));
        const auto pixels = [&](int at) {
            return uint64_t(gfx::ReducedSize(width, at)) * gfx::ReducedSize(height, at);
        };
        while (level < kMaxImageLevel && pixels(level) > kMaxDrawnPixels) level++;
    }
    const std::shared_ptr<const gfx::Image> image = DecodedImage(source, level);
    if (!image) return;
    if (stencil) {
        canvas_.DrawStencil(*image, m, PaintOf(gs_.fill), true);
    } else {
        DrawSampled(image, m, gs_.fill.alpha);
    }
    stats_.images++;
}

// The image at `level`, or the next one that its decoder has the size for, from the page's own, the cache or decoded
// now; nullptr, and noted, when it cannot be read.
std::shared_ptr<const gfx::Image> Interpreter::DecodedImage(const ImageSource& source, int level) {
    static_assert(kMaxImageLevel < 8, "levels fit the low bits of an aligned address");
    const uintptr_t memo = reinterpret_cast<uintptr_t>(&file_.Resolve(*source.entry)) | static_cast<uintptr_t>(level);
    if (!source.isInline) {
        const auto found = images_.find(memo);
        if (found != images_.end()) return found->second;
    }
    std::shared_ptr<const gfx::Image> image;
    std::string reason;
    bool kept = false;
    for (int at = level; at <= kMaxImageLevel; at++) {
        reason.clear();
        if (env_.images) {
            image = env_.images->Load(file_, source, &reason, at, work_, &kept);
        } else {
            auto own = std::make_shared<gfx::Image>();
            if (DecodeImage(file_, source, *own, &reason, at, work_)) image = std::move(own);
        }
        if (image || reason != "size") break;
    }
    if (work_.Stopped()) return nullptr;  // RenderPage names the limit
    if (!reason.empty()) stats_.AddUnknown("image:" + reason);  // the whole of it, or a part
    if (source.isInline) return image;
    // Kept for later uses on this page when the cache keeps it anyway, or while the page holds
    // little of its own.
    const uint64_t bytes = image ? image->pixels.size() * sizeof(uint32_t) : 0;
    if (kept || heldImageBytes_ + bytes <= RenderLimits::kHeldImageBytes) {
        if (!kept) heldImageBytes_ += bytes;
        images_.emplace(memo, image);
    }
    return image;
}

// Draws `image` through the thread's resampled copies: the samples of the same image at the
// same matrix on a page of the same size from an earlier render (an edit elsewhere on the
// page), or new ones kept for the next render.
void Interpreter::DrawSampled(const std::shared_ptr<const gfx::Image>& image, const Matrix& m, uint8_t opacity) {
    const gfx::Surface& target = canvas_.Target();
    const int top = canvas_.TargetTop();
    auto& list = s_.sampled;
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (it->surfaceWidth != target.width || it->surfaceHeight != target.height || it->surfaceTop != top ||
            !SameMatrix(it->m, m)) {
            continue;
        }
        const std::shared_ptr<const gfx::Image> held = it->image.lock();
        if (held != image) continue;
        list.splice(list.begin(), list, it);
        canvas_.DrawSamples(list.front().samples, m, opacity);
        stats_.imagesReused++;
        return;
    }
    // What the image covers, roughly: too big a copy is not worth keeping.
    const double area = (m.a < 0 ? -m.a : m.a) * (m.d < 0 ? -m.d : m.d) + (m.b < 0 ? -m.b : m.b) * (m.c < 0 ? -m.c : m.c);
    SampledImage entry;
    if (!(area < static_cast<double>(kSampledBytes / 4)) || !canvas_.SampleImage(*image, m, true, entry.samples)) {
        canvas_.DrawImage(*image, m, opacity, true);
        return;
    }
    canvas_.DrawSamples(entry.samples, m, opacity);
    entry.image = image;
    entry.m = m;
    entry.surfaceWidth = target.width;
    entry.surfaceHeight = target.height;
    entry.surfaceTop = top;
    list.push_front(std::move(entry));
    s_.sampledBytes += list.front().Bytes();
    while (s_.sampledBytes > kSampledBytes && !list.empty()) {
        s_.sampledBytes -= list.back().Bytes();
        list.pop_back();
    }
}

// Whether the unit square under `m` lies wholly outside the clip (a pixel of slack); false
// for a matrix that is not finite, which the canvas refuses itself.
bool Interpreter::OutsideClip(const Matrix& m) const {
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    for (int i = 0; i < 4; i++) {
        double x = 0, y = 0;
        m.Apply(i & 1 ? 1.0 : 0.0, i & 2 ? 1.0 : 0.0, x, y);
        if (!Finite(x) || !Finite(y)) return false;
        if (i == 0 || x < x0) x0 = x;
        if (i == 0 || x > x1) x1 = x;
        if (i == 0 || y < y0) y0 = y;
        if (i == 0 || y > y1) y1 = y;
    }
    const RectI clip = canvas_.ClipBounds();
    return x1 + 1 < clip.x0 || x0 - 1 > clip.x1 || y1 + 1 < clip.y0 || y0 - 1 > clip.y1;
}

void Interpreter::DrawForm(const PdfValue& form, const PdfValue& entry, const PdfValue& resources, int depth) {
    if (depth >= kMaxFormDepth) {
        stats_.AddUnknown("form-depth");
        return;
    }
    PdfData content;
    if (!Content(entry, content)) return;
    // The form runs in a state of its own that it cannot restore past.
    stack_.push_back(gs_);
    const size_t floor = floor_;
    const size_t ignored = ignoredSaves_;
    floor_ = stack_.size();
    ignoredSaves_ = 0;
    const Matrix tm = tm_, tlm = tlm_, base = base_;
    double m[6] = {1, 0, 0, 1, 0, 0};
    PdfRect box;
    bool boxed = false;
    const PdfValue* inner = &resources;
    const PdfValue* group = nullptr;
    for (const PdfDictEntry& e : form.Entries()) {
        switch (e.key.size()) {
            case 4: if (e.key == "BBox") boxed = file_.Rect(e.value, box); break;
            case 5: if (e.key == "Group") group = &file_.Resolve(e.value); break;
            case 6: if (e.key == "Matrix") file_.Numbers(e.value, m, 6); break;
            case 9:
                if (e.key == "Resources") {
                    const PdfValue& own = file_.Resolve(e.value);
                    if (own.IsDict()) inner = &own;
                }
                break;
            default: break;
        }
    }
    gs_.ctm = Matrix{m[0], m[1], m[2], m[3], m[4], m[5]}.Multiply(gs_.ctm);
    base_ = gs_.ctm;
    if (boxed) {
        gfx::Path clip;
        clip.AddRect(ToFloat(box.x0), ToFloat(box.y0), ToFloat(box.Width()), ToFloat(box.Height()));
        Clip(clip, gfx::FillRule::NonZero);
    }
    Group layer;
    if (group && file_.Get(*group, "S").IsName("Transparency")) BeginGroup(*group, *inner, depth, layer);
    gfx::Path path;
    std::swap(path, path_);
    const bool pendingClip = pendingClip_;
    pendingClip_ = false;
    Run(content.bytes, *inner, depth + 1);
    if (layer.begun) EndGroup(layer);
    std::swap(path, path_);
    pendingClip_ = pendingClip;
    // Back to the state before the form: past every save the form left open, then its own.
    while (stack_.size() >= floor_) {
        gs_ = stack_.back();
        stack_.pop_back();
    }
    floor_ = floor;
    ignoredSaves_ = ignored;
    PopClipsTo(gs_.clips);
    tm_ = tm;
    tlm_ = tlm;
    base_ = base;
}

// ---- shadings and patterns -----------------------------------------------------------

// The shading `entry` is or refers to, read once a page; nullptr, and noted, for none that can be drawn.
const Shading* Interpreter::ShadingOf(const PdfValue* entry, const PdfValue& resources) {
    const PdfValue* const dict = entry ? &file_.Resolve(*entry) : nullptr;
    if (!dict || !dict->IsDict()) {
        stats_.AddUnknown("shading:missing");
        return nullptr;
    }
    const auto found = shadings_.find(dict);
    if (found != shadings_.end()) return found->second.get();
    std::unique_ptr<const Shading> shading;
    const ColorSpace* const space = SpaceOf(file_.Get(*dict, "ColorSpace"), resources);
    if (space && space->Components() > 0 && space->Kind() != ColorSpace::Family::Pattern) {
        std::string reason;
        shading = Shading::Read(file_, *entry, *space, env_.streams, work_, &reason);
        if (!shading) stats_.AddUnknown(reason);
    }
    return shadings_.emplace(dict, std::move(shading)).first->second.get();
}

// sh: the shading over all of the clip.
void Interpreter::Shade(std::string_view name, const PdfValue& resources) {
    if (fill_) NoteRows(-kInfinity, kInfinity);  // anywhere, for a band's index
    const PdfValue* entry = nullptr;
    Resource(resources, "Shading", name, &entry);
    const Shading* const shading = ShadingOf(entry, resources);
    if (!shading || gs_.fill.alpha == 0) return;
    const std::unique_ptr<gfx::Shader> shader = shading->Place(gs_.ctm, canvas_.ClipBounds(), false, work_);
    if (shader) canvas_.FillClip(gfx::Paint::Shaded(*shader, gs_.fill.alpha));
}

// The pattern `name` as the ink. It lies in the space of the content that names it, whatever the CTM is.
void Interpreter::SetPattern(Ink& ink, std::string_view name, const PdfValue& resources) {
    ink.paintable = false;
    ink.pattern = nullptr;
    const PdfValue& dict = Resource(resources, "Pattern", name);
    if (file_.Get(dict, "PatternType").Int(0) != 2) {
        stats_.AddUnknown(dict.IsDict() ? "pattern:tiling" : "pattern:missing");
        return;
    }
    if (!Finite(base_.a + base_.b + base_.c + base_.d + base_.e + base_.f)) return;
    const PlaceKey key = KeyOf(dict, base_);
    auto found = patterns_.find(key);
    if (found == patterns_.end()) {
        constexpr uint64_t kUnits = 2000;  // for the room it takes, too
        if (!work_.Pay(kUnits)) return;
        double m[6] = {1, 0, 0, 1, 0, 0};
        file_.Numbers(file_.Get(dict, "Matrix"), m, 6);
        // What its own state asks for is not looked at.
        if (file_.Get(dict, "ExtGState").IsDict()) stats_.AddUnknown("pattern:ExtGState");
        PlacedPattern pattern;
        pattern.shading = ShadingOf(dict.Find("Shading"), resources);
        pattern.toDevice = Matrix{m[0], m[1], m[2], m[3], m[4], m[5]}.Multiply(base_);
        found = patterns_.emplace(key, std::move(pattern)).first;
    }
    if (!found->second.shading) return;
    ink.pattern = &found->second;
    ink.paintable = true;
}

// The pattern's shader for the whole surface; nullptr when it paints nothing.
const gfx::Shader* Interpreter::ShaderOf(PlacedPattern& pattern) {
    if (pattern.placed) return pattern.shader.get();
    pattern.shader = pattern.shading->Place(pattern.toDevice, canvas_.SurfaceBounds(), true, work_);
    pattern.placed = true;
    const size_t bytes = pattern.shader ? pattern.shader->Bytes() : 0;
    if (bytes > 0 && heldShaderBytes_ + bytes > RenderLimits::kHeldShaderBytes) {
        // The others are made again, and paid again, when they are painted with again.
        for (auto& [key, other] : patterns_) {
            if (&other == &pattern) continue;
            other.shader.reset();
            other.placed = false;
        }
        heldShaderBytes_ = 0;
    }
    heldShaderBytes_ += bytes;
    return pattern.shader.get();
}

} // namespace rgui::pdf
