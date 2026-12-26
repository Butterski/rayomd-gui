// SPDX-License-Identifier: Apache-2.0
#include "pdf/renderer.h"

#include "pdf/interpreter.h"
#include "pdf/numeric.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <mutex>
#include <vector>

namespace rgui::pdf {

void RenderStats::AddUnknown(std::string_view what) {
    for (const std::string& known : unknown) {
        if (known == what) return;
    }
    unknown.emplace_back(what);
}

namespace {

using gfx::Matrix;
using RayoMd::ExactMath::LRound;

// Scratch buffers a rendering thread keeps between pages; bigger ones are freed after the page.
constexpr size_t kKeptScratchBytes = 8u << 20;

} // namespace

const RenderEnvironment& DefaultRenderEnvironment() {
    static text::FontIndex index;
    static const RenderEnvironment environment = [] {
        index.Start();
        RenderEnvironment env;
        env.fontIndex = &index;
        env.images = &SharedImageCache();
        env.fonts = &SharedFontCache();
        env.streams = &SharedStreamCache();
        return env;
    }();
    return environment;
}

int RenderHeight(double boxWidth, double boxHeight, int widthPx) {
    if (widthPx <= 0 || widthPx > kMaxRenderSide) return 0;
    if (!(boxWidth > 0) || !(boxHeight > 0) || !Finite(boxWidth) || !Finite(boxHeight)) return 0;
    const double s = widthPx / boxWidth;
    const double h = boxHeight * s;
    if (!(h < kMaxPageRows + 0.5)) return 0;
    return std::max(1, static_cast<int>(LRound(h)));
}

namespace {

// The groups a band filled, as a BandIndex keeps them: those that can be passed over.
std::shared_ptr<const std::vector<BandIndex::Group>> Kept(std::vector<BandIndex::Group>& groups) {
    const auto drop = [](const BandIndex::Group& g) { return g.end == 0 || !(g.top > -kInfinity && g.bottom < kInfinity); };
    groups.erase(std::remove_if(groups.begin(), groups.end(), drop), groups.end());
    groups.shrink_to_fit();
    return std::make_shared<const std::vector<BandIndex::Group>>(std::move(groups));
}

// Pixel storage of dropped render images (NewRecycledImage), for the next render.
constexpr size_t kRecycledBuffers = 4;
constexpr size_t kRecycledBufferBytes = 32u << 20;

struct PixelPool {
    std::mutex mutex;
    std::vector<gfx::PixelVector> buffers;
};

// Never destroyed: images may be dropped during the process's exit.
PixelPool& Pixels() {
    static PixelPool* const pool = new PixelPool;
    return *pool;
}

// Storage for `n` pixels: the kept buffer that fits best (at least n, at most a quarter more: a
// strip's for an A4 page at the same width), else none.
gfx::PixelVector TakePixels(size_t n) {
    PixelPool& pool = Pixels();
    std::lock_guard<std::mutex> lock(pool.mutex);
    size_t best = pool.buffers.size();
    for (size_t i = 0; i < pool.buffers.size(); i++) {
        const size_t capacity = pool.buffers[i].capacity();
        if (capacity >= n && capacity - n <= n / 4 &&
            (best == pool.buffers.size() || capacity < pool.buffers[best].capacity())) {
            best = i;
        }
    }
    if (best == pool.buffers.size()) return {};
    gfx::PixelVector out = std::move(pool.buffers[best]);
    pool.buffers.erase(pool.buffers.begin() + static_cast<std::ptrdiff_t>(best));
    return out;
}

void RecyclePixels(gfx::PixelVector&& pixels) {
    if (pixels.capacity() == 0 || pixels.capacity() > kRecycledBufferBytes / sizeof(uint32_t)) return;
    gfx::PixelVector dropped;
    PixelPool& pool = Pixels();
    std::lock_guard<std::mutex> lock(pool.mutex);
    if (pool.buffers.size() >= kRecycledBuffers) {
        dropped = std::move(pool.buffers.front());  // the oldest, freed after the lock
        pool.buffers.erase(pool.buffers.begin());
    }
    pool.buffers.push_back(std::move(pixels));
}

// Rows [top, top + rows) of page `page`, MediaBox `box`, at `widthPx`, of the page's `heightPx`
// (RenderHeight), the band checked against the limits by the caller.
bool RenderRows(const PdfFile& file, int page, const PdfRect& box, int widthPx, int heightPx, int top, int rows,
                gfx::Image& out, RenderStats& st, const RenderEnvironment& environment, BandIndex* index) {
    const double s = widthPx / box.Width();
    const uint64_t bandPixels = static_cast<uint64_t>(widthPx) * static_cast<uint64_t>(rows);
    PageWork work;
    work.cancel = environment.cancel;
    work.geometry = RenderLimits::kGeometry;
    work.pixels = RenderLimits::kPixelsPerPagePixel * bandPixels + RenderLimits::kPixelsBase;
    work.dashes = RenderLimits::kDashes;
    work.decode = RenderLimits::kDecode;
    if (!work.Poll()) {
        st.cancelled = true;
        return false;
    }
    Band band{s, static_cast<double>(top), static_cast<double>(top) + rows};
    std::shared_ptr<const std::vector<BandIndex::Group>> groups;
    std::vector<BandIndex::Group> filled;
    bool fill = false, asGroup = false;
    if (index && rows < heightPx) {
        groups = index->Get(fill, asGroup);
        band.skip = groups.get();
        if (fill) band.fill = &filled;
    }
    const uint64_t pixelLimit = work.pixels;
    gfx::PixelVector pixels = TakePixels(static_cast<size_t>(bandPixels));
    gfx::Fill(pixels, static_cast<size_t>(bandPixels), 0xFFFFFFFFu);
    Scratch& scratch = ThreadScratch();
    scratch.glyphs.BeginFrame();
    scratch.canvas.SetTarget(gfx::Surface{pixels.data(), widthPx, rows, widthPx}, top);
    scratch.canvas.SetBudget(&work);
    // Once, or once more from the start for a page that turns out to need drawing as a group.
    for (bool again = true; again;) {
        Interpreter interpreter(file, environment, st, scratch, work, Matrix{s, 0, 0, -s, -box.x0 * s, box.y1 * s},
                                RenderLimits::kMaskPerPagePixel * bandPixels + RenderLimits::kMaskBase,
                                rows < heightPx ? &band : nullptr);
        std::string_view content;
        std::string error;
        const bool read = file.PageContent(page, content, &error);
        const PdfValue& resources = file.PageResources(page);
        asGroup = asGroup || (read && interpreter.WantsGroup(resources));
        if (read && asGroup) {
            interpreter.RunAsGroup(content, resources);
        } else if (read) {
            interpreter.Run(content, resources, 0);
        } else {
            st.AddUnknown(error.empty() ? "contents" : error);
        }
        again = interpreter.NeedsGroup();
        if (again) {
            asGroup = true;
            st = RenderStats();
            filled.clear();
            gfx::Fill(pixels, static_cast<size_t>(bandPixels), 0xFFFFFFFFu);
            scratch.canvas.SetTarget(gfx::Surface{pixels.data(), widthPx, rows, widthPx}, top);
            continue;
        }
        // An index is kept only of the whole content, read to its end.
        if (fill) {
            const bool whole = read && !interpreter.Stopped() && work.stop == gfx::WorkBudget::Stop::None;
            index->Fill(whole ? Kept(filled) : nullptr, asGroup);
        }
    }
    scratch.canvas.SetBudget(nullptr);
    scratch.canvas.SetTarget(gfx::Surface{});
    // A page with unusually large paths, masks or outlines leaves no big buffers behind.
    scratch.canvas.Trim(kKeptScratchBytes);
    for (gfx::Path* path : {&scratch.glyphPath, &scratch.userPath}) {
        if (path->Points().capacity() * sizeof(gfx::PointF) > kKeptScratchBytes) *path = gfx::Path();
    }
    st.geometry = RenderLimits::kGeometry - work.geometry;
    st.pixels = pixelLimit - work.pixels;
    st.dashes = RenderLimits::kDashes - work.dashes;
    st.decoded = RenderLimits::kDecode - work.decode;
    st.glyphCacheBytes = scratch.glyphs.Bytes();
    switch (work.stop) {
    case gfx::WorkBudget::Stop::None: break;
    case gfx::WorkBudget::Stop::Cancelled:
        st.cancelled = true;
        RecyclePixels(std::move(pixels));
        return false;
    case gfx::WorkBudget::Stop::Geometry: st.AddUnknown("geometry"); break;
    case gfx::WorkBudget::Stop::Pixels:
    case gfx::WorkBudget::Stop::Dashes:
    case gfx::WorkBudget::Stop::Decode: st.AddUnknown("budget"); break;
    }
    out.width = widthPx;
    out.height = rows;
    out.pixels = std::move(pixels);
    out.opaque = true;
    return true;
}

// The page's height at `widthPx` and its MediaBox, 0 for a page that does not exist or has none.
int PageHeight(const PdfFile& file, int page, int widthPx, PdfRect& box) {
    if (page < 0 || page >= file.PageCount()) return 0;
    box = file.PageMediaBox(page);
    return RenderHeight(box.Width(), box.Height(), widthPx);
}

bool BandFits(int widthPx, int rows) {
    return rows <= kMaxRenderSide && static_cast<uint64_t>(widthPx) * static_cast<uint64_t>(rows) <= kMaxRenderPixels;
}

} // namespace

bool RenderPage(const PdfFile& file, int page, int widthPx, gfx::Image& out, RenderStats* stats,
                const RenderEnvironment& environment) {
    RenderStats local;
    RenderStats& st = stats ? *stats : local;
    st = RenderStats();
    PdfRect box;
    const int heightPx = PageHeight(file, page, widthPx, box);
    if (heightPx == 0 || !BandFits(widthPx, heightPx)) return false;
    return RenderRows(file, page, box, widthPx, heightPx, 0, heightPx, out, st, environment, nullptr);
}

bool RenderPage(const PdfFile& file, int page, int widthPx, gfx::Image& out, RenderStats* stats) {
    return RenderPage(file, page, widthPx, out, stats, DefaultRenderEnvironment());
}

bool RenderPageRows(const PdfFile& file, int page, int widthPx, int top, int rows, gfx::Image& out,
                    RenderStats* stats, const RenderEnvironment& environment, BandIndex* index) {
    RenderStats local;
    RenderStats& st = stats ? *stats : local;
    st = RenderStats();
    PdfRect box;
    const int heightPx = PageHeight(file, page, widthPx, box);
    if (heightPx == 0 || top < 0 || rows < 1 || top >= heightPx || rows > heightPx - top || !BandFits(widthPx, rows)) {
        return false;
    }
    return RenderRows(file, page, box, widthPx, heightPx, top, rows, out, st, environment, index);
}

std::shared_ptr<const std::vector<BandIndex::Group>> BandIndex::Get(bool& fill, bool& asGroup) {
    std::lock_guard<std::mutex> lock(mutex_);
    asGroup = asGroup_;
    fill = !groups_ && !filling_;
    filling_ = filling_ || fill;
    return groups_;
}

void BandIndex::Fill(std::shared_ptr<const std::vector<Group>> groups, bool asGroup) {
    std::lock_guard<std::mutex> lock(mutex_);
    filling_ = false;
    if (!groups) return;
    groups_ = std::move(groups);
    asGroup_ = asGroup;
}

std::shared_ptr<gfx::Image> NewRecycledImage() {
    return std::shared_ptr<gfx::Image>(new gfx::Image(), [](gfx::Image* image) {
        RecyclePixels(std::move(image->pixels));
        delete image;
    });
}

size_t BandIndex::Bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return groups_ ? groups_->capacity() * sizeof(Group) : 0;
}

} // namespace rgui::pdf
