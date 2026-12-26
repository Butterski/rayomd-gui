// SPDX-License-Identifier: Apache-2.0
// The canvas (plan Phase 4 step 5): fills, strokes, images and masks under a stack of
// rectangle and path clips. Every span is limited to the clip rectangle, which a path clip
// shrinks to its mask's bounds, and its coverage is multiplied by the mask row where there is one.
#include "gfx/canvas.h"

#include "common/exact_math.h"
#include "gfx/budget.h"
#include "gfx/kernels.h"

#include <algorithm>
#include <cstring>
#include <limits>

#include <emmintrin.h>

namespace rgui::gfx {

namespace {

// How much of the pixels of `r` an upright rectangle covers. All rows between its first and its last are
// alike, and so are the columns: nine values tell it, by first, between and last (a single row or column
// is the first).
struct Box {
    RectI r;
    RectI whole;  // what of it is covered whole
    uint8_t cover[3][3];

    static int Part(int at, int first, int end) { return at == first ? 0 : at == end - 1 ? 2 : 1; }
    uint8_t At(int x, int y) const { return cover[Part(y, r.y0, r.y1)][Part(x, r.x0, r.x1)]; }
    // Whether it covers all of `part`, which lies in it.
    bool Whole(const RectI& part) const {
        return part.x0 >= whole.x0 && part.x1 <= whole.x1 && part.y0 >= whole.y0 && part.y1 <= whole.y1;
    }
    // It times `other` there, which covers all of it too.
    Box Times(const Box& other) const {
        Box out{r, whole.Intersect(other.whole), {}};
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                const int y = row == 0 ? r.y0 : row == 1 ? r.y0 + 1 : r.y1 - 1;
                const int x = column == 0 ? r.x0 : column == 1 ? r.x0 + 1 : r.x1 - 1;
                if (x >= r.x1 || y >= r.y1) continue;  // no such row or column
                out.cover[row][column] = static_cast<uint8_t>(Mul255(cover[row][column], other.At(x, y)));
            }
        }
        return out;
    }
};

bool operator==(const Box& a, const Box& b) {
    return a.r == b.r && a.whole == b.whole && std::memcmp(a.cover, b.cover, sizeof a.cover) == 0;
}

struct ClipState {
    RectI rect;
    int mask = -1;       // index into Impl::masks, -1 for none
    bool boxed = false;  // `box`, which has all of `rect`, does not cover all of it
    Box box{};
};

struct MaskBuffer {
    RectI bounds;
    std::vector<uint8_t> alpha;  // bounds.Width() per row
    // What it was made of. A page may set the same clip around each of its pieces, and a buffer keeps its
    // mask when the clip is gone.
    uint64_t id = 0;  // of the mask, no other's
    Path path;
    Matrix m;
    FillRule rule = FillRule::NonZero;
    ClipState within;      // `mask` not counted
    uint64_t under = 0;    // the id of the mask there, 0 for none

    bool Is(const Path& p, const Matrix& at, FillRule r, const ClipState& clip, uint64_t mask) const {
        const auto same = [](const auto& a, const auto& b) {
            return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof a[0]) == 0);
        };
        return id != 0 && under == mask && rule == r && std::memcmp(&m, &at, sizeof m) == 0 && within.rect == clip.rect &&
               within.boxed == clip.boxed && (!clip.boxed || within.box == clip.box) && same(path.Verbs(), p.Verbs()) &&
               same(path.Points(), p.Points());
    }
};

// The columns of an upright bilinear span (bilinear_row's xs and ws): every row of an image drawn
// upright has the same ones, kept while the span's start, step, width and image width stay.
struct ColumnTable {
    int64_t sx = 0;
    int64_t dx = 0;
    int64_t imageWidth = 0;
    int width = -1;
    std::vector<int32_t> xs;
    std::vector<uint32_t> ws;
};

// SSE2, the x86-64 baseline, 16 coverage bytes at a time.

// The first index in [i, n) whose byte is 0, or 255 when `full` counts too; n when none.
inline int NextStop(const uint8_t* c, int i, int n, bool full) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i other = full ? _mm_set1_epi8(-1) : zero;
    for (; i + 16 <= n; i += 16) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(c + i));
        const int hits = _mm_movemask_epi8(_mm_or_si128(_mm_cmpeq_epi8(v, zero), _mm_cmpeq_epi8(v, other)));
        if (hits != 0) return i + __builtin_ctz(static_cast<unsigned>(hits));
    }
    for (; i < n; ++i) {
        if (c[i] == 0 || (full && c[i] == 255)) return i;
    }
    return n;
}

// The first index in [i, n) whose byte is not v; n when none.
inline int RunEnd(const uint8_t* c, int i, int n, uint8_t v) {
    const __m128i want = _mm_set1_epi8(static_cast<char>(v));
    for (; i + 16 <= n; i += 16) {
        const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(c + i));
        const int misses = _mm_movemask_epi8(_mm_cmpeq_epi8(bytes, want)) ^ 0xFFFF;
        if (misses != 0) return i + __builtin_ctz(static_cast<unsigned>(misses));
    }
    while (i < n && c[i] == v) ++i;
    return i;
}

// Whether p[0..n) is nothing.
inline bool Blank(const uint32_t* p, int n) {
    int i = 0;
    __m128i any = _mm_setzero_si128();
    for (; i + 8 <= n; i += 8) {
        any = _mm_or_si128(any, _mm_or_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i)),
                                             _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i + 4))));
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(any, _mm_setzero_si128())) != 0xFFFF) return false;
    }
    while (i < n && p[i] == 0) ++i;
    return i == n;
}

// The coverage of a path that is an upright rectangle under `m`, over the pixels of `clip` it touches, as
// the rasterizer gives it to the byte: false for any other path. `out.r` is empty when it covers none.
bool UprightBox(const Path& path, const Matrix& m, const RectI& clip, Box& out) {
    const std::vector<Verb>& verbs = path.Verbs();
    size_t count = verbs.size(), points = path.Points().size();
    for (; count > 1 && verbs[count - 1] == Verb::MoveTo; count--) points--;  // which begin nothing
    if (count < 4 || count > 5 || points != 4 || verbs[0] != Verb::MoveTo || verbs[1] != Verb::LineTo ||
        verbs[2] != Verb::LineTo || verbs[3] != Verb::LineTo || (count == 5 && verbs[4] != Verb::Close) || clip.Empty()) {
        return false;
    }
    // The corners in 24.8 from the clip's, within it, the rasterizer's rounding.
    const int64_t right = int64_t(clip.Width()) << 8, bottom = int64_t(clip.Height()) << 8;
    int64_t x[4], y[4];
    for (size_t i = 0; i < 4; ++i) {
        double px = 0, py = 0;
        m.Apply(path.Points()[i].x, path.Points()[i].y, px, py);
        px = static_cast<float>(px) - static_cast<double>(clip.x0);
        py = static_cast<float>(py) - static_cast<double>(clip.y0);
        if (!(px > -1e30 && px < 1e30 && py > -1e30 && py < 1e30)) return false;
        x[i] = RayoMd::ExactMath::LlRound(std::clamp(px, 0.0, static_cast<double>(clip.Width())) * 256);
        y[i] = RayoMd::ExactMath::LlRound(std::clamp(py, 0.0, static_cast<double>(clip.Height())) * 256);
    }
    // The sides from a corner with an even number are upright, or those from one with an odd one.
    const size_t side = x[0] == x[1] && x[2] == x[3] && y[1] == y[2] && y[3] == y[0] ? 0 : 1;
    if (side == 1 && !(x[1] == x[2] && x[3] == x[0] && y[0] == y[1] && y[2] == y[3])) return false;
    const size_t left = x[side] <= x[side + 2] ? side : side + 2;
    const int64_t x0 = x[left], x1 = std::max(x[side], x[side + 2]), top = std::min(y[0], y[2]), end = std::max(y[0], y[2]);
    out.r = {};
    if (x0 == x1 || top == end || x0 == right || top == bottom) return true;
    out.r = {clip.x0 + static_cast<int>(x0 >> 8), clip.y0 + static_cast<int>(top >> 8),
             clip.x0 + static_cast<int>((x1 + 255) >> 8), clip.y0 + static_cast<int>((end + 255) >> 8)};
    // Of an outline whose left side runs downwards the rasterizer rounds the coverage down, else up.
    const bool down = y[left] < y[(left + 1) & 3];
    const auto covered = [](int64_t from, int64_t to, int64_t pixel) {
        return std::max<int64_t>(std::min(to, (pixel + 1) << 8) - std::max(from, pixel << 8), 0);
    };
    out.whole = {out.r.x0 + ((x0 & 255) != 0), out.r.y0 + ((top & 255) != 0), out.r.x1 - ((x1 & 255) != 0),
                 out.r.y1 - ((end & 255) != 0)};
    for (int row = 0; row < 3; ++row) {
        const int64_t high = row == 1 ? 256 : covered(top, end, row == 0 ? top >> 8 : (end - 1) >> 8);
        for (int column = 0; column < 3; ++column) {
            const int64_t wide = column == 1 ? 256 : covered(x0, x1, column == 0 ? x0 >> 8 : (x1 - 1) >> 8);
            const int64_t area = (high * wide + (down ? 0 : 255)) >> 8;
            out.cover[row][column] = static_cast<uint8_t>(std::min<int64_t>(area, 255));
        }
    }
    return true;
}

// p[0..n) = v.
inline void FillRun(uint32_t* p, size_t n, uint32_t v) {
    const __m128i four = _mm_set1_epi32(static_cast<int>(v));
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(p + i), four);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(p + i + 4), four);
    }
    for (; i < n; ++i) p[i] = v;
}

} // namespace

struct Canvas::Impl {
    Surface target{};
    int top = 0;                 // the device row of the target's first row
    std::vector<ClipState> clips{1};
    static constexpr size_t kIdleMasks = 3;
    std::vector<MaskBuffer> masks;  // those in use, then at least kIdleMasks others, the last used first
    size_t maskDepth = 0;
    uint64_t lastMask = 0;       // the newest MaskBuffer::id
    MaskBuffer spare;            // IntersectClipPath's new mask, swapped with the one it replaces
    WorkBudget* budget = nullptr;
    Rasterizer raster;
    std::vector<uint8_t> cov;
    std::vector<uint32_t> src;
    std::vector<uint8_t> full;
    Path outline;
    Path unitSquare;
    ColumnTable columns;
    struct Run {
        int at;
        int n;
        bool fill;  // FillOver, else blended
    };
    std::vector<Run> runs;  // SolidRows'
    struct LayerState {
        Surface target;  // what it lies on
        int top;
        RectI surface;
        RectI bounds;
        size_t clips;    // under its own
        Layer kind;
    };
    std::vector<LayerState> layers;
    std::vector<PixelVector> layerPixels;  // by depth, kept for the next; as wide as the surface
    RectI surface;                         // SurfaceBounds
    uint64_t layerHeld = 0;                // pixels of all in `layers`
    std::vector<uint8_t> maskRow;
    const Kernels& k = ActiveKernels();

    Impl() {
        unitSquare.AddRect(0, 0, 1, 1);
    }

    const ClipState& Clip() const { return clips.back(); }

    bool Stopped() const { return budget && budget->Stopped(); }
    // Pays `pixels` written outside the rasterizer; false once the budget is stopped.
    bool Spend(uint64_t pixels) { return !budget || budget->Take(budget->pixels, pixels, WorkBudget::Stop::Pixels); }
    static uint64_t Area(const RectI& r) { return static_cast<uint64_t>(r.Width()) * static_cast<uint64_t>(r.Height()); }

    // Brings to masks[maskDepth] the buffer that holds the clip times `path`, else the one idle for longest.
    void TakeMask(const Path& path, const Matrix& m, FillRule rule);
    // The id of the clip's mask, 0 for none.
    uint64_t Under() const { return Clip().mask >= 0 ? masks[static_cast<size_t>(Clip().mask)].id : 0; }
    // Rasterizes `path` into `mask` over the part of the clip it touches, times what the clip has of
    // it, unless it holds that; false (mask untouched) when it touches nothing.
    bool RasterMask(const Path& path, const Matrix& m, FillRule rule, MaskBuffer& mask);
    // Whether the clip takes nothing from `r`, which lies in its rectangle.
    bool Clear(const RectI& r) const { return Clip().mask < 0 && (!Clip().boxed || Clip().box.Whole(r)); }
    // Narrows `state` to `box`, which lies in its rectangle.
    static void Narrow(ClipState& state, const Box& box);

    void Reserve(size_t n) {
        if (cov.size() < n) {
            cov.resize(n);
            src.resize(n);
            full.resize(n, 255);
        }
    }

    // The coverage of a span in the clip, times the clip mask's row there when there is one.
    const uint8_t* Masked(const uint8_t* alpha, int y, int x0, int w) {
        const ClipState& c = Clip();
        if (c.mask >= 0) {
            k.mulRow(cov.data(), alpha, MaskRow(c.mask, y, x0), static_cast<size_t>(w));
            alpha = cov.data();
        }
        return c.boxed ? Boxed(c.box, alpha, y, x0, w, cov.data()) : alpha;
    }

    const uint8_t* MaskRow(int mask, int y, int x0) const {
        const MaskBuffer& m = masks[static_cast<size_t>(mask)];
        return m.alpha.data() + static_cast<ptrdiff_t>(y - m.bounds.y0) * m.bounds.Width() + (x0 - m.bounds.x0);
    }

    // alpha[0..w) times what `box` covers of the pixels from x0 on in row y: `alpha` itself where it
    // covers all, else in `out`, which may be alpha.
    const uint8_t* Boxed(const Box& box, const uint8_t* alpha, int y, int x0, int w, uint8_t* out) const {
        const uint8_t* const cover = box.cover[Box::Part(y, box.r.y0, box.r.y1)];
        const uint8_t first = box.At(x0, y), last = box.At(x0 + w - 1, y);
        if (first == 255 && last == 255 && (cover[1] == 255 || w <= 2)) return alpha;
        const uint8_t left = alpha[0], right = alpha[w - 1];
        if (cover[1] != 255) {
            k.mulRowBy(out, alpha, cover[1], static_cast<size_t>(w));
        } else if (out != alpha) {
            std::memcpy(out, alpha, static_cast<size_t>(w));
        }
        out[0] = static_cast<uint8_t>(Mul255(left, first));
        out[w - 1] = static_cast<uint8_t>(Mul255(right, last));
        return out;
    }

    uint32_t* Dst(int y, int x) const { return target.Row(y - top) + x; }

    // The runs of a row of a colour under coverage c[0..w): runs of 16 or more zeros are skipped,
    // runs as long of full coverage are filled (fill(start, n): FillOver); the rest is blended
    // (blend(start, n)). Fills and skips give the bytes blend_solid gives there.
    template <typename Blend, typename Fill>
    static void SolidRuns(int w, const uint8_t* c, Blend&& blend, Fill&& fill) {
        constexpr int kMinRun = 16;
        int start = 0;
        int i = 0;
        for (;;) {
            i = NextStop(c, i, w, true);
            if (i >= w) break;
            const uint8_t v = c[i];
            const int end = RunEnd(c, i + 1, w, v);
            if (end - i >= kMinRun) {
                if (i > start) blend(start, i - start);
                if (v == 255) fill(i, end - i);
                start = end;
            }
            i = end;
        }
        if (w > start) blend(start, w - start);
    }

    // p[0..n) under full coverage of `color`: stored when it is opaque.
    void FillOver(uint32_t* p, size_t n, uint32_t color) const {
        if ((color >> 24) == 255) {
            FillRun(p, n, color);
        } else {
            k.blendOver(p, n, color);
        }
    }

    // One row of `color` under coverage c[0..w).
    void SolidRow(int y, int x0, int w, const uint8_t* c, uint32_t color) const {
        uint32_t* dst = Dst(y, x0);
        SolidRuns(
            w, c, [&](int at, int n) { k.blendSolid(dst + at, c + at, static_cast<size_t>(n), color); },
            [&](int at, int n) { FillOver(dst + at, static_cast<size_t>(n), color); });
    }

    // Rows y .. y + count - 1 of `color` under the same coverage c[0..w): its runs found once.
    void SolidRows(int y, int count, int x0, int w, const uint8_t* c, uint32_t color) {
        runs.clear();
        SolidRuns(
            w, c, [&](int at, int n) { runs.push_back({at, n, false}); },
            [&](int at, int n) { runs.push_back({at, n, true}); });
        for (int row = y; row < y + count; ++row) {
            uint32_t* dst = Dst(row, x0);
            for (const Run& run : runs) {
                if (run.fill) {
                    FillOver(dst + run.at, static_cast<size_t>(run.n), color);
                } else {
                    k.blendSolid(dst + run.at, c + run.at, static_cast<size_t>(run.n), color);
                }
            }
        }
    }

    // One row of premultiplied src[0..w) under coverage c[0..w), split as SolidRow: when every
    // src pixel is opaque, runs of full coverage are copied.
    void SpanRow(int y, int x0, int w, const uint32_t* s, const uint8_t* c, bool opaqueSrc) const {
        constexpr int kMinRun = 16;
        uint32_t* dst = Dst(y, x0);
        int start = 0;
        int i = 0;
        for (;;) {
            i = NextStop(c, i, w, true);
            if (i >= w) break;
            const uint8_t v = c[i];
            const int end = RunEnd(c, i + 1, w, v);
            if (end - i >= kMinRun) {
                if (i > start) k.blendSpan(dst + start, s + start, c + start, static_cast<size_t>(i - start));
                if (v == 255 && opaqueSrc) {
                    std::memcpy(dst + i, s + i, static_cast<size_t>(end - i) * sizeof(uint32_t));
                } else if (v == 255) {
                    k.spanOver(dst + i, s + i, static_cast<size_t>(end - i));
                }
                start = end;
            }
            i = end;
        }
        if (w > start) k.blendSpan(dst + start, s + start, c + start, static_cast<size_t>(w - start));
    }

    // What a row of a shader takes beside its pixels, in pixels: narrow shapes are little but rows.
    static constexpr uint64_t kShaderRow = 32;

    // One row of `paint` under coverage c[0..w), which may be `cov`.
    void PaintRow(int y, int x0, int w, const uint8_t* c, const Paint& paint) {
        if (!paint.shader) return SolidRow(y, x0, w, c, paint.color);
        if (!Spend(kShaderRow)) return;
        if (paint.alpha != 255) {
            k.mulRowBy(cov.data(), c, paint.alpha, static_cast<size_t>(w));
            c = cov.data();
        }
        paint.shader->Row(y, x0, w, src.data());
        SpanRow(y, x0, w, src.data(), c, paint.shader->Opaque());
    }

    // What a row of a layer takes beside its pixels, in pixels, from its start to its end.
    static constexpr uint64_t kLayerRow = 64;

    // A layer over `r`, its rows `width` long, under a clip of its own; false as BeginLayer says.
    bool Enter(const RectI& r, int width, Layer kind);
    // Back to what the innermost layer lies on; its pixels stay in layerPixels until the next begins.
    LayerState LeaveLayer();
    // The coverage of row y of `r` by the clip, `opacity` and `mask`; full.data() where all of it is whole.
    const uint8_t* Share(int y, const RectI& r, uint8_t opacity, const MaskPlane* mask);

    struct SolidSink;
    struct ShaderSink;
    struct ImageSink;
    struct StencilSink;
    struct SamplesSink;
};

struct Canvas::Impl::SolidSink final : SpanSink {
    Impl& c;
    uint32_t color;
    SolidSink(Impl& canvas, uint32_t col) : c(canvas), color(col) {}
    void Span(int y, int x0, int w, const uint8_t* alpha) override {
        c.SolidRow(y, x0, w, c.Masked(alpha, y, x0, w), color);
    }
    void Rows(int y, int count, int x0, int w, const uint8_t* alpha) override {
        if (c.Clear({x0, y, x0 + w, y + count})) {
            c.SolidRows(y, count, x0, w, alpha, color);
        } else {
            SpanSink::Rows(y, count, x0, w, alpha);  // the clip differs from row to row
        }
    }
    bool Splittable() const override { return true; }
};

struct Canvas::Impl::ShaderSink final : SpanSink {
    Impl& c;
    const Paint& paint;
    ShaderSink(Impl& canvas, const Paint& with) : c(canvas), paint(with) {}
    void Span(int y, int x0, int w, const uint8_t* alpha) override {
        c.PaintRow(y, x0, w, c.Masked(alpha, y, x0, w), paint);
    }
    bool Splittable() const override { return true; }
};

namespace {

// 16.16 fixed point, clamped to +-2^24 so that 2^20 steps of a clamped step stay in int64;
// NaN goes to the low end. Indices are clamped into the image per pixel.
int64_t Fixed(double v) {
    constexpr double kLimit = 16777216.0;
    if (!(v > -kLimit)) v = -kLimit;
    if (v > kLimit) v = kLimit;
    return static_cast<int64_t>(RayoMd::ExactMath::Floor(v * 65536.0));
}

// Whether `image` has all the pixels its size says.
bool Complete(const Image& image) {
    return image.width > 0 && image.height > 0 &&
           image.pixels.size() >= static_cast<size_t>(image.width) * static_cast<size_t>(image.height);
}

// Device pixels to those of `image`, whose square `m` places; false when `m` cannot be undone. The way
// there is divided rather than multiplied by a reciprocal, so that a scale of 1 stays exact.
bool DeviceToImage(const Image& image, const Matrix& m, Matrix& out) {
    const double w = image.width, h = image.height;
    return Matrix{m.a / w, m.b / w, m.c / h, m.d / h, m.e, m.f}.Invert(out);
}

// The 0x00XX00XX channels of a pixel spread into two 32-bit lanes of a 64-bit word.
inline uint64_t Lanes(uint32_t p) {
    return (p & 0xFFu) | (static_cast<uint64_t>(p & 0xFF0000u) << 16);
}

// Samples `image` for device pixels x0 .. x0 + w - 1 of row y, `inv` mapping device to image
// pixels, into src[0..w); where `cov` is given, only pixels it covers need be (an upright smooth
// image samples them all).
void SampleSpan(const Image& image, const Matrix& inv, bool smooth, int y, int x0, int w, const uint8_t* cov,
                uint32_t* src, ColumnTable& columns, const Kernels& k) {
    const int64_t iw = image.width, ih = image.height;
    const uint32_t* pixels = image.pixels.data();
    // Image position of the first pixel's centre, and the step per pixel.
    const double px = x0 + 0.5, py = y + 0.5;
    const double ix = inv.a * px + inv.c * py + inv.e;
    const double iy = inv.b * px + inv.d * py + inv.f;
    const int64_t dx = Fixed(inv.a), dy = Fixed(inv.b);
    if (!smooth) {
        int64_t sx = Fixed(ix), sy = Fixed(iy);
        for (int i = 0; i < w; ++i, sx += dx, sy += dy) {
            if (cov && cov[i] == 0) continue;
            const int64_t xi = std::clamp<int64_t>(sx >> 16, 0, iw - 1);
            const int64_t yi = std::clamp<int64_t>(sy >> 16, 0, ih - 1);
            src[i] = pixels[yi * iw + xi];
        }
        return;
    }
    // Bilinear between the four pixels around the centre, weights in 1/256 (edges clamped), two
    // channels at a time in 32-bit lanes: at most 255 * 256 * 256 + 32768.
    constexpr uint64_t kHalf = 32768u | (uint64_t(32768u) << 32);
    constexpr uint64_t kMask = 0xFFu | (uint64_t(0xFFu) << 32);
    int64_t sx = Fixed(ix - 0.5), sy = Fixed(iy - 0.5);
    if (inv.b == 0 && inv.c == 0 && iw >= 2) {
        // Upright: the row's y and its weight are the same along it (dy = Fixed(0) = 0), and the
        // columns those of every other row. A clamped column is the pair (0, 1) weighted
        // (256, 0) on the left and (iw - 2, iw - 1) weighted (0, 256) on the right: the same sums
        // as the clamped pixel taken twice.
        if (columns.width != w || columns.sx != sx || columns.dx != dx || columns.imageWidth != iw) {
            columns.sx = sx;
            columns.dx = dx;
            columns.imageWidth = iw;
            columns.width = w;
            columns.xs.resize(static_cast<size_t>(w));
            columns.ws.resize(static_cast<size_t>(w));
            int64_t s = sx;
            for (size_t i = 0; i < static_cast<size_t>(w); ++i, s += dx) {
                const int64_t xi = s >> 16;
                int64_t x = xi;
                uint32_t w1 = static_cast<uint32_t>((s >> 8) & 255);
                if (xi < 0) {
                    x = 0;
                    w1 = 0;
                } else if (xi >= iw - 1) {
                    x = iw - 2;
                    w1 = 256;
                }
                columns.xs[i] = static_cast<int32_t>(x);
                columns.ws[i] = (256 - w1) | (w1 << 16);
            }
        }
        const int64_t yi = sy >> 16;
        const uint32_t* rowA = pixels + std::clamp<int64_t>(yi, 0, ih - 1) * iw;
        const uint32_t* rowB = pixels + std::clamp<int64_t>(yi + 1, 0, ih - 1) * iw;
        k.bilinearRow(rowA, rowB, static_cast<uint32_t>((sy >> 8) & 255), columns.xs.data(), columns.ws.data(),
                      static_cast<size_t>(w), src);
        return;
    }
    for (int i = 0; i < w; ++i, sx += dx, sy += dy) {
        if (cov && cov[i] == 0) continue;
        const int64_t xi = sx >> 16, yi = sy >> 16;
        const uint64_t wx1 = static_cast<uint64_t>((sx >> 8) & 255), wy1 = static_cast<uint64_t>((sy >> 8) & 255);
        const uint64_t wx0 = 256 - wx1, wy0 = 256 - wy1;
        const int64_t xa = std::clamp<int64_t>(xi, 0, iw - 1), xb = std::clamp<int64_t>(xi + 1, 0, iw - 1);
        const int64_t ya = std::clamp<int64_t>(yi, 0, ih - 1) * iw;
        const int64_t yb = std::clamp<int64_t>(yi + 1, 0, ih - 1) * iw;
        const uint32_t p00 = pixels[ya + xa], p01 = pixels[ya + xb], p10 = pixels[yb + xa], p11 = pixels[yb + xb];
        const uint64_t rbTop = Lanes(p00) * wx0 + Lanes(p01) * wx1;
        const uint64_t rbBottom = Lanes(p10) * wx0 + Lanes(p11) * wx1;
        const uint64_t agTop = Lanes(p00 >> 8) * wx0 + Lanes(p01 >> 8) * wx1;
        const uint64_t agBottom = Lanes(p10 >> 8) * wx0 + Lanes(p11 >> 8) * wx1;
        const uint64_t rb = ((rbTop * wy0 + rbBottom * wy1 + kHalf) >> 16) & kMask;
        const uint64_t ag = ((agTop * wy0 + agBottom * wy1 + kHalf) >> 16) & kMask;
        src[i] = static_cast<uint32_t>(rb | (rb >> 16) | (ag << 8) | (ag >> 8));
    }
}

} // namespace

struct Canvas::Impl::ImageSink final : SpanSink {
    Impl& c;
    const Image& image;
    Matrix inv;  // device to image pixels
    uint8_t opacity;
    bool smooth;
    ImageSink(Impl& canvas, const Image& img, const Matrix& inverse, uint8_t op, bool sm)
        : c(canvas), image(img), inv(inverse), opacity(op), smooth(sm) {}

    // The span's coverage times the clip mask and the opacity: `alpha` itself when neither
    // changes it, otherwise in c.cov.
    static const uint8_t* Coverage(Impl& canvas, const uint8_t* alpha, int y, int x0, int w, uint8_t opacity) {
        const uint8_t* a = canvas.Masked(alpha, y, x0, w);
        if (opacity == 255) return a;
        uint8_t* cov = canvas.cov.data();
        canvas.k.mulRowBy(cov, a, opacity, static_cast<size_t>(w));
        return cov;
    }

    void Span(int y, int x0, int w, const uint8_t* alpha) override {
        const uint8_t* covered = Coverage(c, alpha, y, x0, w, opacity);
        SampleSpan(image, inv, smooth, y, x0, w, covered, c.src.data(), c.columns, c.k);
        c.SpanRow(y, x0, w, c.src.data(), covered, image.opaque && opacity == 255);
    }
};

// A paint through the samples' alpha.
struct Canvas::Impl::StencilSink final : SpanSink {
    Impl& c;
    const Image& image;
    Matrix inv;  // device to image pixels
    const Paint& paint;
    bool smooth;
    StencilSink(Impl& canvas, const Image& img, const Matrix& inverse, const Paint& with, bool sm)
        : c(canvas), image(img), inv(inverse), paint(with), smooth(sm) {}

    void Span(int y, int x0, int w, const uint8_t* alpha) override {
        const uint8_t* covered = c.Masked(alpha, y, x0, w);
        SampleSpan(image, inv, smooth, y, x0, w, nullptr, c.src.data(), c.columns, c.k);
        c.k.mulRowByAlpha(c.cov.data(), covered, c.src.data(), static_cast<size_t>(w));
        c.PaintRow(y, x0, w, c.cov.data(), paint);
    }
};

// Draws samples taken in advance: the coverage of the image's square, the samples' rows.
struct Canvas::Impl::SamplesSink final : SpanSink {
    Impl& c;
    const ImageSamples& s;
    uint8_t opacity;
    SamplesSink(Impl& canvas, const ImageSamples& samples, uint8_t op) : c(canvas), s(samples), opacity(op) {}

    void Span(int y, int x0, int w, const uint8_t* alpha) override {
        // The samples cover every pixel the square covers within the surface; anything past
        // them (another matrix than they were taken with) is left out.
        if (y < s.rect.y0 || y >= s.rect.y1) return;
        const int a = std::max(x0, s.rect.x0), b = std::min(x0 + w, s.rect.x1);
        if (a >= b) return;
        const uint8_t* covered = ImageSink::Coverage(c, alpha + (a - x0), y, a, b - a, opacity);
        const uint32_t* row = s.pixels.data() + static_cast<size_t>(y - s.rect.y0) * static_cast<size_t>(s.rect.Width());
        c.SpanRow(y, a, b - a, row + (a - s.rect.x0), covered, s.opaque && opacity == 255);
    }
    bool Splittable() const override { return true; }
};

namespace {

struct MaskSink final : SpanSink {
    MaskBuffer& m;
    explicit MaskSink(MaskBuffer& mask) : m(mask) {}
    bool Splittable() const override { return true; }
    void Span(int y, int x0, int w, const uint8_t* alpha) override {
        if (y < m.bounds.y0 || y >= m.bounds.y1) return;
        const int a = std::max(x0, m.bounds.x0), b = std::min(x0 + w, m.bounds.x1);
        if (a >= b) return;
        std::memcpy(m.alpha.data() + static_cast<ptrdiff_t>(y - m.bounds.y0) * m.bounds.Width() + (a - m.bounds.x0),
                    alpha + (a - x0), static_cast<size_t>(b - a));
    }
};

} // namespace

Canvas::Canvas() : impl_(new Impl) {}

Canvas::Canvas(const Surface& target) : impl_(new Impl) {
    SetTarget(target);
}

Canvas::~Canvas() = default;

void Canvas::SetTarget(const Surface& target, int top) {
    Impl& c = *impl_;
    c.target = target;
    const bool valid = target.pixels != nullptr && target.width > 0 && target.height > 0 && target.stride >= target.width &&
                       top >= 0 && top <= std::numeric_limits<int>::max() - target.height;
    c.top = valid ? top : 0;
    c.clips.assign(1, ClipState());
    if (valid) c.clips.front().rect = {0, top, target.width, top + target.height};
    c.surface = c.clips.front().rect;
    c.maskDepth = 0;
    if (!c.layers.empty()) {
        c.layers.clear();
        c.layerHeld = 0;
    }
    if (valid) c.Reserve(static_cast<size_t>(target.width));
}

const Surface& Canvas::Target() const {
    return impl_->target;
}

int Canvas::TargetTop() const {
    return impl_->top;
}

RectI Canvas::ClipBounds() const {
    return impl_->Clip().rect;
}

void Canvas::FillRect(RectI rect, uint32_t color) {
    Impl& c = *impl_;
    const RectI r = rect.Intersect(c.Clip().rect);
    if (r.Empty() || !c.Spend(Impl::Area(r))) return;
    const size_t w = static_cast<size_t>(r.Width());
    if (c.Clear(r)) {
        for (int y = r.y0; y < r.y1; ++y) c.FillOver(c.Dst(y, r.x0), w, color);
        return;
    }
    for (int y = r.y0; y < r.y1; ++y) {
        c.SolidRow(y, r.x0, r.Width(), c.Masked(c.full.data(), y, r.x0, r.Width()), color);
    }
}

void Canvas::FillClip(const Paint& paint) {
    Impl& c = *impl_;
    const RectI r = c.Clip().rect;
    if (!paint.shader) return FillRect(r, paint.color);
    if (r.Empty()) return;
    // Rows may take long, so they are paid, and the budget asked, one by one.
    for (int y = r.y0; y < r.y1 && c.Spend(static_cast<uint64_t>(r.Width())); ++y) {
        c.PaintRow(y, r.x0, r.Width(), c.Masked(c.full.data(), y, r.x0, r.Width()), paint);
    }
}

void Canvas::FillPath(const Path& path, const Matrix& m, FillRule rule, const Paint& paint) {
    Impl& c = *impl_;
    if (c.Clip().rect.Empty() || path.Empty() || c.Stopped()) return;
    c.raster.Reset(c.Clip().rect);
    c.raster.AddPath(path, m);
    if (paint.shader) {
        Impl::ShaderSink sink(c, paint);
        c.raster.Sweep(rule, sink);
        return;
    }
    Impl::SolidSink sink(c, paint.color);
    c.raster.Sweep(rule, sink);
}

void Canvas::StrokePath(const Path& path, const Matrix& m, const StrokeStyle& style, const Paint& paint) {
    Impl& c = *impl_;
    if (c.Clip().rect.Empty() || path.Empty() || c.Stopped()) return;
    StrokeLimits limits;
    limits.clip = c.Clip().rect;
    limits.budget = c.budget;
    StrokeOutline(path, m, style, c.outline, &limits);
    FillPath(c.outline, m, FillRule::NonZero, paint);
}

// Whether each pixel of `image` is one of the device, those in `rect`: at scale 1 and an integer translation.
static bool WholePixels(const Image& image, const Matrix& m, RectI& rect) {
    if (!(m.b == 0 && m.c == 0 && m.a == image.width && m.d == image.height && m.e > -1e9 && m.e < 1e9 &&
          m.f > -1e9 && m.f < 1e9 && m.e == RayoMd::ExactMath::Floor(m.e) && m.f == RayoMd::ExactMath::Floor(m.f))) {
        return false;
    }
    const int ex = static_cast<int>(m.e), fy = static_cast<int>(m.f);
    rect = RectI{ex, fy, ex + image.width, fy + image.height};
    return true;
}

bool Canvas::CopiedImageRect(const Image& image, const Matrix& unitSquareToDevice, uint8_t opacity, RectI& rect) {
    if (!image.opaque || opacity != 255 || !Complete(image)) return false;
    return WholePixels(image, unitSquareToDevice, rect);
}

void Canvas::DrawImage(const Image& image, const Matrix& unitSquareToDevice, uint8_t opacity, bool smooth) {
    Impl& c = *impl_;
    const RectI clip = c.Clip().rect;
    if (clip.Empty() || opacity == 0 || !Complete(image) || c.Stopped()) return;
    const Matrix& m = unitSquareToDevice;
    // At an integer translation and scale 1 its rows are the samples: copied as they are where nothing shows through.
    RectI whole;
    if (WholePixels(image, m, whole)) {
        const RectI r = whole.Intersect(clip);
        if (r.Empty() || !c.Spend(Impl::Area(r))) return;
        const bool solid = image.opaque && opacity == 255;
        const int width = r.Width();
        const uint32_t* row = image.pixels.data() + static_cast<size_t>(r.y0 - whole.y0) * static_cast<size_t>(image.width) + (r.x0 - whole.x0);
        if (solid && c.Clear(r)) {
            for (int y = r.y0; y < r.y1; ++y, row += image.width) std::memcpy(c.Dst(y, r.x0), row, static_cast<size_t>(width) * sizeof(uint32_t));
            return;
        }
        for (int y = r.y0; y < r.y1; ++y, row += image.width) c.SpanRow(y, r.x0, width, row, c.Share(y, r, opacity, nullptr), solid);
        return;
    }
    Matrix inv;
    if (!DeviceToImage(image, m, inv)) return;
    c.raster.Reset(clip);
    c.raster.AddPath(c.unitSquare, m);
    Impl::ImageSink sink(c, image, inv, opacity, smooth);
    c.raster.Sweep(FillRule::NonZero, sink);
}

void Canvas::DrawStencil(const Image& image, const Matrix& unitSquareToDevice, const Paint& paint, bool smooth) {
    Impl& c = *impl_;
    const RectI clip = c.Clip().rect;
    Matrix inv;
    if (clip.Empty() || (!paint.shader && (paint.color >> 24) == 0) || !Complete(image) || c.Stopped() ||
        !DeviceToImage(image, unitSquareToDevice, inv)) {
        return;
    }
    c.raster.Reset(clip);
    c.raster.AddPath(c.unitSquare, unitSquareToDevice);
    Impl::StencilSink sink(c, image, inv, paint, smooth);
    c.raster.Sweep(FillRule::NonZero, sink);
}

bool Canvas::SampleImage(const Image& image, const Matrix& unitSquareToDevice, bool smooth, ImageSamples& out) {
    Impl& c = *impl_;
    out.rect = RectI{};
    out.pixels.clear();
    const RectI surface{0, c.top, c.target.width, c.top + c.target.height};
    if (c.target.pixels == nullptr || surface.Empty() || c.Stopped() || !Complete(image)) return false;
    const Matrix& m = unitSquareToDevice;
    Matrix inv;
    if (!DeviceToImage(image, m, inv)) return false;
    c.raster.Reset(surface);
    c.raster.AddPath(c.unitSquare, m);
    const RectI rect = c.raster.Bounds().Intersect(surface);
    c.raster.Reset(RectI{});
    if (rect.Empty() || !c.Spend(Impl::Area(rect))) return false;
    out.rect = rect;
    out.opaque = image.opaque;
    const size_t width = static_cast<size_t>(rect.Width());
    out.pixels.resize(width * static_cast<size_t>(rect.Height()));
    for (int y = rect.y0; y < rect.y1; ++y) {
        SampleSpan(image, inv, smooth, y, rect.x0, rect.Width(), nullptr,
                   out.pixels.data() + static_cast<size_t>(y - rect.y0) * width, c.columns, c.k);
    }
    return true;
}

void Canvas::DrawSamples(const ImageSamples& samples, const Matrix& unitSquareToDevice, uint8_t opacity) {
    Impl& c = *impl_;
    const RectI clip = c.Clip().rect;
    if (clip.Empty() || opacity == 0 || samples.rect.Empty() || c.Stopped()) return;
    if (samples.pixels.size() < static_cast<size_t>(samples.rect.Width()) * static_cast<size_t>(samples.rect.Height())) return;
    c.raster.Reset(clip);
    c.raster.AddPath(c.unitSquare, unitSquareToDevice);
    Impl::SamplesSink sink(c, samples, opacity);
    c.raster.Sweep(FillRule::NonZero, sink);
}

void Canvas::DrawMask(const uint8_t* alpha, int stride, RectI dst, uint32_t color) {
    Impl& c = *impl_;
    if (alpha == nullptr) return;
    const RectI r = dst.Intersect(c.Clip().rect);
    if (r.Empty() || !c.Spend(Impl::Area(r))) return;
    const uint8_t* first = alpha + static_cast<ptrdiff_t>(r.y0 - dst.y0) * stride + (r.x0 - dst.x0);
    if (c.Clear(r)) {
        // The rectangle at once: the kernel's setup once, not per row.
        c.k.blendMask(c.Dst(r.y0, r.x0), static_cast<size_t>(c.target.stride), first, static_cast<size_t>(stride),
                      static_cast<size_t>(r.Width()), static_cast<size_t>(r.Height()), color);
        return;
    }
    for (int y = r.y0; y < r.y1; ++y) {
        const uint8_t* row = first + static_cast<ptrdiff_t>(y - r.y0) * stride;
        c.k.blendSolid(c.Dst(y, r.x0), c.Masked(row, y, r.x0, r.Width()), static_cast<size_t>(r.Width()), color);
    }
}

void Canvas::DrawMask(const uint8_t* alpha, int stride, RectI dst, const Paint& paint) {
    if (!paint.shader) return DrawMask(alpha, stride, dst, paint.color);
    Impl& c = *impl_;
    const RectI r = dst.Intersect(c.Clip().rect);
    if (alpha == nullptr || r.Empty() || !c.Spend(Impl::Area(r))) return;
    const uint8_t* const first = alpha + static_cast<ptrdiff_t>(r.y0 - dst.y0) * stride + (r.x0 - dst.x0);
    for (int y = r.y0; y < r.y1; ++y) {
        const uint8_t* const row = first + static_cast<ptrdiff_t>(y - r.y0) * stride;
        c.PaintRow(y, r.x0, r.Width(), c.Masked(row, y, r.x0, r.Width()), paint);
    }
}

void Canvas::DrawPixels(const uint32_t* pixels, int stride, RectI dst, uint8_t opacity) {
    Impl& c = *impl_;
    const RectI r = dst.Intersect(c.Clip().rect);
    if (r.Empty() || opacity == 0 || !c.Spend(Impl::Area(r))) return;
    const int w = r.Width();
    for (int y = r.y0; y < r.y1; ++y) {
        const uint32_t* const row = pixels + static_cast<ptrdiff_t>(y - dst.y0) * stride + (r.x0 - dst.x0);
        c.SpanRow(y, r.x0, w, row, c.Share(y, r, opacity, nullptr), false);
    }
}

void Canvas::PushClipRect(RectI rect) {
    Impl& c = *impl_;
    c.clips.push_back(c.Clip());
    c.clips.back().rect = rect.Intersect(c.Clip().rect);
}

void Canvas::Impl::TakeMask(const Path& path, const Matrix& m, FillRule rule) {
    if (masks.size() < maskDepth + kIdleMasks) masks.resize(maskDepth + kIdleMasks);
    const auto first = masks.begin() + static_cast<ptrdiff_t>(maskDepth);
    const uint64_t under = Under();
    auto taken = first;
    while (taken + 1 != masks.end() && !taken->Is(path, m, rule, Clip(), under)) ++taken;
    std::rotate(first, taken, taken + 1);
}

bool Canvas::Impl::RasterMask(const Path& path, const Matrix& m, FillRule rule, MaskBuffer& mask) {
    if (Stopped()) return false;
    const ClipState& old = Clip();
    const uint64_t under = Under();
    if (mask.Is(path, m, rule, old, under)) return true;
    raster.Reset(old.rect);
    raster.AddPath(path, m);
    const RectI bounds = raster.Bounds().Intersect(old.rect);
    if (bounds.Empty() || !Spend(Area(bounds))) return false;
    mask.id = 0;
    mask.bounds = bounds;
    mask.alpha.assign(static_cast<size_t>(bounds.Width()) * static_cast<size_t>(bounds.Height()), 0);
    MaskSink sink(mask);
    raster.Sweep(rule, sink);
    for (int y = bounds.y0; y < bounds.y1 && (old.mask >= 0 || old.boxed); ++y) {
        uint8_t* row = mask.alpha.data() + static_cast<ptrdiff_t>(y - bounds.y0) * bounds.Width();
        if (old.mask >= 0) k.mulRow(row, row, MaskRow(old.mask, y, bounds.x0), static_cast<size_t>(bounds.Width()));
        if (old.boxed) Boxed(old.box, row, y, bounds.x0, bounds.Width(), row);
    }
    if (Stopped()) return true;  // a part of it
    mask.id = ++lastMask;
    mask.path = path;
    mask.m = m;
    mask.rule = rule;
    mask.within = old;
    mask.under = under;
    return true;
}

void Canvas::Impl::Narrow(ClipState& state, const Box& box) {
    state.rect = box.r;
    if (box.r.Empty()) return;
    state.box = state.boxed ? box.Times(state.box) : box;
    state.boxed = !state.box.Whole(box.r);
}

void Canvas::PushClipPath(const Path& path, const Matrix& m, FillRule rule) {
    Impl& c = *impl_;
    Box box;
    if (!c.Stopped() && UprightBox(path, m, c.Clip().rect, box)) {
        c.clips.push_back(c.Clip());
        Impl::Narrow(c.clips.back(), box);
        return;
    }
    c.TakeMask(path, m, rule);
    ClipState state;
    state.mask = c.Clip().mask;
    if (c.RasterMask(path, m, rule, c.masks[c.maskDepth])) {
        state.rect = c.masks[c.maskDepth].bounds;
        state.mask = static_cast<int>(c.maskDepth);
        ++c.maskDepth;
    }
    c.clips.push_back(state);
}

void Canvas::PopClip() {
    Impl& c = *impl_;
    if (c.clips.size() <= 1) return;
    const int mask = c.clips.back().mask;
    c.clips.pop_back();
    if (mask != c.clips.back().mask) --c.maskDepth;
}

void Canvas::IntersectClipRect(RectI rect) {
    Impl& c = *impl_;
    if (c.clips.size() <= 1) {
        PushClipRect(rect);
        return;
    }
    ClipState& top = c.clips.back();
    top.rect = top.rect.Intersect(rect);
}

void Canvas::IntersectClipPath(const Path& path, const Matrix& m, FillRule rule) {
    Impl& c = *impl_;
    if (c.clips.size() <= 1) {
        PushClipPath(path, m, rule);
        return;
    }
    ClipState& top = c.clips.back();
    Box box;
    if (!c.Stopped() && UprightBox(path, m, top.rect, box)) {
        Impl::Narrow(top, box);
        return;
    }
    const int current = top.mask;
    const bool owns = current >= 0 && current != c.clips[c.clips.size() - 2].mask;
    if (!owns) c.TakeMask(path, m, rule);
    MaskBuffer& fresh = owns ? c.spare : c.masks[c.maskDepth];
    if (!c.RasterMask(path, m, rule, fresh)) {
        top.rect = RectI{};  // keeps its mask, so PopClip still finds it
        return;
    }
    top.rect = fresh.bounds;
    top.boxed = false;
    if (owns) {
        std::swap(c.masks[static_cast<size_t>(current)], c.spare);
    } else {
        top.mask = static_cast<int>(c.maskDepth);
        ++c.maskDepth;
    }
}

const RectI& Canvas::SurfaceBounds() const {
    return impl_->surface;
}

bool Canvas::Impl::Enter(const RectI& r, int width, Layer kind) {
    if (r.Empty() || layers.size() >= kMaxLayers) return false;
    const uint64_t pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(r.Height());
    const uint64_t room = 4 * Area(clips.front().rect) + (uint64_t(4) << 20);
    if (layerHeld + pixels > room) return false;
    if (!Spend(Area(r) + kLayerRow * static_cast<uint64_t>(r.Height()))) return false;
    if (layerPixels.size() == layers.size()) layerPixels.emplace_back();
    PixelVector& held = layerPixels[layers.size()];
    held.clear();  // nothing of the last layer is copied when it grows
    held.resize(static_cast<size_t>(pixels));
    const Surface layer{held.data(), width, r.Height(), width};
    for (int y = r.y0; y < r.y1; ++y) {
        uint32_t* const row = layer.Row(y - r.y0) + r.x0;
        if (kind == Layer::OnBackdrop) {
            std::memcpy(row, Dst(y, r.x0), static_cast<size_t>(r.Width()) * sizeof(uint32_t));
        } else {
            std::memset(row, 0, static_cast<size_t>(r.Width()) * sizeof(uint32_t));
        }
    }
    layers.push_back({target, top, surface, r, clips.size(), kind});
    layerHeld += pixels;
    target = layer;
    top = r.y0;
    ClipState clip;
    clip.rect = r;
    clips.push_back(clip);
    return true;
}

bool Canvas::BeginLayer(const RectI& bounds, Layer kind) {
    Impl& c = *impl_;
    const RectI columns{0, 0, c.target.width, std::numeric_limits<int>::max()};
    return c.Enter(bounds.Intersect(kind == Layer::Mask ? columns : c.Clip().rect), c.target.width, kind);
}

bool Canvas::BeginTile(int width, int height) {
    Impl& c = *impl_;
    const RectI r{0, 0, width, height};
    if (!c.Enter(r, width, Layer::Tile)) return false;
    c.surface = r;
    c.Reserve(static_cast<size_t>(width));
    return true;
}

void Canvas::EndTile(PixelVector& pixels) {
    Impl& c = *impl_;
    if (c.layers.empty()) return;
    const size_t count = static_cast<size_t>(c.target.width) * static_cast<size_t>(c.target.height);
    const uint32_t* const from = c.target.pixels;
    c.LeaveLayer();
    pixels.resize(count);
    std::memcpy(pixels.data(), from, count * sizeof(uint32_t));
}

Canvas::Impl::LayerState Canvas::Impl::LeaveLayer() {
    const LayerState layer = layers.back();
    layers.pop_back();
    layerHeld -= static_cast<uint64_t>(target.width) * static_cast<uint64_t>(target.height);
    // Clips left in it, then its own, which has a mask when one was set in place.
    for (; clips.size() > layer.clips; clips.pop_back()) {
        const int under = clips.size() > layer.clips + 1 ? clips[clips.size() - 2].mask : -1;
        if (clips.back().mask != under) --maskDepth;
    }
    target = layer.target;
    top = layer.top;
    surface = layer.surface;
    return layer;
}

const uint8_t* Canvas::Impl::Share(int y, const RectI& r, uint8_t opacity, const MaskPlane* mask) {
    const int w = r.Width();
    const size_t n = static_cast<size_t>(w);
    const uint8_t* share = Masked(full.data(), y, r.x0, w);
    if (opacity != 255) {
        k.mulRowBy(cov.data(), share, opacity, n);
        share = cov.data();
    }
    if (!mask) return share;
    const RectI inside = r.Intersect(mask->bounds);
    if (inside.Empty() || y < inside.y0 || y >= inside.y1) {
        k.mulRowBy(cov.data(), share, mask->outside, n);
        return cov.data();
    }
    const uint8_t* row = mask->alpha.data() + static_cast<ptrdiff_t>(y - mask->bounds.y0) * mask->bounds.Width() +
                         (inside.x0 - mask->bounds.x0);
    if (inside.Width() < w) {
        maskRow.assign(n, mask->outside);
        std::memcpy(maskRow.data() + (inside.x0 - r.x0), row, static_cast<size_t>(inside.Width()));
        row = maskRow.data();
    }
    k.mulRow(cov.data(), share, row, n);
    return cov.data();
}

void Canvas::EndLayer(BlendMode mode, uint8_t opacity, const MaskPlane* mask) {
    Impl& c = *impl_;
    if (c.layers.empty()) return;
    const Surface pixels = c.target;
    const Impl::LayerState layer = c.LeaveLayer();
    const RectI& r = layer.bounds;
    // The modes that take the channels together are in C++ alone.
    if (!c.Spend((mode < BlendMode::Hue ? 2 : 8) * Impl::Area(r))) return;
    const int w = r.Width();
    const size_t n = static_cast<size_t>(w);
    const BlendKernels& blend = *c.k.blend;
    for (int y = r.y0; y < r.y1; ++y) {
        // Hue and its like take 40 ns a pixel: the cancel flag cannot wait for a page of them.
        if (c.budget && !c.budget->Poll()) return;
        const uint32_t* row = pixels.Row(y - r.y0) + r.x0;
        if (layer.kind == Layer::Isolated && Blank(row, w)) continue;
        const uint8_t* const share = c.Share(y, r, opacity, mask);
        const bool whole = share == c.full.data();
        uint32_t* const dst = c.Dst(y, r.x0);
        if (layer.kind == Layer::OnBackdrop) {
            if (whole) {
                std::memcpy(dst, row, n * sizeof(uint32_t));
            } else {
                blend.between(dst, row, share, n);
            }
        } else if (mode == BlendMode::Normal && !whole) {
            c.SpanRow(y, r.x0, w, row, share, false);
        } else {
            if (!whole) {
                blend.scale(c.src.data(), row, share, n);
                row = c.src.data();
            }
            blend.modes[static_cast<size_t>(mode)](dst, row, n);
        }
    }
}

void Canvas::EndLayerAsMask(bool luminosity, uint32_t ground, const uint8_t* transfer, MaskPlane& mask) {
    Impl& c = *impl_;
    if (c.layers.empty()) return;
    const Surface pixels = c.target;
    mask.bounds = c.LeaveLayer().bounds;
    const size_t n = static_cast<size_t>(mask.bounds.Width());
    mask.alpha.resize(n * static_cast<size_t>(mask.bounds.Height()));
    if (!c.Spend(2 * Impl::Area(mask.bounds))) return;
    uint8_t* out = mask.alpha.data();
    for (int y = 0; y < pixels.height; ++y, out += n) {
        const uint32_t* const row = pixels.Row(y) + mask.bounds.x0;
        if (luminosity) {
            c.k.blend->luminosity(out, row, ground, n);
        } else {
            c.k.mulRowByAlpha(out, c.full.data(), row, n);
        }
        for (size_t i = 0; transfer && i < n; ++i) out[i] = transfer[out[i]];
    }
}

size_t Canvas::ClipDepth() const {
    return impl_->clips.size() - 1;
}

size_t Canvas::MaskBytes() const {
    const Impl& c = *impl_;
    size_t bytes = 0;
    for (size_t i = 0; i < c.maskDepth; ++i) bytes += c.masks[i].alpha.size();
    return bytes;
}

void Canvas::SetBudget(WorkBudget* budget) {
    impl_->budget = budget;
    impl_->raster.SetBudget(budget);
}

void Canvas::Trim(size_t bytes) {
    Impl& c = *impl_;
    c.raster.Trim(bytes);
    for (size_t i = c.maskDepth; i < c.masks.size(); ++i) {
        if (c.masks[i].alpha.capacity() > bytes) c.masks[i] = MaskBuffer();
    }
    if (c.spare.alpha.capacity() > bytes) c.spare = MaskBuffer();
    if (c.outline.Points().capacity() * sizeof(PointF) > bytes) c.outline = Path();
    // Of layers the outermost alone is kept: most pages have none in another.
    if (!c.layerPixels.empty()) {
        c.layerPixels.resize(1);
        PixelVector& first = c.layerPixels.front();
        if (first.capacity() * sizeof(uint32_t) > bytes) PixelVector().swap(first);
    }
}

void FillPixels(uint32_t* p, size_t n, uint32_t v) {
    FillRun(p, n, v);
}

} // namespace rgui::gfx
