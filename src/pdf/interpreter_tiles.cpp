// SPDX-License-Identifier: Apache-2.0
// Content drawn apart from the page and set down where it is wanted: the glyphs of Type 3 fonts (ISO 32000-1
// section 9.6.5) and the cells of tiling patterns (8.7.3), with the shading patterns beside them.
#include "gfx/shader.h"
#include "pdf/interpreter.h"
#include "pdf/lru.h"
#include "pdf/numeric.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace rgui::pdf {
namespace {

using gfx::Matrix;
using RayoMd::ExactMath::Floor;
using RayoMd::ExactMath::LRound;
using RayoMd::ExactMath::Sqrt;

constexpr int kMaxNesting = 16;

// The tiles of glyphs that every rendering thread has drawn, so that an emoji is drawn once for all pages.
constexpr size_t kGlyphTileBytes = size_t(16) << 20;
using GlyphTiles = LruCache<TileKey, GlyphTile, TileKeyHash>;
GlyphTiles& SharedGlyphTiles() {
    static GlyphTiles tiles(kGlyphTileBytes);
    return tiles;
}
// Sides a glyph's tile has at most; larger glyphs are run where they stand.
constexpr double kMaxGlyphSide = 512;

// Cells of this many pixels or more are run where they lie; smaller ones once, on a tile.
constexpr double kLargeCell = 1 << 16;
// A tile holds as many cells as make it this long, at most kMaxCells a side: a step that is no whole number
// of pixels is rounded once for all of them.
constexpr double kTileSide = 16;
constexpr int kMaxCells = 8;
// Pixels no tile is as long as.
constexpr double kLongest = 1 << 28;
// The pixels that a cell narrower than one is drawn with, whose mean it is.
constexpr int kMeanOf = 8;
// Cells on a tile at most, with those that reach into it.
constexpr double kMaxCellsRun = 4096;

double Abs(double v) { return v < 0 ? -v : v; }

// Whether `m` has no turn or slant that would show over kMaxGlyphSide pixels.
bool Straight(double along, double across) { return Abs(across) <= 3e-5 * Abs(along); }

// The box that a rectangle becomes under `m`.
PdfRect BoxOf(const Matrix& m, const PdfRect& r) {
    PdfRect box;
    for (int i = 0; i < 4; i++) {
        double x = 0, y = 0;
        m.Apply(i & 1 ? r.x1 : r.x0, i & 2 ? r.y1 : r.y0, x, y);
        box = i == 0 ? PdfRect{x, y, x, y}
                     : PdfRect{std::min(box.x0, x), std::min(box.y0, y), std::max(box.x1, x), std::max(box.y1, y)};
    }
    return box;
}

// What the first operator of a glyph says of it.
struct GlyphStart {
    bool colored = true;  // d0, or neither
    PdfRect box;          // of d1, in glyph space
};
GlyphStart StartOf(std::string_view content) {
    constexpr size_t kFar = 256;  // it is read again and again
    GlyphStart start;
    ContentLexer lexer(content.substr(0, kFar));
    std::string_view op;
    std::vector<PdfValue> ops;
    if (!lexer.Next(op, ops) || op != "d1") return start;
    start.colored = false;
    if (ops.size() != 6 || !std::all_of(ops.begin(), ops.end(), [](const PdfValue& v) { return v.IsNumber(); })) return start;
    const double x0 = ops[2].Number(), y0 = ops[3].Number(), x1 = ops[4].Number(), y1 = ops[5].Number();
    start.box = {std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1)};
    return start;
}

// `m` with the box moved to whole pixels along the axes where cells touch: a pixel shared by two, each covering
// a part of it, would let the page through between them.
Matrix OnPixels(const Matrix& m, const PdfRect& box, const double (&step)[2]) {
    const bool upright = Straight(m.a, m.b) && Straight(m.d, m.c);
    if (!upright && !(Straight(m.b, m.a) && Straight(m.c, m.d))) return m;
    const PdfRect r = BoxOf(m, box);
    const double low[2] = {r.x0, r.y0}, high[2] = {r.x1, r.y1}, size[2] = {box.Width(), box.Height()};
    double scale[2] = {1, 1}, move[2] = {0, 0};
    for (int i = 0; i < 2; i++) {  // of the pixels
        const int k = upright ? i : 1 - i;
        const double from = Floor(low[i] + 0.5), to = Floor(high[i] + 0.5);
        if (Abs(size[k] - step[k]) > 1e-3 * step[k] || !(to > from)) continue;
        scale[i] = (to - from) / (high[i] - low[i]);
        move[i] = from - low[i] * scale[i];
    }
    return m.Multiply(Matrix{scale[0], 0, 0, scale[1], move[0], move[1]});
}

bool Hollow(const PdfRect& r) { return !(r.x1 > r.x0 && r.y1 > r.y0); }

} // namespace

size_t TileKeyHash::operator()(const TileKey& key) const {
    uint32_t a = 0, d = 0;
    std::memcpy(&a, &key.a, sizeof a);
    std::memcpy(&d, &key.d, sizeof d);
    uint64_t h = static_cast<uint64_t>(key.font) << 16 | static_cast<uint64_t>(key.code) << 8 | key.phase;
    for (const uint32_t part : {a, d, key.fill, key.stroke}) h = (h ^ part) * 0x9E3779B97F4A7C15ull ^ h >> 29;
    return static_cast<size_t>(h ^ h >> 32);
}

bool Interpreter::TooDeep(const PdfValue& content) {
    const Nest* nest = nest_;
    // What is drawn through a mask may be what the mask is made of; SoftMask::making ends that.
    while (nest && nest->content != &content) nest = nest->mask ? nullptr : nest->outer;
    if (depth_ < kMaxNesting && !nest) return false;
    Refuse("form-depth");
    return true;
}

void Interpreter::Enter(Aside& aside, const PdfValue* content) {
    Enter(static_cast<Nest&>(aside), content);
    std::swap(aside.patterns, patterns_);
    aside.heldShaderBytes = std::exchange(heldShaderBytes_, 0);
    aside.fill = std::exchange(fill_, nullptr);
    aside.isolated = std::exchange(isolated_, true);
    aside.blind = std::exchange(blind_, false);
    aside.uncolored = std::exchange(uncolored_, false);
    gs_ = GState();
    gs_.fill.space = gs_.stroke.space = ColorSpace::Device(1).get();
    gs_.clips = clipDepth_;
}

void Interpreter::Leave(Aside& aside) {
    std::swap(aside.patterns, patterns_);
    heldShaderBytes_ = aside.heldShaderBytes;
    fill_ = aside.fill;
    isolated_ = aside.isolated;
    blind_ = aside.blind;
    uncolored_ = aside.uncolored;
    Leave(static_cast<Nest&>(aside));
}

// ---- glyphs --------------------------------------------------------------------------

void Interpreter::ShowType3(const PdfFont& font, const Type3Font& glyphs, std::string_view bytes) {
    // What a glyph covers it says itself, if at all: anywhere, for a band's index.
    if (fill_) NoteRows(-kInfinity, kInfinity);
    // ISO 32000-1 has no rendering mode for these fonts, but text that is not to be seen may lie over a picture
    // of itself: poppler leaves it out, too.
    if (gs_.mode == 3) return SkipText(font, bytes);
    // Here, so that the page's patterns are counted as the page's.
    if (gs_.fill.pattern) PaintOf(gs_.fill);
    if (gs_.stroke.pattern) PaintOf(gs_.stroke);
    const Matrix toText =
        glyphs.matrix.Multiply(Matrix{gs_.fontSize * gs_.hscale, 0, 0, gs_.fontSize, 0, gs_.rise});
    size_t at = 0;
    PdfGlyph g;
    while (!halt_ && font.Next(bytes, at, g) && CountGlyph()) {
        // The other rendering modes have no say in these fonts.
        if (g.shown) DrawType3(glyphs, static_cast<uint8_t>(g.glyph), toText.Multiply(tm_).Multiply(gs_.ctm));
        Advance(g, false);
    }
}

void Interpreter::DrawType3(const Type3Font& font, uint8_t code, const Matrix& toDevice) {
    const Matrix& m = toDevice;
    if (!Finite(m.a + m.b + m.c + m.d + m.e + m.f) || TooDeep(file_.Resolve(*font.procs[code]))) return;
    const bool straight = Straight(m.a, m.b) && Straight(m.d, m.c) && m.a != 0 && m.d != 0;
    if (straight && Abs(m.e) < 1e8 && Abs(m.f) < 1e8) {
        // As other letters: at the quarter of a pixel to the right, and on a row or, in forms, at the nearest.
        const bool between = floor_ > 0;
        const double x = between ? m.e + 0.125 : m.e, y = between ? Floor(m.f + 0.125) : m.f;
        const int down = between ? static_cast<int>((m.f + 0.125 - y) * 4) : 0;
        TileKey key;
        key.font = font.id;
        key.a = ToFloat(m.a);
        key.d = ToFloat(m.d);
        key.code = code;
        key.phase = static_cast<uint8_t>(static_cast<int>((x - Floor(x)) * 4) | down << 2);
        std::shared_ptr<const GlyphTile> tile = TileOf(font, key);
        if (tile && tile->kind == GlyphTile::Kind::Colored) {
            // Colours it does not set are those of the text.
            key.fill = gs_.fill.color;
            key.stroke = gs_.stroke.color;
            const bool colors = !uncolored_ && !gs_.fill.pattern && !gs_.stroke.pattern && gs_.fill.paintable &&
                                gs_.stroke.paintable;
            tile = colors ? TileOf(font, key) : nullptr;
        }
        if (halt_ || work_.Stopped()) return;
        if (tile && tile->kind != GlyphTile::Kind::InPlace) {
            const int column = static_cast<int>(Floor(x)), row = static_cast<int>(LRound(y));
            const RectI& r = tile->place;
            const RectI place{column + r.x0, row + r.y0, column + r.x1, row + r.y1};
            if (tile->kind == GlyphTile::Kind::Picture) {
                canvas_.DrawPixels(tile->pixels.data(), r.Width(), place, gs_.fill.alpha);
            } else if (gs_.fill.Paints() && !r.Empty()) {
                canvas_.DrawMask(tile->alpha.data(), r.Width(), place, PaintOf(gs_.fill));
            }
            return;
        }
    }
    PdfData content;
    if (Content(*font.procs[code], content)) RunGlyph(font, code, content.bytes, m, nullptr);
}

// The glyph of `key`, of the page's, of all or drawn now; nullptr once the work is stopped.
std::shared_ptr<const GlyphTile> Interpreter::TileOf(const Type3Font& font, const TileKey& key) {
    const auto found = glyphTiles_.find(key);
    if (found != glyphTiles_.end()) return found->second;
    std::shared_ptr<const GlyphTile> tile = SharedGlyphTiles().Find(key);
    if (!tile) {
        tile = MakeGlyphTile(font, key);
        if (!tile) return nullptr;
        tile = SharedGlyphTiles().Insert(key, tile, tile->Bytes());
    }
    if (glyphTileBytes_ > kGlyphTileBytes) {
        glyphTiles_.clear();
        glyphTileBytes_ = 0;
    }
    glyphTileBytes_ += tile->Bytes() + sizeof key;
    glyphTiles_.emplace(key, tile);
    return tile;
}

std::shared_ptr<const GlyphTile> Interpreter::MakeGlyphTile(const Type3Font& font, const TileKey& key) {
    constexpr uint64_t kUnits = 1000;  // beside what is run, for the room it takes
    auto tile = std::make_shared<GlyphTile>();
    PdfData content;
    if (!work_.Pay(kUnits) || !Content(*font.procs[key.code], content)) return work_.Stopped() ? nullptr : tile;
    const GlyphStart start = StartOf(content.bytes);
    if (start.colored && key.fill == 0) {
        tile->kind = GlyphTile::Kind::Colored;
        return tile;
    }
    const PdfRect own = Hollow(start.box) ? PdfRect{font.box[0], font.box[1], font.box[2], font.box[3]} : start.box;
    if (Hollow(own)) return tile;
    // A pixel more on every side: what is drawn there tells that the box is too small.
    Matrix m{static_cast<double>(key.a), 0, 0, static_cast<double>(key.d), (key.phase & 3) / 4.0, (key.phase >> 2) / 4.0};
    const PdfRect box = BoxOf(m, own);
    const double left = Floor(box.x0) - 1, top = Floor(box.y0) - 1;
    const double width = Floor(box.x1) + 2 - left, height = Floor(box.y1) + 2 - top;
    if (!(width <= kMaxGlyphSide && height <= kMaxGlyphSide)) return tile;
    const int w = static_cast<int>(width), h = static_cast<int>(height);
    if (!canvas_.BeginTile(w, h)) return work_.Stopped() ? nullptr : tile;
    m.e -= left;
    m.f -= top;
    const bool around = std::exchange(same_, true);
    const PdfValue* const borrowed = std::exchange(borrowed_, font.resources ? nullptr : resources_);
    RunGlyph(font, key.code, content.bytes, m, &key);
    borrowed_ = borrowed;
    const bool same = std::exchange(same_, around);
    gfx::PixelVector pixels;
    canvas_.EndTile(pixels);
    if (work_.Stopped() || halt_ == kStopped) return nullptr;
    if (!same) return tile;
    // What there is of it.
    RectI drawn{w, h, 0, 0};
    for (int y = 0; y < h; y++) {
        const uint32_t* const row = pixels.data() + static_cast<ptrdiff_t>(y) * w;
        for (int x = 0; x < w; x++) {
            if (row[x] == 0) continue;
            drawn = {std::min(drawn.x0, x), std::min(drawn.y0, y), std::max(drawn.x1, x + 1), y + 1};
        }
    }
    if (!drawn.Empty() && (drawn.x0 == 0 || drawn.y0 == 0 || drawn.x1 == w || drawn.y1 == h)) return tile;
    if (drawn.Empty()) drawn = {};
    tile->kind = start.colored ? GlyphTile::Kind::Picture : GlyphTile::Kind::Mask;
    const int x0 = static_cast<int>(left), y0 = static_cast<int>(top);
    tile->place = {x0 + drawn.x0, y0 + drawn.y0, x0 + drawn.x1, y0 + drawn.y1};
    const size_t count = static_cast<size_t>(drawn.Width()) * static_cast<size_t>(drawn.Height());
    start.colored ? tile->pixels.reserve(count) : tile->alpha.reserve(count);
    for (int y = drawn.y0; y < drawn.y1; y++) {
        const uint32_t* const row = pixels.data() + static_cast<ptrdiff_t>(y) * w;
        if (start.colored) {
            tile->pixels.insert(tile->pixels.end(), row + drawn.x0, row + drawn.x1);
        } else {
            for (int x = drawn.x0; x < drawn.x1; x++) tile->alpha.push_back(static_cast<uint8_t>(row[x] >> 24));
        }
    }
    return tile;
}

// Runs a glyph: for the tile `tile`, or where it stands, in the state of the text.
void Interpreter::RunGlyph(const Type3Font& font, uint8_t code, std::string_view content, const Matrix& toDevice,
                           const TileKey* tile) {
    const bool colored = StartOf(content).colored;
    Aside aside;
    Enter(aside, &file_.Resolve(*font.procs[code]));
    if (!tile) {
        const uint32_t clips = gs_.clips;
        gs_ = stack_.back();
        gs_.clips = clips;
        // These the text has as a whole.
        gs_.blend = gfx::BlendMode::Normal;
        gs_.mask = nullptr;
        isolated_ = aside.isolated;
        blind_ = aside.blind;
    } else if (colored) {
        gs_.fill.color = tile->fill;
        gs_.stroke.color = tile->stroke;
    }
    // Its ink is that of letters, also for what it strokes.
    if (!colored) gs_.stroke = gs_.fill;
    gs_.ctm = base_ = toDevice;
    uncolored_ = !colored || aside.uncolored;
    Run(content, font.resources ? *font.resources : *aside.resources);
    Leave(aside);
}

// ---- patterns ------------------------------------------------------------------------

// The pattern that `ops` name as the ink. It lies in the space of the content that names it, whatever the CTM
// is. One without colours takes the components before its name.
void Interpreter::SetPattern(Ink& ink, const Operands& ops) {
    ink.paintable = false;
    ink.pattern = nullptr;
    const PdfValue* entry = nullptr;
    const PdfValue& dict = Resource("Pattern", ops.back().Name(), &entry);
    const int64_t type = file_.Get(dict, "PatternType").Int(0);
    if (type != 2 && !(type == 1 && dict.IsStream())) return stats_.AddUnknown("pattern:missing");
    uint32_t color = 0;
    if (type == 1 && file_.Get(dict, "PaintType").Int(1) == 2) {
        const ColorSpace* const base = ink.space ? ink.space->Base() : nullptr;
        double c[ColorSpace::kMaxComponents];
        const Operands parts(ops.begin(), ops.end() - 1);
        if (!base || !Numbers(parts, static_cast<size_t>(base->Components()), c) || !work_.Pay(base->Cost())) return;
        color = base->Rgb(c);
        if (!base->Marks()) return;
    }
    if (!Finite(base_.a + base_.b + base_.c + base_.d + base_.e + base_.f)) return;
    const PlaceKey key = KeyOf(dict, base_, color);
    auto found = patterns_.find(key);
    if (found == patterns_.end()) {
        constexpr uint64_t kUnits = 2000;  // for the room it takes, too
        if (!work_.Pay(kUnits)) return;
        double m[6] = {1, 0, 0, 1, 0, 0};
        file_.Numbers(file_.Get(dict, "Matrix"), m, 6);
        // What its own state asks for is not looked at.
        if (file_.Get(dict, "ExtGState").IsDict()) stats_.AddUnknown("pattern:ExtGState");
        PlacedPattern pattern;
        if (type == 1) {
            pattern.cell = entry;
        } else {
            pattern.shading = ShadingOf(dict.Find("Shading"));
        }
        pattern.color = color;
        pattern.toDevice = Matrix{m[0], m[1], m[2], m[3], m[4], m[5]}.Multiply(base_);
        found = patterns_.emplace(key, std::move(pattern)).first;
    }
    if (!found->second.shading && !found->second.cell) return;
    ink.pattern = &found->second;
    ink.paintable = true;
}

// The pattern's shader, which is right within the clip; nullptr when it paints nothing.
const gfx::Shader* Interpreter::ShaderOf(PlacedPattern& pattern) {
    const RectI clip = canvas_.ClipBounds();
    if (pattern.placed && clip.Intersect(pattern.known) == clip) return pattern.shader.get();
    if (clip.Empty()) return nullptr;
    if (pattern.shading) {
        pattern.known = canvas_.SurfaceBounds();
        pattern.shader = pattern.shading->Place(pattern.toDevice, pattern.known, true, work_);
    } else {
        // Most are for one place: made for what is asked first, and for all when that is not enough.
        const RectI area = pattern.placed ? canvas_.SurfaceBounds() : clip;
        pattern.known = area;
        pattern.shader = MakeTiles(pattern, area);
    }
    pattern.placed = true;
    const size_t bytes = pattern.shader ? pattern.shader->Bytes() : 0;
    if (bytes > 0 && heldShaderBytes_ + bytes > RenderLimits::kHeldShaderBytes) {
        // The others are made again, and paid again, when they are painted with again; not those in use.
        heldShaderBytes_ = 0;
        for (auto& [key, other] : patterns_) {
            if (&other == &pattern) continue;
            if (&other == gs_.fill.pattern || &other == gs_.stroke.pattern) {
                heldShaderBytes_ += other.shader ? other.shader->Bytes() : 0;
                continue;
            }
            other.shader.reset();
            other.placed = false;
        }
    }
    heldShaderBytes_ += bytes;
    return pattern.shader.get();
}

// Large cells become a picture of `area`; small ones a tile, laid on whole pixels when it is upright, else
// mixed. Which of them, and where they lie, does not depend on `area`.
std::unique_ptr<gfx::Shader> Interpreter::MakeTiles(PlacedPattern& pattern, const RectI& area) {
    const PdfValue& dict = file_.Resolve(*pattern.cell);
    PdfRect box;
    if (!file_.Rect(file_.Get(dict, "BBox"), box) || Hollow(box)) return nullptr;
    double step[2] = {box.Width(), box.Height()};
    const char* const names[2] = {"XStep", "YStep"};
    for (int i = 0; i < 2; i++) {
        double v = 0;
        if (file_.Number(file_.Get(dict, names[i]), v) && Finite(v) && v != 0) step[i] = Abs(v);
    }
    // The steps on the page.
    const Matrix& m = pattern.toDevice;
    const double ax = m.a * step[0], ay = m.b * step[0], bx = m.c * step[1], by = m.d * step[1];
    const double cell = Abs(ax * by - ay * bx);
    if (!Finite(cell + m.e + m.f) || !(cell > 0)) return nullptr;
    gfx::PixelVector pixels;
    if (cell >= kLargeCell) {
        const Matrix toArea = m.Multiply(Matrix::Translate(-area.x0, -area.y0));
        if (!RunCells(pattern, box, step, toArea, area.Width(), area.Height(), pixels)) return nullptr;
        return std::make_unique<gfx::PictureShader>(area, std::move(pixels), 0);
    }

    const bool upright = Straight(ax, ay) && Straight(by, bx), quarter = Straight(ay, ax) && Straight(bx, by);
    pattern.known = canvas_.SurfaceBounds();  // what is made from here on is right everywhere
    // Along the tile's sides: how long a step is, how many are on it, and the pixels they are drawn with.
    double length[2] = {upright ? Abs(ax) : quarter ? Abs(bx) : Sqrt(ax * ax + ay * ay),
                        upright ? Abs(by) : quarter ? Abs(ay) : Sqrt(bx * bx + by * by)};
    if (!(length[0] + length[1] < kLongest)) return nullptr;
    int side[2], drawn[2];
    double scale[2];
    for (int i = 0; i < 2; i++) {
        const bool thin = length[i] < 1;
        const double cells =
            !thin && length[i] < kTileSide ? std::min(-Floor(-kTileSide / length[i]), double(kMaxCells)) : 1;
        length[i] *= cells;
        const double whole = Floor(length[i] + 0.5);
        // An upright tile keeps the size of its cells and has a part of the next; another is made to fit.
        const bool fits = !upright && !quarter;
        scale[i] = thin ? kMeanOf / length[i] : fits ? whole / length[i] : 1;
        side[i] = thin ? 1 : static_cast<int>(fits ? whole : -Floor(-length[i]) + 1);
        drawn[i] = thin ? kMeanOf : side[i];
        if (thin) length[i] = 1;
        if (fits) length[i] = cells * step[i];  // in the pattern's space from here on
    }
    Matrix toTile;
    if (upright || quarter) {
        toTile = m.Multiply(Matrix::Translate(-m.e, -m.f)).Multiply(Matrix::Scale(scale[0], scale[1]));
    } else {
        toTile = Matrix::Scale(drawn[0] / length[0], drawn[1] / length[1]);
    }
    if (!RunCells(pattern, box, step, toTile, drawn[0], drawn[1], pixels)) return nullptr;
    // A side that was drawn larger to be the mean of it.
    if (drawn[0] != side[0] || drawn[1] != side[1]) {
        const int across = drawn[0] / side[0], down = drawn[1] / side[1];
        gfx::PixelVector mean(static_cast<size_t>(side[0]) * static_cast<size_t>(side[1]));
        for (int i = 0; i < side[0] * side[1]; i++) {
            uint32_t sums[4] = {};
            for (int k = 0; k < across * down; k++) {
                const int x = i % side[0] * across + k % across, y = i / side[0] * down + k / across;
                const uint32_t pixel = pixels[static_cast<size_t>(y) * static_cast<size_t>(drawn[0]) + static_cast<size_t>(x)];
                for (int c = 0; c < 4; c++) sums[c] += pixel >> 8 * c & 255;
            }
            uint32_t& out = mean[static_cast<size_t>(i)];
            out = 0;
            for (int c = 0; c < 4; c++) out |= sums[c] / static_cast<uint32_t>(across * down) << 8 * c;
        }
        pixels = std::move(mean);
    }
    if (upright || quarter) {
        return std::make_unique<gfx::TileShader>(std::move(pixels), side[0], gfx::TileSteps(m.e, length[0]),
                                                 gfx::TileSteps(m.f, length[1]));
    }
    Matrix back;
    if (!m.Invert(back)) return nullptr;
    back = back.Multiply(Matrix::Scale(side[0] / length[0], side[1] / length[1]));
    if (!Finite(back.a + back.b + back.c + back.d + back.e + back.f)) return nullptr;
    return std::make_unique<gfx::TurnedTileShader>(std::move(pixels), side[0], side[1], back, work_);
}

// Draws every cell that reaches into a tile of width x height pixels, `toTile` from the pattern's space.
bool Interpreter::RunCells(const PlacedPattern& pattern, const PdfRect& box, const double (&step)[2], const Matrix& toTile,
                           int width, int height, gfx::PixelVector& out) {
    constexpr uint64_t kUnits = 500;  // a cell, beside what is run
    const PdfValue& cell = file_.Resolve(*pattern.cell);
    Matrix back;
    PdfData content;
    if (TooDeep(cell) || !toTile.Invert(back) || !Content(*pattern.cell, content)) return false;
    const PdfRect seen = BoxOf(back, {0, 0, static_cast<double>(width), static_cast<double>(height)});
    // Cells i of which some lies within: step i + box.x1 > seen.x0 and step i + box.x0 < seen.x1.
    const double i0 = Floor((seen.x0 - box.x1) / step[0]) + 1, i1 = -Floor(-(seen.x1 - box.x0) / step[0]);
    const double j0 = Floor((seen.y0 - box.y1) / step[1]) + 1, j1 = -Floor(-(seen.y1 - box.y0) / step[1]);
    // Beyond 1e15 one cell more is the same number.
    if (!(Abs(i0) + Abs(i1) + Abs(j0) + Abs(j1) < 1e15) || (i1 - i0) * (j1 - j0) > kMaxCellsRun) {
        stats_.AddUnknown("pattern:tiling");
        return false;
    }
    if (!canvas_.BeginTile(width, height)) {
        if (!work_.Stopped()) Refuse("group-budget");
        return false;
    }
    const PdfValue& resources = file_.Get(cell, "Resources");
    Aside aside;
    Enter(aside, nullptr);
    if (pattern.color != 0) gs_.fill.color = gs_.stroke.color = pattern.color;
    uncolored_ = pattern.color != 0;
    gfx::Path edge;
    edge.AddRect(ToFloat(box.x0), ToFloat(box.y0), ToFloat(box.Width()), ToFloat(box.Height()));
    for (double j = j0; j < j1; j++) {
        for (double i = i0; i < i1 && halt_ != kStopped && work_.Pay(kUnits); i++) {
            Nest nest;
            Enter(nest, &cell);
            gs_.ctm = base_ = OnPixels(Matrix::Translate(i * step[0], j * step[1]).Multiply(toTile), box, step);
            Clip(edge, gfx::FillRule::NonZero);
            if (!canvas_.ClipBounds().Empty()) Run(content.bytes, resources.IsDict() ? resources : *aside.resources);
            Leave(nest);
        }
        if (work_.Stopped() || halt_ == kStopped) break;
    }
    Leave(aside);
    canvas_.EndTile(out);
    return !work_.Stopped();
}

} // namespace rgui::pdf
