// SPDX-License-Identifier: Apache-2.0
#include "pdf/interpreter.h"

#include "common/thread_object.h"
#include "pdf/numeric.h"

#include <algorithm>
#include <utility>

namespace rgui::pdf {
namespace {

using RayoMd::ExactMath::Floor;
using RayoMd::ExactMath::LRound;

constexpr size_t kMaxSaves = 64;
// Groups a band notes at most (BandIndex): 1 MiB of them.
constexpr size_t kMaxGroups = size_t(1) << 16;

// `op` is the operator `name`: compared in place, whatever GCC inlines around the comparison
// (std::string_view's operator== left out of line costs a call and a memcmp each).
template <size_t N>
__attribute__((always_inline)) inline bool Is(std::string_view op, const char (&name)[N]) {
    return op.size() == N - 1 && __builtin_memcmp(op.data(), name, N - 1) == 0;
}

// The glyphs every rendering thread has rasterized, so that a glyph is rasterized once for all.
text::GlyphStore& RenderGlyphStore() {
    static text::GlyphStore store;
    return store;
}

// What content costs to read, and an operator whose operands cost more than that.
constexpr uint64_t kUnitsAByte = 16;
constexpr size_t kLongOperator = 1024;

} // namespace

Scratch::Scratch() : glyphs(text::GlyphCache::kDefaultBudget, &RenderGlyphStore()) {}

Scratch& ThreadScratch() {
    RAYOMD_THREAD_OBJECT(Scratch, scratch);   // never a plain thread_local: MinGW (thread_object.h)
    return scratch;
}

Interpreter::Interpreter(const PdfFile& file, const RenderEnvironment& env, RenderStats& stats, Scratch& scratch,
                         PageWork& work, const Matrix& base, uint64_t maskLimit, const Band* band)
    : file_(file), env_(env), stats_(stats), s_(scratch), canvas_(scratch.canvas), work_(work), maskLimit_(maskLimit),
      band_(band), fill_(band ? band->fill : nullptr) {
    gs_.ctm = base_ = base;
    gs_.fill.space = gs_.stroke.space = ColorSpace::Device(1).get();
}

void Interpreter::Run(std::string_view content, const PdfValue& resources) {
    // What a page may run again and again is paid by the byte, as operands that no operator takes cost: they
    // are nothing to count.
    if (depth_ > 0 && !work_.Pay(kUnitsAByte * content.size())) {
        halt_ = kStopped;
        return;
    }
    halt_ = gs_.HasEffects() || uncolored_ ? kEffects : kRunning;
    resources_ = &resources;
    ContentLexer lexer(content);
    if (halt_ == kRunning) Loop<false>(lexer);
    if (halt_ == kEffects) Loop<true>(lexer);
}

// The operators from where `lexer` is, to the end or a halt: a blend mode or mask that an operator sets
// ends the plain loop, whose operators need not look for one, and starts the other, which goes to the end.
template <bool kWithEffects>
void Interpreter::Loop(ContentLexer& lexer) {
    std::string_view op;
    Operands operands;
    const bool indexed = depth_ == 0 && band_ && (band_->skip || fill_);
    size_t next = 0;   // the first of band_->skip not passed yet
    while (kWithEffects ? halt_ != kStopped : !halt_) {
        const size_t at = lexer.Offset();
        if (indexed && Pass(lexer, at, next)) continue;
        const bool more = lexer.Next(op, operands);
        // An array of a million strings takes its room at every byte or two of them.
        const size_t read = lexer.Offset() - at;
        if (read > kLongOperator) work_.Pay(kUnitsAByte * 2 * (read - lexer.InlineImageData().size()));
        if (!more) break;
        if (++stats_.operators > RenderLimits::kOperators) {
            stats_.AddUnknown("operators");
            halt_ = kStopped;
            break;
        }
        if ((stats_.operators & 63) == 0 && !work_.Poll()) {
            halt_ = kStopped;
            break;
        }
        if (indexed && fill_ && op.size() == 1 && op[0] == 'q') OpenGroup(at);
        if constexpr (kWithEffects) {
            WithEffects(op, operands, lexer);
        } else {
            Operator(op, operands, lexer);
        }
        if (indexed && fill_) CloseGroups(lexer.Offset());
        // A limit of the canvas, the rasterizer or the stroker ran out (RenderPage names it).
        if (work_.Stopped()) halt_ = kStopped;
    }
    if (kWithEffects && halt_ != kStopped) halt_ = kRunning;
}

// Content within other content runs in a state of its own that it cannot restore past.
void Interpreter::Enter(Nest& nest, const PdfValue* content) {
    stack_.push_back(gs_);
    nest.floor = std::exchange(floor_, stack_.size());
    nest.ignored = std::exchange(ignoredSaves_, 0);
    nest.tm = tm_;
    nest.tlm = tlm_;
    nest.base = base_;
    SwapPath(nest.path);
    std::swap(nest.textClip, textClip_);
    nest.resources = resources_;
    nest.content = content;
    nest.outer = std::exchange(nest_, &nest);
    depth_++;
}

// Back to the state before it: past every save it left open, then its own.
void Interpreter::Leave(Nest& nest) {
    while (stack_.size() >= floor_) {
        gs_ = stack_.back();
        stack_.pop_back();
    }
    floor_ = nest.floor;
    ignoredSaves_ = nest.ignored;
    PopClipsTo(gs_.clips);
    tm_ = nest.tm;
    tlm_ = nest.tlm;
    base_ = nest.base;
    SwapPath(nest.path);
    std::swap(nest.textClip, textClip_);
    resources_ = nest.resources;
    nest_ = nest.outer;
    depth_--;
}

// ---- the groups of a band's BandIndex -------------------------------------------------

// At `at`, between two operators: true when the group of band_->skip there lies outside the
// band, and `lexer` now continues after it. `next` follows the groups passed.
__attribute__((noinline)) bool Interpreter::Pass(ContentLexer& lexer, size_t at, size_t& next) const {
    const std::vector<BandIndex::Group>* skip = band_->skip;
    if (!skip) return false;
    while (next < skip->size() && (*skip)[next].begin < at) next++;
    if (next == skip->size() || (*skip)[next].begin != at || (*skip)[next].end <= at) return false;
    const BandIndex::Group& group = (*skip)[next];
    const double s = band_->scale;
    if (!(group.bottom * s + BandIndex::kMarginPx < band_->top || group.top * s - BandIndex::kMarginPx > band_->bottom)) {
        return false;
    }
    lexer.Seek(group.end);
    return true;
}

// A `q` at `at`: a group opens when its q saves the state and no path is being built, so that
// passing over it to its Q leaves the state as reading it does (CloseGroups checks the rest).
__attribute__((noinline)) void Interpreter::OpenGroup(size_t at) {
    if (stack_.size() >= kMaxSaves || !path_.Empty() || hasCurrent_ || pendingClip_ || at > UINT32_MAX ||
        fill_->size() >= kMaxGroups) {
        return;
    }
    open_.push_back({fill_->size(), stack_.size(), tm_, tlm_, kInfinity, -kInfinity});
    fill_->push_back({static_cast<uint32_t>(at), 0, 0, 0});
}

// After an operator that ends at `end`: the groups its Q closed get their end and rows, those
// that leave a path, a clip or text matrices behind none (Fill drops them); a group's rows
// count for the group around it.
__attribute__((noinline)) void Interpreter::CloseGroups(size_t end) {
    while (!open_.empty() && stack_.size() <= open_.back().depth) {
        const Open g = open_.back();
        open_.pop_back();
        BandIndex::Group& group = (*fill_)[g.group];
        if (path_.Empty() && !hasCurrent_ && !pendingClip_ && SameMatrix(tm_, g.tm) && SameMatrix(tlm_, g.tlm) &&
            end <= UINT32_MAX) {
            group.end = static_cast<uint32_t>(end);
            group.top = static_cast<float>(g.y0 / band_->scale);
            group.bottom = static_cast<float>(g.y1 / band_->scale);
        }
        NoteRows(g.y0, g.y1);
    }
}

// Drawing in device rows [y0, y1] (not finite: anywhere), for the group being read.
__attribute__((noinline)) void Interpreter::NoteRows(double y0, double y1) {
    if (open_.empty()) return;
    Open& g = open_.back();
    if (!(y0 > -kInfinity && y1 < kInfinity)) {
        y0 = -kInfinity;
        y1 = kInfinity;
    }
    g.y0 = std::min(g.y0, y0);
    g.y1 = std::max(g.y1, y1);
}

// The rows of path_'s points under the CTM, grown by the stroke's reach.
__attribute__((noinline)) void Interpreter::NotePath(bool stroke) {
    const Matrix& m = gs_.ctm;
    double y0 = kInfinity, y1 = -kInfinity;
    for (const gfx::PointF& p : path_.Points()) {
        const double y = m.b * p.x + m.d * p.y + m.f;
        if (!Finite(y)) return NoteRows(-kInfinity, kInfinity);
        y0 = std::min(y0, y);
        y1 = std::max(y1, y);
    }
    if (y0 > y1) return;  // no points
    const double reach = stroke ? Reach() : 0;
    NoteRows(y0 - reach, y1 + reach);
}

// How far from its path the current stroke may draw, in pixels.
double Interpreter::Reach() {
    const float width = std::exchange(gs_.line.width, DrawnWidth());
    const double reach = gfx::StrokeReach(gs_.ctm, gs_.line);
    gs_.line.width = width;
    return reach;
}

// The rows of the unit square under `m` (an image).
__attribute__((noinline)) void Interpreter::NoteSquare(const Matrix& m) {
    const double ys[4] = {m.f, m.b + m.f, m.d + m.f, m.b + m.d + m.f};
    for (const double y : ys) {
        if (!Finite(y)) return NoteRows(-kInfinity, kInfinity);
    }
    NoteRows(std::min({ys[0], ys[1], ys[2], ys[3]}), std::max({ys[0], ys[1], ys[2], ys[3]}));
}

// ---- operands and resources ------------------------------------------------------------------------

// Exactly `n` finite numbers.
bool Interpreter::Numbers(const Operands& ops, size_t n, double* out) {
    if (ops.size() != n) return false;
    for (size_t i = 0; i < n; i++) {
        if (!ops[i].IsNumber()) return false;
        out[i] = ops[i].Number();
        if (!Finite(out[i])) return false;
    }
    return true;
}

// The entry `name` of the resource category `category`, resolved, and its entry as written
// (a reference: what caches hash); null when absent. Dictionaries are searched from their start, that of
// the resource by whoever reads it: large ones are paid for.
const PdfValue& Interpreter::Resource(std::string_view category, std::string_view name, const PdfValue** entry) {
    constexpr size_t kSearches = 12, kUnitsAnEntry = 5;  // a cache miss now and then
    constexpr size_t kFew = 200;                         // entries, in the cache: about half a microsecond
    static const PdfValue kNone{};
    if (resources_ == borrowed_) same_ = false;
    const PdfValue& dict = file_.Get(*resources_, category);
    const PdfValue* const found = dict.Find(name);
    const PdfValue& value = found ? file_.Resolve(*found) : kNone;
    if (entry) *entry = found;
    const size_t entries = resources_->Entries().size() + dict.Entries().size() + kSearches * value.Entries().size();
    if (entries > kFew) work_.Pay(kUnitsAnEntry * entries);
    return value;
}

// The colour space `value` names or is; nullptr, and noted, for one that cannot be read.
const ColorSpace* Interpreter::SpaceOf(const PdfValue& value) {
    const PdfValue& known = value.IsName() ? Resource("ColorSpace", value.Name()) : value;
    const auto found = spaces_.find(&known);
    if (!known.IsNull() && found != spaces_.end()) return found->second.get();
    std::string reason;
    std::shared_ptr<const ColorSpace> space = ColorSpace::Read(file_, value, *resources_, work_, &reason);
    if (!space) stats_.AddUnknown(reason);
    const ColorSpace* const read = space.get();
    // What is no resource is a device space, which nobody frees.
    if (!known.IsNull()) spaces_.emplace(&known, std::move(space));
    return read;
}

const PdfFont* Interpreter::FontOf(std::string_view name) {
    const PdfValue* entry = nullptr;
    const PdfValue& dict = Resource("Font", name, &entry);
    if (!entry || !dict.IsDict()) {
        stats_.AddUnknown("font:missing");
        return nullptr;
    }
    auto found = fonts_.find(&dict);
    if (found == fonts_.end()) {
        std::shared_ptr<const PdfFont> font = env_.fonts ? env_.fonts->Load(file_, *entry, env_.fontIndex, work_)
                                                         : LoadFont(file_, dict, env_.fontIndex, work_);
        found = fonts_.emplace(&dict, std::move(font)).first;
    }
    return found->second.get();
}

// The operators of the stream `entry` (or that it refers to); false, and noted, without them.
bool Interpreter::Content(const PdfValue& entry, PdfData& out) {
    std::string reason;
    const bool read = env_.streams ? env_.streams->Load(file_, entry, work_, out, &reason)
                                   : DecodeContent(file_, entry, work_, out, &reason);
    if (!read) stats_.AddUnknown(reason);
    return read;
}

// ---- graphics state ------------------------------------------------------------------

void Interpreter::Save() {
    if (stack_.size() >= kMaxSaves) {
        ignoredSaves_++;
        return;
    }
    stack_.push_back(gs_);
}

void Interpreter::Restore() {
    if (ignoredSaves_ > 0) {
        ignoredSaves_--;
        return;
    }
    if (stack_.size() <= floor_) return;  // unbalanced, or below the form being run
    gs_ = stack_.back();
    stack_.pop_back();
    PopClipsTo(gs_.clips);
}

void Interpreter::PopClipsTo(uint32_t clips) {
    while (clipDepth_ > clips) {
        canvas_.PopClip();
        clipDepth_--;
    }
}

// Intersects the clip with `path` (user space) under the CTM. A clip set again at the same
// save level (no q since the last one) is intersected into the top clip in place: Q drops
// both at once anyway. Past kClipDepth clips or the page's mask bytes, every clip is.
void Interpreter::Clip(const gfx::Path& path, gfx::FillRule rule) {
    const uint32_t levelClips = stack_.empty() ? 0 : stack_.back().clips;
    bool inPlace = clipDepth_ > levelClips;
    if (!inPlace && clipDepth_ > 0 &&
        (clipDepth_ >= RenderLimits::kClipDepth || canvas_.MaskBytes() > maskLimit_)) {
        Refuse("clip-depth");
        inPlace = true;
    }
    if (inPlace) {
        canvas_.IntersectClipPath(path, gs_.ctm, rule);
    } else {
        canvas_.PushClipPath(path, gs_.ctm, rule);
        clipDepth_++;
    }
    gs_.clips = clipDepth_;
    stats_.maskBytes = std::max<uint64_t>(stats_.maskBytes, canvas_.MaskBytes());
}

// The outlines of a text object's glyphs as the clip, in device space, where they were taken together.
void Interpreter::ClipText() {
    const Matrix ctm = std::exchange(gs_.ctm, Matrix());
    Clip(textClip_, gfx::FillRule::NonZero);
    gs_.ctm = ctm;
    textClip_.Clear();
}

void Interpreter::SetDash(const PdfValue& array, double phase) {
    gs_.line.dash.clear();
    const auto& items = file_.Resolve(array).Array();
    if (items.size() > 64) return;  // solid
    for (const PdfValue& item : items) {
        double v = 0;
        if (!file_.Number(item, v) || !Finite(v)) {
            gs_.line.dash.clear();
            return;
        }
        gs_.line.dash.push_back(ToFloat(v));
    }
    gs_.line.dashPhase = Finite(phase) ? ToFloat(phase) : 0;
}

void Interpreter::SetLineWidth(double w) { gs_.line.width = ToFloat(w < 0 ? -w : w); }

void Interpreter::SetCap(int64_t v) {
    gs_.line.cap = v == 1 ? gfx::LineCap::Round : v == 2 ? gfx::LineCap::Square : gfx::LineCap::Butt;
}

void Interpreter::SetJoin(int64_t v) {
    gs_.line.join = v == 1 ? gfx::LineJoin::Round : v == 2 ? gfx::LineJoin::Bevel : gfx::LineJoin::Miter;
}

void Interpreter::SetMiter(double v) { gs_.line.miterLimit = ToFloat(v < 1 ? 1 : v); }

void Interpreter::ExtGState(const PdfValue& dict) {
    if (!dict.IsDict()) {
        stats_.AddUnknown("gs:missing");
        return;
    }
    double v = 0;
    if (file_.Number(file_.Get(dict, "ca"), v) && Finite(v)) gs_.fill.alpha = ToByte(v);
    if (file_.Number(file_.Get(dict, "CA"), v) && Finite(v)) gs_.stroke.alpha = ToByte(v);
    if (file_.Number(file_.Get(dict, "LW"), v) && Finite(v)) SetLineWidth(v);
    if (file_.Number(file_.Get(dict, "ML"), v) && Finite(v)) SetMiter(v);
    const PdfValue& cap = file_.Get(dict, "LC");
    if (cap.IsNumber()) SetCap(cap.Int());
    const PdfValue& join = file_.Get(dict, "LJ");
    if (join.IsNumber()) SetJoin(join.Int());
    const PdfValue& dash = file_.Get(dict, "D");
    if (dash.IsArray() && dash.Array().size() == 2) {
        double phase = 0;
        file_.Number(dash.Array()[1], phase);
        SetDash(dash.Array()[0], phase);
    }
    const PdfValue& mask = file_.Get(dict, "SMask");
    if (!mask.IsNull()) SetMask(mask);
    const PdfValue& bm = file_.Get(dict, "BM");
    if (!bm.IsNull()) SetBlend(bm);
}

// ---- colour --------------------------------------------------------------------------

void Interpreter::SetColorSpace(Ink& ink, const PdfValue& name) {
    ink.space = SpaceOf(name);
    ink.pattern = nullptr;
    ink.paintable = ink.space && ink.space->Kind() != ColorSpace::Family::Pattern;
    if (!ink.paintable) return;
    double initial[ColorSpace::kMaxComponents];
    ink.space->Initial(initial);
    Mix(ink, initial);
}

// The colour of components in the ink's space. A function may take long, and a page may ask it at
// every operator.
void Interpreter::Mix(Ink& ink, const double* c) {
    if (ink.space->Kind() > ColorSpace::Family::Cmyk && !work_.Pay(ink.space->Cost())) return;
    ink.color = ink.space->Rgb(c);
    ink.paintable = ink.space->Marks();
    ink.pattern = nullptr;
}

// g, rg and k, and their like: a colour in the device space of so many components.
void Interpreter::SetColor(Ink& ink, int components, const Operands& ops) {
    double c[4];
    if (!Numbers(ops, static_cast<size_t>(components), c)) return;
    ink.space = ColorSpace::Device(components).get();
    Mix(ink, c);
}

// sc, scn, SC, SCN: components of the current space, or a pattern's name.
void Interpreter::SetColorComponents(Ink& ink, const Operands& ops) {
    if (!ops.empty() && ops.back().IsName()) return SetPattern(ink, ops);
    double c[ColorSpace::kMaxComponents];
    if (!ink.space || ink.space->Kind() == ColorSpace::Family::Pattern ||
        !Numbers(ops, static_cast<size_t>(ink.space->Components()), c)) {
        return;
    }
    Mix(ink, c);
}

// ---- paths ---------------------------------------------------------------------------

// The current line's width, or 0, which is drawn a pixel wide, for one thinner than that: it would only
// fade, and other viewers draw it so too.
float Interpreter::DrawnWidth() const {
    const Matrix& m = gs_.ctm;
    const double area = m.a * m.d - m.b * m.c, width = gs_.line.width;
    return width * width * (area < 0 ? -area : area) < 1 ? 0 : gs_.line.width;
}

// Strokes `path` (user space) with the current line.
void Interpreter::Stroke(const gfx::Path& path) {
    const float width = std::exchange(gs_.line.width, DrawnWidth());
    canvas_.StrokePath(path, gs_.ctm, gs_.line, PaintOf(gs_.stroke));
    gs_.line.width = width;
}

void Interpreter::Paint(bool close, bool fill, gfx::FillRule rule, bool stroke) {
    if (close) path_.Close();
    if (fill_ && (fill || stroke) && !open_.empty()) NotePath(stroke);
    if (fill && gs_.fill.Paints()) canvas_.FillPath(path_, gs_.ctm, rule, PaintOf(gs_.fill));
    if (stroke && gs_.stroke.Paints()) Stroke(path_);
    if (pendingClip_) Clip(path_, clipRule_);
    pendingClip_ = false;
    path_.Clear();
    hasCurrent_ = false;
}

void Interpreter::SwapPath(PathState& other) {
    std::swap(other.path, path_);
    std::swap(other.hasCurrent, hasCurrent_);
    std::swap(other.curX, curX_);
    std::swap(other.curY, curY_);
    std::swap(other.startX, startX_);
    std::swap(other.startY, startY_);
    std::swap(other.pendingClip, pendingClip_);
    std::swap(other.clipRule, clipRule_);
}

void Interpreter::PathOperator(char op, const Operands& ops) {
    double v[6];
    switch (op) {
        case 'm':
            if (!Numbers(ops, 2, v)) return;
            path_.MoveTo(ToFloat(v[0]), ToFloat(v[1]));
            SetCurrent(v[0], v[1], true);
            return;
        case 'l':
            if (!Numbers(ops, 2, v) || !hasCurrent_) return;
            path_.LineTo(ToFloat(v[0]), ToFloat(v[1]));
            SetCurrent(v[0], v[1], false);
            return;
        case 'c':
            if (!Numbers(ops, 6, v) || !hasCurrent_) return;
            path_.CubicTo(ToFloat(v[0]), ToFloat(v[1]), ToFloat(v[2]), ToFloat(v[3]), ToFloat(v[4]), ToFloat(v[5]));
            SetCurrent(v[4], v[5], false);
            return;
        case 'v':
            if (!Numbers(ops, 4, v) || !hasCurrent_) return;
            path_.CubicTo(ToFloat(curX_), ToFloat(curY_), ToFloat(v[0]), ToFloat(v[1]), ToFloat(v[2]), ToFloat(v[3]));
            SetCurrent(v[2], v[3], false);
            return;
        case 'y':
            if (!Numbers(ops, 4, v) || !hasCurrent_) return;
            path_.CubicTo(ToFloat(v[0]), ToFloat(v[1]), ToFloat(v[2]), ToFloat(v[3]), ToFloat(v[2]), ToFloat(v[3]));
            SetCurrent(v[2], v[3], false);
            return;
        case 'h':
            if (!ops.empty() || !hasCurrent_) return;
            path_.Close();
            curX_ = startX_;
            curY_ = startY_;
            return;
        case 'r':  // re
            if (!Numbers(ops, 4, v)) return;
            path_.AddRect(ToFloat(v[0]), ToFloat(v[1]), ToFloat(v[2]), ToFloat(v[3]));
            SetCurrent(v[0], v[1], true);
            return;
        default: return;
    }
}

void Interpreter::SetCurrent(double x, double y, bool start) {
    curX_ = x;
    curY_ = y;
    if (start) {
        startX_ = x;
        startY_ = y;
    }
    hasCurrent_ = true;
}

// ---- text ----------------------------------------------------------------------------

// Whether glyphs under `m` can come from the glyph cache, upright and as wide as they are high: an em
// that is off by less than a step of the cache's sizes, a 64th of a pixel, does not show. (The page of
// another PDF file is placed by rounded numbers, so its scales differ a little.)
bool Interpreter::Upright(const Matrix& m) {
    if (!(m.a > 0 && m.d < 0 && Finite(m.a) && Finite(m.d) && Finite(m.e) && Finite(m.f))) return false;
    constexpr double kStep = 1.0 / 64;
    const auto small = [](double v) { return v <= kStep && v >= -kStep; };
    return small(m.b) && small(m.c) && small(m.a + m.d);
}

// A glyph's em box grown to [-2, 3] em, mapped, grown by 32 px, is what it may touch (what
// RasterizeGlyph keeps of a glyph lies within 1.5 em + 32 px of its origin). Along a string only the
// origin moves. Where the box is not finite no glyph is seen.
Interpreter::GlyphRun Interpreter::RunOf(const Matrix& fontToText, bool fill, bool stroke) {
    // The cells of a pattern may hold text themselves: they are drawn before a glyph of this lies in s_.
    if (fill && gs_.fill.pattern) PaintOf(gs_.fill);
    if (stroke && gs_.stroke.pattern) PaintOf(gs_.stroke);
    GlyphRun run{fontToText.Multiply(tm_).Multiply(gs_.ctm), Kept::No, kInfinity, kInfinity, -kInfinity, -kInfinity};
    const Matrix& m = run.trm;
    if (!Finite(m.a + m.b + m.c + m.d)) return run;
    if (fill && !stroke && Upright(m) && m.a <= RenderLimits::kMaxCachedGlyphSize) {
        run.kept = floor_ > 0 ? Kept::Between : Kept::OnRows;
    }
    for (int i = 0; i < 4; i++) {
        const double x = i & 1 ? 3.0 : -2.0, y = i & 2 ? 3.0 : -2.0;
        const double dx = m.a * x + m.c * y, dy = m.b * x + m.d * y;
        run.x0 = std::min(run.x0, dx);
        run.x1 = std::max(run.x1, dx);
        run.y0 = std::min(run.y0, dy);
        run.y1 = std::max(run.y1, dy);
    }
    return run;
}

// A string shown in a band. Text whose matrices do not tilt it (tm_.b and the CTM's b are 0)
// keeps the device y of each corner of its em box, to the bit, as it advances: those rows are
// noted for the BandIndex being filled (a stroke or a tilt counts as anywhere), and true when
// GlyphVisible culls every glyph a filled string shows from here, its box wholly above or
// below the clip. Another band of a tall page then costs the string no glyph matrices.
__attribute__((noinline)) bool Interpreter::BandText(const Matrix& fontToText, bool fill, bool stroke, bool source) {
    double y0 = -kInfinity, y1 = kInfinity;
    bool rows = tm_.b == 0 && gs_.ctm.b == 0;
    if (rows) {
        const Matrix trm = fontToText.Multiply(tm_).Multiply(gs_.ctm);
        for (int i = 0; i < 4 && rows; i++) {
            double x = 0, y = 0;
            trm.Apply(i & 1 ? 3.0 : -2.0, i & 2 ? 3.0 : -2.0, x, y);
            rows = Finite(x) && Finite(y);
            if (i == 0 || y < y0) y0 = y;
            if (i == 0 || y > y1) y1 = y;
        }
    }
    if (fill_ && (fill || stroke)) {
        if (rows && !stroke) {
            NoteRows(y0, y1);
        } else {
            NoteRows(-kInfinity, kInfinity);
        }
    }
    if (!rows || !fill || stroke || !source) return false;
    const RectI clip = canvas_.ClipBounds();
    return !(y1 + 32 >= clip.y0 && y0 - 32 <= clip.y1);
}

// A glyph's bitmap with its pen in the pixel of `column` and `row`.
__attribute__((always_inline)) inline void Interpreter::SetDown(const text::GlyphBitmap* bitmap, int column, int row) {
    if (!bitmap || bitmap->width <= 0 || bitmap->height <= 0) return;
    const int x0 = column + bitmap->left, y0 = row + bitmap->top;
    const RectI place{x0, y0, x0 + bitmap->width, y0 + bitmap->height};
    if (gs_.fill.pattern) {
        canvas_.DrawMask(bitmap->alpha.data(), bitmap->width, place, PaintOf(gs_.fill));
    } else {
        canvas_.DrawMask(bitmap->alpha.data(), bitmap->width, place, gs_.fill.Premultiplied());
    }
}

// Pens are placed in quarters of a pixel, from where all are above 0: Floor as an integer's shift.
constexpr int kFar = 1 << 28;

// A glyph whose pen stays where it is, to the nearest quarter of a pixel.
__attribute__((noinline)) void Interpreter::DrawBetween(const text::GlyphSource& source, uint16_t glyph, const Matrix& trm) {
    const int x = static_cast<int>(trm.e * 4 + (kFar * 4.0 + 0.5)), y = static_cast<int>(trm.f * 4 + (kFar * 4.0 + 0.5));
    text::GlyphKey key = text::GlyphCache::KeyFor(source, glyph, static_cast<float>(trm.a), 0);
    key.phase = static_cast<uint8_t>((x & 3) | (y & 3) << 2);
    SetDown(s_.glyphs.Get(source, key, &work_), (x >> 2) - kFar, (y >> 2) - kFar);
}

void Interpreter::DrawGlyph(const text::GlyphSource& source, uint16_t glyph, const Matrix& fontToText, GlyphRun& run,
                            bool fill, bool stroke) {
    if (!CountGlyph()) return;
    const double e = fontToText.e * tm_.a + fontToText.f * tm_.c + tm_.e;
    const double f = fontToText.e * tm_.b + fontToText.f * tm_.d + tm_.f;
    Matrix& trm = run.trm;
    trm.e = e * gs_.ctm.a + f * gs_.ctm.c + gs_.ctm.e;
    trm.f = e * gs_.ctm.b + f * gs_.ctm.d + gs_.ctm.f;
    // A stroke reaches past the em box by its width: the stroker leaves out what is outside.
    const RectI clip = canvas_.ClipBounds();
    const bool seen = run.x1 + trm.e + 32 >= clip.x0 && run.x0 + trm.e - 32 <= clip.x1 && run.y1 + trm.f + 32 >= clip.y0 &&
                      run.y0 + trm.f - 32 <= clip.y1;
    if (!stroke && !seen) {
        stats_.glyphsCulled++;
        return;
    }
    const auto near = [&trm] { return trm.e > -1e8 && trm.e < 1e8 && trm.f > -1e8 && trm.f < 1e8; };
    if (run.kept == Kept::OnRows && near()) {
        const int x = static_cast<int>(trm.e * 4 + kFar * 4.0);
        text::GlyphKey key = text::GlyphCache::KeyFor(source, glyph, static_cast<float>(trm.a), 0);
        key.phase = static_cast<uint8_t>(x & 3);
        const text::GlyphBitmap* const bitmap = s_.glyphs.Get(source, key, &work_);
        if (!bitmap || bitmap->width <= 0) return;  // a blank has no place to round
        return SetDown(bitmap, (x >> 2) - kFar, static_cast<int>(LRound(trm.f)));
    }
    if (run.kept == Kept::Between && near()) return DrawBetween(source, glyph, trm);
    stats_.glyphOutlines++;
    if (!source.GlyphPath(glyph, s_.glyphPath, &work_) || s_.glyphPath.Empty()) return;
    const Matrix toUser = source.UnitsToEm(glyph).Multiply(fontToText).Multiply(tm_);
    if (fill) canvas_.FillPath(s_.glyphPath, toUser.Multiply(gs_.ctm), gfx::FillRule::NonZero, PaintOf(gs_.fill));
    if (stroke) {
        s_.userPath = s_.glyphPath.Transformed(toUser);
        Stroke(s_.userPath);
    }
}

void Interpreter::ShowText(std::string_view bytes) {
    const PdfFont* font = gs_.font;
    if (!font) return;
    if (!font->Plain() || gs_.mode > 3) return ShowOther(*font, bytes);
    const text::GlyphSource* source = font->Source();
    const Matrix fontToText{gs_.fontSize * gs_.hscale, 0, 0, gs_.fontSize, 0, gs_.rise};
    const bool fill = (gs_.mode == 0 || gs_.mode == 2) && gs_.fill.Paints();
    const bool stroke = (gs_.mode == 1 || gs_.mode == 2) && gs_.stroke.Paints();
    if (band_ && BandText(fontToText, fill, stroke, source != nullptr)) return SkipText(*font, bytes);
    const bool draws = (fill || stroke) && source;
    GlyphRun run = RunOf(fontToText, fill, stroke);
    size_t at = 0;
    PdfGlyph g;
    while (!halt_ && font->Next(bytes, at, g)) {
        if (draws && g.shown) DrawGlyph(*source, g.glyph, fontToText, run, fill, stroke);
        Advance(g, false);
    }
}

// ShowText for fonts that are not plain, and for text that becomes a clip.
__attribute__((noinline)) void Interpreter::ShowOther(const PdfFont& font, std::string_view bytes) {
    if (!font.Unsupported().empty()) {
        stats_.AddUnknown(font.Unsupported());
        return SkipText(font, bytes);
    }
    if (const Type3Font* const glyphs = font.Type3()) return ShowType3(font, *glyphs, bytes);
    const text::GlyphSource* const source = font.Source();
    const Matrix fontToText{gs_.fontSize * gs_.hscale, 0, 0, gs_.fontSize, 0, gs_.rise};
    const int mode = gs_.mode & 3;
    const bool fill = (mode == 0 || mode == 2) && gs_.fill.Paints();
    const bool stroke = (mode == 1 || mode == 2) && gs_.stroke.Paints();
    const bool clips = gs_.mode > 3, down = font.Vertical();
    if (fill_ && (fill || stroke || clips)) NoteRows(-kInfinity, kInfinity);
    GlyphRun run = RunOf(fontToText, fill, stroke);
    size_t at = 0;
    PdfGlyph g;
    while (!halt_ && font.Next(bytes, at, g)) {
        if (g.shown && source) {
            Matrix place = fontToText;
            if (down) place = Matrix::Translate(-g.originX / 1000.0, -g.originY / 1000.0).Multiply(place);
            if (fill || stroke) DrawGlyph(*source, g.glyph, place, run, fill, stroke);
            if (clips) AddToClip(*source, g.glyph, place);
        }
        Advance(g, down);
    }
}

// The outline of a glyph into the clip that the text object ends with.
void Interpreter::AddToClip(const text::GlyphSource& source, uint16_t glyph, const Matrix& fontToText) {
    if (!source.GlyphPath(glyph, s_.glyphPath, &work_) || s_.glyphPath.Empty()) return;
    if (!work_.Take(work_.geometry, s_.glyphPath.Points().size(), PageWork::Stop::Geometry)) return;
    textClip_.Append(s_.glyphPath, source.UnitsToEm(glyph).Multiply(fontToText).Multiply(tm_).Multiply(gs_.ctm));
}

// ShowText's loop for text that is not seen, as BandText found or in a font that is not drawn: each
// glyph counted and advanced the same, with no glyph matrix.
__attribute__((noinline)) void Interpreter::SkipText(const PdfFont& font, std::string_view bytes) {
    size_t at = 0;
    PdfGlyph g;
    while (font.Next(bytes, at, g) && CountGlyph()) {
        stats_.glyphsCulled++;
        Advance(g, font.Vertical());
    }
}

void Interpreter::MoveLine(double tx, double ty) {
    tlm_ = Matrix::Translate(tx, ty).Multiply(tlm_);
    tm_ = tlm_;
}

// False for an operator that is none of text.
bool Interpreter::TextOperator(std::string_view op, const Operands& ops) {
    double v[6];
    if (Is(op, "Tc")) {
        if (Numbers(ops, 1, v)) gs_.charSpacing = v[0];
    } else if (Is(op, "Tw")) {
        if (Numbers(ops, 1, v)) gs_.wordSpacing = v[0];
    } else if (Is(op, "Tz")) {
        if (Numbers(ops, 1, v)) gs_.hscale = v[0] / 100.0;
    } else if (Is(op, "TL")) {
        if (Numbers(ops, 1, v)) gs_.leading = v[0];
    } else if (Is(op, "Ts")) {
        if (Numbers(ops, 1, v)) gs_.rise = v[0];
    } else if (Is(op, "Tr")) {
        if (Numbers(ops, 1, v) && v[0] >= 0 && v[0] <= 7) gs_.mode = static_cast<uint8_t>(v[0]);
    } else if (Is(op, "Tf")) {
        if (ops.size() == 2 && ops[0].IsName() && ops[1].IsNumber() && Finite(ops[1].Number())) {
            gs_.font = FontOf(ops[0].Name());
            gs_.fontSize = ops[1].Number();
        }
    } else if (Is(op, "Td")) {
        if (Numbers(ops, 2, v)) MoveLine(v[0], v[1]);
    } else if (Is(op, "TD")) {
        if (Numbers(ops, 2, v)) {
            gs_.leading = -v[1];
            MoveLine(v[0], v[1]);
        }
    } else if (Is(op, "Tm")) {
        if (Numbers(ops, 6, v)) tm_ = tlm_ = Matrix{v[0], v[1], v[2], v[3], v[4], v[5]};
    } else if (Is(op, "T*")) {
        if (ops.empty()) MoveLine(0, -gs_.leading);
    } else if (Is(op, "Tj")) {
        if (ops.size() == 1 && ops[0].IsString()) ShowText(ops[0].String());
    } else if (Is(op, "TJ")) {
        if (ops.size() != 1 || !ops[0].IsArray()) return true;
        for (const PdfValue& item : ops[0].Array()) {
            if (item.IsString()) {
                ShowText(item.String());
            } else if (item.IsNumber() && Finite(item.Number())) {
                MoveBack(item.Number(), Downwards());
            }
        }
    } else if (Is(op, "'")) {
        if (ops.size() != 1 || !ops[0].IsString()) return true;
        MoveLine(0, -gs_.leading);
        ShowText(ops[0].String());
    } else if (Is(op, "\"")) {
        if (ops.size() != 3 || !ops[0].IsNumber() || !ops[1].IsNumber() || !ops[2].IsString()) return true;
        if (!Finite(ops[0].Number()) || !Finite(ops[1].Number())) return true;
        gs_.wordSpacing = ops[0].Number();
        gs_.charSpacing = ops[1].Number();
        MoveLine(0, -gs_.leading);
        ShowText(ops[2].String());
    } else {
        return false;
    }
    return true;
}

// ---- dispatch ------------------------------------------------------------------------

void Interpreter::Operator(std::string_view op, const Operands& ops, const ContentLexer& lexer) {
    double v[6];
    if (op.empty()) return;
    switch (op[0]) {
        case 'q':
            if (Is(op, "q")) return Save();
            break;
        case 'Q':
            if (Is(op, "Q")) return Restore();
            break;
        case 'c':
            if (Is(op, "cm")) {
                if (Numbers(ops, 6, v)) gs_.ctm = Matrix{v[0], v[1], v[2], v[3], v[4], v[5]}.Multiply(gs_.ctm);
                return;
            }
            if (Is(op, "c")) return PathOperator('c', ops);
            if (Is(op, "cs")) {
                if (ops.size() == 1 && ops[0].IsName()) SetColorSpace(gs_.fill, ops[0]);
                return;
            }
            break;
        case 'w':
            if (Is(op, "w")) {
                if (Numbers(ops, 1, v)) SetLineWidth(v[0]);
                return;
            }
            break;
        case 'J':
            if (Is(op, "J")) {
                if (Numbers(ops, 1, v)) SetCap(static_cast<int64_t>(v[0]));
                return;
            }
            break;
        case 'j':
            if (Is(op, "j")) {
                if (Numbers(ops, 1, v)) SetJoin(static_cast<int64_t>(v[0]));
                return;
            }
            break;
        case 'M':
            if (Is(op, "M")) {
                if (Numbers(ops, 1, v)) SetMiter(v[0]);
                return;
            }
            if (Is(op, "MP")) return;
            break;
        case 'd':
            if (Is(op, "d")) {
                if (ops.size() == 2 && ops[0].IsArray() && ops[1].IsNumber()) SetDash(ops[0], ops[1].Number());
                return;
            }
            if (Is(op, "d0") || Is(op, "d1")) return;  // what ShowType3 has read
            break;
        case 'r':
            if (Is(op, "ri")) return;
            if (Is(op, "re")) return PathOperator('r', ops);
            if (Is(op, "rg")) return SetColor(gs_.fill, 3, ops);
            break;
        case 'R':
            if (Is(op, "RG")) return SetColor(gs_.stroke, 3, ops);
            break;
        case 'i':
            if (Is(op, "i")) return;
            break;
        case 'g':
            if (Is(op, "g")) return SetColor(gs_.fill, 1, ops);
            if (Is(op, "gs")) {
                if (ops.size() == 1 && ops[0].IsName()) ExtGState(Resource("ExtGState", ops[0].Name()));
                return;
            }
            break;
        case 'G':
            if (Is(op, "G")) return SetColor(gs_.stroke, 1, ops);
            break;
        case 'k':
            if (Is(op, "k")) return SetColor(gs_.fill, 4, ops);
            break;
        case 'K':
            if (Is(op, "K")) return SetColor(gs_.stroke, 4, ops);
            break;
        case 'C':
            if (Is(op, "CS")) {
                if (ops.size() == 1 && ops[0].IsName()) SetColorSpace(gs_.stroke, ops[0]);
                return;
            }
            break;
        case 's':
            if (Is(op, "sc") || Is(op, "scn")) return SetColorComponents(gs_.fill, ops);
            if (Is(op, "s")) return Paint(true, false, gfx::FillRule::NonZero, true);
            if (Is(op, "sh")) {
                if (ops.size() == 1 && ops[0].IsName()) Shade(ops[0].Name());
                return;
            }
            break;
        case 'S':
            if (Is(op, "SC") || Is(op, "SCN")) return SetColorComponents(gs_.stroke, ops);
            if (Is(op, "S")) return Paint(false, false, gfx::FillRule::NonZero, true);
            break;
        case 'm':
        case 'l':
        case 'v':
        case 'y':
        case 'h':
            if (op.size() == 1) return PathOperator(op[0], ops);
            break;
        case 'f':
            if (Is(op, "f")) return Paint(false, true, gfx::FillRule::NonZero, false);
            if (Is(op, "f*")) return Paint(false, true, gfx::FillRule::EvenOdd, false);
            break;
        case 'F':
            if (Is(op, "F")) return Paint(false, true, gfx::FillRule::NonZero, false);
            break;
        case 'B':
            if (Is(op, "B")) return Paint(false, true, gfx::FillRule::NonZero, true);
            if (Is(op, "B*")) return Paint(false, true, gfx::FillRule::EvenOdd, true);
            if (Is(op, "BT")) {
                tm_ = tlm_ = Matrix();
                return;
            }
            if (Is(op, "BDC") || Is(op, "BMC") || Is(op, "BX")) return;
            if (Is(op, "BI")) {
                if (ops.size() != 1) return;
                if (resources_ == borrowed_ && (ops[0].Find("CS") || ops[0].Find("ColorSpace"))) same_ = false;
                DrawImage({&ops[0], resources_, lexer.InlineImageData(), true});
                return;
            }
            break;
        case 'b':
            if (Is(op, "b")) return Paint(true, true, gfx::FillRule::NonZero, true);
            if (Is(op, "b*")) return Paint(true, true, gfx::FillRule::EvenOdd, true);
            break;
        case 'n':
            if (Is(op, "n")) return Paint(false, false, gfx::FillRule::NonZero, false);
            break;
        case 'W':
            if (Is(op, "W") || Is(op, "W*")) {
                pendingClip_ = true;
                clipRule_ = Is(op, "W") ? gfx::FillRule::NonZero : gfx::FillRule::EvenOdd;
                return;
            }
            break;
        case 'E':
            // Text space ends with the text object: a q ... Q group around one leaves the text
            // matrices as it found them (BandIndex).
            if (Is(op, "ET")) {
                tm_ = tlm_ = Matrix();
                if (!textClip_.Empty()) ClipText();
                return;
            }
            if (Is(op, "EMC") || Is(op, "EX")) return;
            break;
        case 'D':
            if (Is(op, "Do")) {
                if (ops.size() == 1 && ops[0].IsName()) Do(ops[0].Name());
                return;
            }
            if (Is(op, "DP")) return;
            break;
        case 'T':
        case '\'':
        case '"':
            if (TextOperator(op, ops)) return;
            break;
        default: break;
    }
    stats_.AddUnknown("op:" + std::string(op));
}

} // namespace rgui::pdf
