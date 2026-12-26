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
        canvas_.DrawStencil(*image, m, gs_.fill.Paint(), true);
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
    const Matrix tm = tm_, tlm = tlm_;
    double m[6] = {1, 0, 0, 1, 0, 0};
    const auto& matrix = file_.Get(form, "Matrix").Array();
    if (matrix.size() == 6) {
        double read[6];
        bool ok = true;
        for (size_t i = 0; i < 6; i++) ok = ok && file_.Number(matrix[i], read[i]) && Finite(read[i]);
        if (ok) std::copy(read, read + 6, m);
    }
    gs_.ctm = Matrix{m[0], m[1], m[2], m[3], m[4], m[5]}.Multiply(gs_.ctm);
    PdfRect box;
    if (file_.Rect(file_.Get(form, "BBox"), box)) {
        gfx::Path clip;
        clip.AddRect(ToFloat(box.x0), ToFloat(box.y0), ToFloat(box.Width()), ToFloat(box.Height()));
        Clip(clip, gfx::FillRule::NonZero);
    }
    const PdfValue& own = file_.Get(form, "Resources");
    gfx::Path path;
    std::swap(path, path_);
    const bool pendingClip = pendingClip_;
    pendingClip_ = false;
    Run(content.bytes, own.IsDict() ? own : resources, depth + 1);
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
}

// ---- shadings ------------------------------------------------------------------------

// A type-2 function at input x, as a colour.
bool Interpreter::Exponential(const PdfValue& fn, double x, const ColorSpace& space, uint32_t& color) {
    double n = 1;
    file_.Number(file_.Get(fn, "N"), n);
    if (n != 1) stats_.AddUnknown("shading-exponent");
    const int comps = space.Components();
    double c0[ColorSpace::kMaxComponents] = {}, c1[ColorSpace::kMaxComponents];
    std::fill(c1, c1 + comps, 1.0);
    const auto& a0 = file_.Get(fn, "C0").Array();
    const auto& a1 = file_.Get(fn, "C1").Array();
    if ((!a0.empty() && a0.size() != static_cast<size_t>(comps)) || (!a1.empty() && a1.size() != static_cast<size_t>(comps))) {
        stats_.AddUnknown("shading:function");
        return false;
    }
    for (size_t i = 0; i < a0.size(); i++) file_.Number(a0[i], c0[i]);
    for (size_t i = 0; i < a1.size(); i++) file_.Number(a1[i], c1[i]);
    double d0 = 0, d1 = 1;
    const auto& domain = file_.Get(fn, "Domain").Array();
    if (domain.size() == 2) {
        file_.Number(domain[0], d0);
        file_.Number(domain[1], d1);
    }
    x = std::clamp(x, std::min(d0, d1), std::max(d0, d1));
    double c[ColorSpace::kMaxComponents];
    for (int i = 0; i < comps; i++) c[i] = c0[i] + x * (c1[i] - c0[i]);
    color = space.Rgb(c);
    return true;
}

// Stops of `fn` (type 2, or type 3 of type-2 functions) at function inputs.
bool Interpreter::FunctionStops(const PdfValue& fn, double t0, double t1, const ColorSpace& space, std::vector<Stop>& stops) {
    const int64_t type = file_.Get(fn, "FunctionType").Int(-1);
    Stop a{}, b{};
    if (type == 2) {
        a.x = t0;
        b.x = t1;
        if (!Exponential(fn, t0, space, a.color) || !Exponential(fn, t1, space, b.color)) return false;
        stops.push_back(a);
        stops.push_back(b);
        return true;
    }
    if (type != 3) {
        stats_.AddUnknown("shading:function");
        return false;
    }
    const auto& functions = file_.Get(fn, "Functions").Array();
    const auto& bounds = file_.Get(fn, "Bounds").Array();
    const auto& encode = file_.Get(fn, "Encode").Array();
    const auto& domain = file_.Get(fn, "Domain").Array();
    const size_t k = functions.size();
    double d0 = 0, d1 = 1;
    if (k == 0 || k > 256 || bounds.size() != k - 1 || encode.size() != 2 * k || domain.size() != 2 ||
        !file_.Number(domain[0], d0) || !file_.Number(domain[1], d1) || !(d1 > d0)) {
        stats_.AddUnknown("shading:function");
        return false;
    }
    for (size_t i = 0; i < k; i++) {
        double lo = d0, hi = d1, e0 = 0, e1 = 1;
        if (i > 0) file_.Number(bounds[i - 1], lo);
        if (i + 1 < k) file_.Number(bounds[i], hi);
        file_.Number(encode[2 * i], e0);
        file_.Number(encode[2 * i + 1], e1);
        const PdfValue& sub = file_.Resolve(functions[i]);
        if (file_.Get(sub, "FunctionType").Int(-1) != 2) {
            stats_.AddUnknown("shading:function");
            return false;
        }
        a.x = lo;
        b.x = hi;
        if (!Exponential(sub, e0, space, a.color) || !Exponential(sub, e1, space, b.color)) return false;
        stops.push_back(a);
        stops.push_back(b);
    }
    return true;
}

void Interpreter::Shade(const PdfValue& shading, const PdfValue& resources) {
    // It fills the clip: anywhere, for a band's index.
    if (fill_) NoteRows(-kInfinity, kInfinity);
    if (!shading.IsDict()) {
        stats_.AddUnknown("shading:missing");
        return;
    }
    const int64_t type = file_.Get(shading, "ShadingType").Int(0);
    if (type != 2) {
        stats_.AddUnknown("shading:" + std::to_string(type));
        return;
    }
    if (gs_.fill.alpha == 0) return;
    const auto& coords = file_.Get(shading, "Coords").Array();
    double c[4];
    if (coords.size() != 4) {
        stats_.AddUnknown("shading:coords");
        return;
    }
    for (int i = 0; i < 4; i++) {
        if (!file_.Number(coords[static_cast<size_t>(i)], c[i]) || !Finite(c[i])) {
            stats_.AddUnknown("shading:coords");
            return;
        }
    }
    const ColorSpace* const space = SpaceOf(file_.Get(shading, "ColorSpace"), resources);
    if (!space || space->Kind() == ColorSpace::Family::Pattern) return;
    double t0 = 0, t1 = 1;
    const auto& domain = file_.Get(shading, "Domain").Array();
    if (domain.size() == 2) {
        file_.Number(domain[0], t0);
        file_.Number(domain[1], t1);
    }
    if (!(t1 != t0) || !Finite(t0) || !Finite(t1)) return;
    const PdfValue& fn = file_.Get(shading, "Function");
    if (!fn.IsDict()) {
        stats_.AddUnknown("shading:function");
        return;
    }
    std::vector<Stop> stops;
    if (!FunctionStops(fn, t0, t1, *space, stops)) return;
    auto gradient = std::make_shared<gfx::LinearGradient>();
    gradient->p0 = {ToFloat(c[0]), ToFloat(c[1])};
    gradient->p1 = {ToFloat(c[2]), ToFloat(c[3])};
    const auto& extend = file_.Get(shading, "Extend").Array();
    gradient->extendStart = extend.size() == 2 && file_.Resolve(extend[0]).Bool(false);
    gradient->extendEnd = extend.size() == 2 && file_.Resolve(extend[1]).Bool(false);
    gradient->alpha = gs_.fill.alpha;
    float last = 0;
    for (const Stop& stop : stops) {
        double offset = (stop.x - t0) / (t1 - t0);
        if (!Finite(offset)) offset = 0;
        const float o = std::max(last, static_cast<float>(std::clamp(offset, 0.0, 1.0)));
        last = o;
        gradient->stops.push_back({o, static_cast<uint8_t>(stop.color >> 16), static_cast<uint8_t>(stop.color >> 8),
                                   static_cast<uint8_t>(stop.color)});
    }
    // The region: the clip's bounds, brought back to user space.
    Matrix inverse;
    if (!gs_.ctm.Invert(inverse)) return;
    const RectI clip = canvas_.ClipBounds();
    if (clip.Empty()) return;
    const double xs[4] = {static_cast<double>(clip.x0), static_cast<double>(clip.x1), static_cast<double>(clip.x1),
                          static_cast<double>(clip.x0)};
    const double ys[4] = {static_cast<double>(clip.y0), static_cast<double>(clip.y0), static_cast<double>(clip.y1),
                          static_cast<double>(clip.y1)};
    gfx::Path& region = s_.region;
    region.Clear();
    for (int i = 0; i < 4; i++) {
        double x = 0, y = 0;
        inverse.Apply(xs[i], ys[i], x, y);
        if (i == 0) {
            region.MoveTo(ToFloat(x), ToFloat(y));
        } else {
            region.LineTo(ToFloat(x), ToFloat(y));
        }
    }
    region.Close();
    canvas_.FillPath(region, gs_.ctm, gfx::FillRule::NonZero, gfx::Paint::Gradient(std::move(gradient)));
}

} // namespace rgui::pdf
