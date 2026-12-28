// SPDX-License-Identifier: Apache-2.0
#include "pdf/interpreter.h"
#include "pdf/numeric.h"

#include <algorithm>

namespace rgui::pdf {
namespace {

using RayoMd::ExactMath::Sqrt;

// Resampled images a rendering thread keeps (an image page re-renders by blending only).
constexpr size_t kSampledBytes = 32u << 20;

} // namespace

void Interpreter::Do(std::string_view name) {
    const PdfValue* entry = nullptr;
    const PdfValue& object = Resource("XObject", name, &entry);
    const std::string_view subtype = file_.Get(object, "Subtype").Name();
    if (!entry || !object.IsStream()) {
        stats_.AddUnknown("xobject:missing");
    } else if (subtype == "Image") {
        DrawImage({entry, resources_, {}, false});
    } else if (subtype == "Form") {
        DrawForm(object, *entry);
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

void Interpreter::DrawForm(const PdfValue& form, const PdfValue& entry) {
    if (TooDeep(form)) return;
    PdfData content;
    if (!Content(entry, content)) return;
    Nest nest;
    Enter(nest, &form);
    double m[6] = {1, 0, 0, 1, 0, 0};
    PdfRect box;
    bool boxed = false;
    const PdfValue* inner = nest.resources;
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
    if (group && file_.Get(*group, "S").IsName("Transparency")) BeginGroup(*group, *inner, layer);
    Run(content.bytes, *inner);
    if (layer.begun) EndGroup(layer);
    Leave(nest);
}

// ---- shadings ------------------------------------------------------------------------

// The shading `entry` is or refers to, read once a page; nullptr, and noted, for none that can be drawn.
const Shading* Interpreter::ShadingOf(const PdfValue* entry) {
    const PdfValue* const dict = entry ? &file_.Resolve(*entry) : nullptr;
    if (!dict || !dict->IsDict()) {
        stats_.AddUnknown("shading:missing");
        return nullptr;
    }
    const auto found = shadings_.find(dict);
    if (found != shadings_.end()) return found->second.get();
    std::unique_ptr<const Shading> shading;
    const ColorSpace* const space = SpaceOf(file_.Get(*dict, "ColorSpace"));
    if (space && space->Components() > 0 && space->Kind() != ColorSpace::Family::Pattern) {
        std::string reason;
        shading = Shading::Read(file_, *entry, *space, env_.streams, work_, &reason);
        if (!reason.empty()) stats_.AddUnknown(reason);
    }
    return shadings_.emplace(dict, std::move(shading)).first->second.get();
}

// sh: the shading over all of the clip.
void Interpreter::Shade(std::string_view name) {
    if (fill_) NoteRows(-kInfinity, kInfinity);  // anywhere, for a band's index
    const PdfValue* entry = nullptr;
    Resource("Shading", name, &entry);
    const Shading* const shading = ShadingOf(entry);
    if (!shading || gs_.fill.alpha == 0) return;
    const std::unique_ptr<gfx::Shader> shader = shading->Place(gs_.ctm, canvas_.ClipBounds(), false, work_);
    if (shader) canvas_.FillClip(gfx::Paint::Shaded(*shader, gs_.fill.alpha));
}

} // namespace rgui::pdf
