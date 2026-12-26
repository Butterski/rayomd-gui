// SPDX-License-Identifier: Apache-2.0
// Blend modes, soft masks and transparency groups (ISO 32000-1 section 11). Whatever is drawn with one goes
// into a layer of the canvas first, as large as it can be, which then goes onto the page as a whole.
#include "gfx/kernels.h"
#include "pdf/interpreter.h"
#include "pdf/numeric.h"

#include <algorithm>
#include <utility>

namespace rgui::pdf {
namespace {

using RayoMd::ExactMath::Floor;

// How deep forms are searched for blend modes.
constexpr int kMaxSearch = 4;
// The modes as a set of bits, and one for forms that lie deeper than they are searched.
constexpr uint32_t Bit(gfx::BlendMode mode) { return uint32_t(1) << static_cast<int>(mode); }
constexpr uint32_t kDeeper = uint32_t(1) << gfx::kBlendModes;

struct ModeName {
    std::string_view name;
    gfx::BlendMode mode;
};
constexpr ModeName kModes[] = {
    {"Normal", gfx::BlendMode::Normal},
    {"Compatible", gfx::BlendMode::Normal},
    {"Multiply", gfx::BlendMode::Multiply},
    {"Screen", gfx::BlendMode::Screen},
    {"Overlay", gfx::BlendMode::Overlay},
    {"Darken", gfx::BlendMode::Darken},
    {"Lighten", gfx::BlendMode::Lighten},
    {"ColorDodge", gfx::BlendMode::ColorDodge},
    {"ColorBurn", gfx::BlendMode::ColorBurn},
    {"HardLight", gfx::BlendMode::HardLight},
    {"SoftLight", gfx::BlendMode::SoftLight},
    {"Difference", gfx::BlendMode::Difference},
    {"Exclusion", gfx::BlendMode::Exclusion},
    {"Hue", gfx::BlendMode::Hue},
    {"Saturation", gfx::BlendMode::Saturation},
    {"Color", gfx::BlendMode::Color},
    {"Luminosity", gfx::BlendMode::Luminosity},
};

// The first mode known of a /BM, a name or an array of them; Normal, and false, for none.
bool ModeOf(const PdfFile& file, const PdfValue& value, gfx::BlendMode& mode) {
    const PdfSpan<PdfValue> names = value.IsArray() ? value.Array() : PdfSpan<PdfValue>(&value, 1);
    for (const PdfValue& name : names) {
        for (const ModeName& known : kModes) {
            if (!file.Resolve(name).IsName(known.name)) continue;
            mode = known.mode;
            return true;
        }
    }
    mode = gfx::BlendMode::Normal;
    return false;
}

// What sets or paints a colour of its own, which content that has none leaves out.
bool IsColor(std::string_view op) {
    constexpr std::string_view kOps[] = {"g", "G", "rg", "RG", "k", "K", "cs", "CS", "sc", "SC", "scn", "SCN", "sh"};
    return std::find(std::begin(kOps), std::end(kOps), op) != std::end(kOps);
}

// A box in device space that grows by points.
struct Reached {
    double x0 = kInfinity, y0 = kInfinity, x1 = -kInfinity, y1 = -kInfinity;

    void Add(double x, double y) {
        x0 = std::min(x0, x);
        x1 = std::max(x1, x);
        y0 = std::min(y0, y);
        y1 = std::max(y1, y);
    }
    // The pixels within `by` of it, those of `clip` alone; empty for none, `clip` for what is not finite.
    gfx::RectI Pixels(double by, const gfx::RectI& clip) const {
        if (x0 > x1) return {};
        if (!Finite(x1 - x0 + y1 - y0 + by)) return clip;
        const auto within = [](double v, int low, int high) { return static_cast<int>(Within(Floor(v), low, high)); };
        return {within(x0 - by, clip.x0, clip.x1), within(y0 - by, clip.y0, clip.y1), within(x1 + by + 1, clip.x0, clip.x1),
                within(y1 + by + 1, clip.y0, clip.y1)};
    }
};

} // namespace

// ---- the graphics state --------------------------------------------------------------

void Interpreter::SetBlend(const PdfValue& mode) {
    if (!ModeOf(file_, mode, gs_.blend)) stats_.AddUnknown("gs:BM");
    if (blind_ && gs_.blend != gfx::BlendMode::Normal) stats_.AddUnknown("group:modes");
    if (gs_.HasEffects()) halt_ = kEffects;
    // Only Multiply gives on white paper what it gives over nothing with the paper put under it, however much
    // of what lies there shows through.
    if (gs_.blend == gfx::BlendMode::Normal || gs_.blend == gfx::BlendMode::Multiply || isolated_) return;
    needsGroup_ = true;
    halt_ = kStopped;
}

void Interpreter::SetMask(const PdfValue& mask) {
    gs_.mask = nullptr;
    if (!mask.IsDict()) return;  // /None
    const Matrix& m = gs_.ctm;
    if (!Finite(m.a + m.b + m.c + m.d + m.e + m.f) || !work_.Pay(1000)) return;
    auto& masks = TheEffects().masks;
    const PlaceKey key = KeyOf(mask, m);
    if (masks.size() >= RenderLimits::kSoftMasks && masks.count(key) == 0) return Refuse("gs:SMask");
    SoftMask& placed = masks[key];
    placed.dict = &mask;
    placed.ctm = m;
    gs_.mask = &placed;
    halt_ = kEffects;
}

// ---- what is drawn with an effect ----------------------------------------------------

// An operator in content that has set an effect: what draws draws through a layer, if one is on now.
void Interpreter::WithEffects(std::string_view op, const Operands& ops, const ContentLexer& lexer) {
    halt_ = kRunning;
    if (uncolored_ && IsColor(op)) return;
    Touched touched;
    if (gs_.HasEffects()) touched = Touches(op, ops);
    SoftMask* const through = touched.ownMask ? nullptr : gs_.mask;
    if (touched.box.Empty() || (!through && gs_.blend == gfx::BlendMode::Normal)) {
        Operator(op, ops, lexer);
        return;
    }
    const std::shared_ptr<const gfx::MaskPlane> mask = PlaneOf(through, touched.box);
    // A clip set by the same operator is not the layer's.
    gfx::Path clip;
    const bool clips = pendingClip_;
    if (clips) clip = path_;
    pendingClip_ = false;
    const bool layered = canvas_.BeginLayer(touched.box, gfx::Canvas::Layer::Isolated);
    if (!layered && !work_.Stopped()) Refuse("group-budget");
    Operator(op, ops, lexer);
    if (layered) canvas_.EndLayer(gs_.blend, 255, mask.get());
    if (clips) Clip(clip, clipRule_);
}

// The pixels `op` may draw something of its own on. A form does not: its operators do, or its group.
Interpreter::Touched Interpreter::Touches(std::string_view op, const Operands& ops) {
    Touched touched;
    const auto is = [op](std::string_view name) { return op == name; };
    if (is("f") || is("F") || is("f*")) return {PathBox(false)};
    if (is("S") || is("s") || is("B") || is("B*") || is("b") || is("b*")) return {PathBox(true)};
    if (is("Tj") || is("TJ") || is("'") || is("\"")) return {TextBox(op, ops)};
    if (is("sh")) return {canvas_.ClipBounds()};
    if (is("Do")) {
        if (ops.size() != 1 || !ops[0].IsName()) return touched;
        const PdfValue& object = Resource("XObject", ops[0].Name());
        if (!file_.Get(object, "Subtype").IsName("Image")) return touched;
        touched.ownMask = file_.Get(object, "SMask").IsStream();
    } else if (!is("BI")) {
        return touched;
    }
    Reached square;
    for (int i = 0; i < 4; i++) {
        double x = 0, y = 0;
        gs_.ctm.Apply(i & 1, i >> 1, x, y);
        square.Add(x, y);
    }
    touched.box = square.Pixels(1, canvas_.ClipBounds());
    return touched;
}

gfx::RectI Interpreter::PathBox(bool stroke) {
    Reached points;
    for (const gfx::PointF& p : path_.Points()) {
        double x = 0, y = 0;
        gs_.ctm.Apply(static_cast<double>(p.x), static_cast<double>(p.y), x, y);
        points.Add(x, y);
    }
    return points.Pixels(1 + (stroke ? Reach() : 0), canvas_.ClipBounds());
}

// The strings of a text operator, from where each starts to where its last glyph stands, and three ems
// around: tall brackets hang as far down.
gfx::RectI Interpreter::TextBox(std::string_view op, const Operands& ops) {
    const Matrix tm = tm_, tlm = tlm_;
    const double word = gs_.wordSpacing, character = gs_.charSpacing;
    if (op == "'" || op == "\"") MoveLine(0, -gs_.leading);
    if (op == "\"" && ops.size() == 3 && ops[0].IsNumber() && ops[1].IsNumber()) {
        gs_.wordSpacing = ops[0].Number();
        gs_.charSpacing = ops[1].Number();
    }
    const Matrix fontToText{gs_.fontSize * gs_.hscale, 0, 0, gs_.fontSize, 0, gs_.rise};
    const bool down = Downwards();
    // Around where a glyph stands, in ems: a Type 3 font says so itself, or its glyphs may be anywhere.
    double around[4] = {-3, -3, 3, 3};
    if (const Type3Font* const font = gs_.font ? gs_.font->Type3() : nullptr) {
        const double* const b = font->box;
        if (b[0] == b[2]) return canvas_.ClipBounds();
        for (int i = 0; i < 4; i++) {
            double x = 0, y = 0;
            font->matrix.Apply(b[i & 1 ? 2 : 0], b[i & 2 ? 3 : 1], x, y);
            around[0] = std::min(around[0], x);
            around[1] = std::min(around[1], y);
            around[2] = std::max(around[2], x);
            around[3] = std::max(around[3], y);
        }
    }
    Reached reached;
    const auto show = [&](std::string_view bytes) {
        const Matrix em = fontToText.Multiply(tm_).Multiply(gs_.ctm);
        Reached origins;
        PdfGlyph glyph;
        for (size_t at = 0; gs_.font->Next(bytes, at, glyph);) {
            Matrix place = fontToText.Multiply(tm_).Multiply(gs_.ctm);
            if (down) place = Matrix::Translate(-glyph.originX / 1000.0, -glyph.originY / 1000.0).Multiply(place);
            origins.Add(place.e, place.f);
            Advance(glyph, down);
        }
        for (int i = 0; i < 4 && origins.x0 <= origins.x1; i++) {
            const double x = around[i & 1 ? 2 : 0], y = around[i & 2 ? 3 : 1];
            const double dx = em.a * x + em.c * y, dy = em.b * x + em.d * y;
            reached.Add(origins.x0 + dx, origins.y0 + dy);
            reached.Add(origins.x1 + dx, origins.y1 + dy);
        }
    };
    for (const PdfValue& operand : ops) {
        if (!gs_.font) break;
        if (operand.IsString()) show(operand.String());
        for (const PdfValue& item : operand.Array()) {
            if (item.IsString()) {
                show(item.String());
            } else if (item.IsNumber() && Finite(item.Number())) {
                MoveBack(item.Number(), down);
            }
        }
    }
    tm_ = tm;
    tlm_ = tlm;
    gs_.wordSpacing = word;
    gs_.charSpacing = character;
    const int mode = gs_.mode & 3;
    return reached.Pixels(1 + (mode == 1 || mode == 2 ? Reach() : 0), canvas_.ClipBounds());
}

// ---- soft masks ----------------------------------------------------------------------

// What `mask` lets through in `box`; nullptr for no mask and within itself. Most masks are for one drawing:
// a mask is made for the pixels it is first asked for, and for the whole page when that is not enough.
std::shared_ptr<const gfx::MaskPlane> Interpreter::PlaneOf(SoftMask* mask, const RectI& box) {
    if (!mask || box.Empty()) return nullptr;
    if (mask->making) {
        Refuse("form-depth");
        return nullptr;
    }
    if (mask->plane && box.Intersect(mask->known) == box) return mask->plane;
    mask->known = mask->plane ? canvas_.SurfaceBounds() : box;
    auto plane = std::make_shared<gfx::MaskPlane>();
    mask->making = true;
    MakePlane(*mask, *plane, mask->known);
    mask->making = false;
    Effects& effects = TheEffects();
    if (mask->plane) effects.planeBytes -= mask->plane->alpha.size();
    if (effects.planeBytes + plane->alpha.size() > RenderLimits::kHeldMaskBytes) {
        // The others are made again, and paid again, when they are drawn through again.
        for (auto& [key, other] : effects.masks) other.plane.reset();
        effects.planeBytes = 0;
    }
    effects.planeBytes += plane->alpha.size();
    mask->plane = std::move(plane);
    return mask->plane;
}

void Interpreter::MakePlane(const SoftMask& mask, gfx::MaskPlane& plane, const RectI& within) {
    const bool luminosity = file_.Get(*mask.dict, "S").IsName("Luminosity");
    const PdfValue* const entry = mask.dict->Find("G");
    const PdfValue& form = file_.Get(*mask.dict, "G");
    const PdfValue* const resources = std::exchange(resources_, &file_.Get(form, "Resources"));
    // What the group lies on: /BC in its colour space, else black.
    uint32_t ground = 0xFF000000u;
    const PdfValue& backdrop = file_.Get(*mask.dict, "BC");
    if (luminosity && backdrop.IsArray()) {
        const PdfValue& named = file_.Get(file_.Get(form, "Group"), "CS");
        const ColorSpace* const space = named.IsNull() ? ColorSpace::Device(static_cast<int>(backdrop.Array().size())).get()
                                                       : SpaceOf(named);
        double c[ColorSpace::kMaxComponents];
        if (space && space->Components() > 0 && file_.Numbers(backdrop, c, static_cast<size_t>(space->Components()))) {
            ground = space->Rgb(c);
        }
    }
    resources_ = resources;
    // /TR, as a table of bytes.
    uint8_t transfer[256];
    const PdfValue& function = file_.Get(*mask.dict, "TR");
    std::shared_ptr<const PdfFunction> curve;
    if (function.IsDict()) curve = PdfFunction::Read(file_, function, 1, work_, nullptr);
    if (curve && (curve->Outputs() != 1 || !work_.Pay(256 * uint64_t(curve->Cost())))) curve = nullptr;
    for (int i = 0; curve && i < 256; i++) {
        const double in = i / 255.0;
        double out = 0;
        curve->Eval(&in, &out);
        transfer[i] = ToByte(out);
    }
    constexpr uint32_t kNothing = 0;
    if (luminosity) gfx::ActiveKernels().blend->luminosity(&plane.outside, &kNothing, ground, 1);
    if (curve) plane.outside = transfer[plane.outside];

    double m[6] = {1, 0, 0, 1, 0, 0};
    PdfRect box;
    file_.Numbers(file_.Get(form, "Matrix"), m, 6);
    if (!entry || !form.IsStream() || !file_.Rect(file_.Get(form, "BBox"), box)) return;
    const Matrix place = Matrix{m[0], m[1], m[2], m[3], m[4], m[5]}.Multiply(mask.ctm);
    Reached corners;
    for (int i = 0; i < 4; i++) {
        double x = 0, y = 0;
        place.Apply(i & 1 ? box.x1 : box.x0, i & 2 ? box.y1 : box.y0, x, y);
        corners.Add(x, y);
    }
    const RectI bounds = corners.Pixels(0, within);
    if (bounds.Empty()) return;
    if (!canvas_.BeginLayer(bounds, gfx::Canvas::Layer::Mask)) {
        if (!work_.Stopped()) stats_.AddUnknown("group-budget");
        plane.outside = 255;
        return;
    }
    // The group in a state of its own, as a page's.
    Aside aside;
    Enter(aside, nullptr);
    aside.mask = true;
    gs_.ctm = mask.ctm;
    DrawForm(form, *entry);
    Leave(aside);
    canvas_.EndLayerAsMask(luminosity, ground, curve ? transfer : nullptr, plane);
}

// ---- groups --------------------------------------------------------------------------

void Interpreter::RunAsGroup(std::string_view content, const PdfValue& resources) {
    isolated_ = true;
    const bool layered = canvas_.BeginLayer(canvas_.SurfaceBounds(), gfx::Canvas::Layer::Isolated);
    if (!layered && !work_.Stopped()) stats_.AddUnknown("group-budget");
    Run(content, resources);
    PopClipsTo(0);
    if (layered) canvas_.EndLayer(gfx::BlendMode::Normal, 255, nullptr);
}

// The modes other than Normal that something drawn with `resources` may set, looked up once.
uint32_t Interpreter::ModesOf(const PdfValue& resources, int depth) {
    std::unordered_map<const PdfValue*, uint32_t>& known = TheEffects().modes;
    const auto [found, isNew] = known.emplace(&resources, 0);  // what names itself adds nothing
    if (!isNew) return found->second;
    const uint32_t modes = ModesIn(resources, depth);
    return known[&resources] = modes;
}

uint32_t Interpreter::ModesIn(const PdfValue& resources, int depth) {
    const auto states = file_.Get(resources, "ExtGState").Entries();
    const auto objects = file_.Get(resources, "XObject").Entries();
    if (states.empty() && objects.empty()) return 0;
    if (depth > kMaxSearch) return kDeeper;
    constexpr size_t kFew = 200;  // entries, for nothing: each dictionary is looked at once
    const size_t entries = states.size() + objects.size();
    if (entries > kFew && !work_.Pay(50 * entries)) return 0;
    uint32_t modes = 0;
    for (const PdfDictEntry& state : states) {
        gfx::BlendMode mode = gfx::BlendMode::Normal;
        const PdfValue& named = file_.Get(file_.Resolve(state.value), "BM");
        if (!named.IsNull()) ModeOf(file_, named, mode);
        if (mode != gfx::BlendMode::Normal) modes |= Bit(mode);
    }
    for (const PdfDictEntry& object : objects) {
        const PdfValue& inner = file_.Get(file_.Resolve(object.value), "Resources");
        if (inner.IsDict()) modes |= ModesOf(inner, depth + 1);
    }
    return modes;
}

// Asked of every page, so the page's own resources are not kept in mind: most have no form.
bool Interpreter::WantsGroup(const PdfValue& resources) {
    return (ModesIn(resources, 0) & ~(Bit(gfx::BlendMode::Multiply) | kDeeper)) != 0;
}

// Starts the group `dict` of a form, whose box is the clip now: what the graphics state asks of drawing it
// asks of the group as a whole. There is a layer only where it changes something.
void Interpreter::BeginGroup(const PdfValue& dict, const PdfValue& resources, Group& group) {
    const bool isolated = file_.Get(dict, "I").Bool();
    if (file_.Get(dict, "K").Bool()) stats_.AddUnknown("group:knockout");
    group.begun = true;
    group.clips = clipDepth_;
    group.isolated = isolated_;
    group.blind = blind_;
    group.blend = gs_.blend;
    group.opacity = gs_.fill.alpha;
    group.mask = PlaneOf(gs_.mask, canvas_.ClipBounds());
    gs_.fill.alpha = gs_.stroke.alpha = 255;
    gs_.blend = gfx::BlendMode::Normal;
    gs_.mask = nullptr;
    isolated_ = isolated_ || isolated || group.blend != gfx::BlendMode::Normal;
    // One with a mode of its own is drawn as if isolated, which is right unless modes are set within (SetBlend).
    const bool own = group.blend != gfx::BlendMode::Normal;
    blind_ = !isolated && (blind_ || own);
    const bool alone = own || (isolated && ModesOf(resources, 0) != 0);
    if (!alone && group.opacity == 255 && !group.mask) return;
    const RectI box = canvas_.ClipBounds();
    if (box.Empty() || work_.Stopped()) return;  // nothing of it shows
    group.layered = canvas_.BeginLayer(box, alone || isolated ? gfx::Canvas::Layer::Isolated : gfx::Canvas::Layer::OnBackdrop);
    if (group.layered || work_.Stopped()) return;
    Refuse("group-budget");
    gs_.fill.alpha = gs_.stroke.alpha = group.opacity;
}

void Interpreter::EndGroup(const Group& group) {
    PopClipsTo(group.clips);  // those it left open are the layer's
    if (group.layered) canvas_.EndLayer(group.blend, group.opacity, group.mask.get());
    isolated_ = group.isolated;
    blind_ = group.blind;
}

} // namespace rgui::pdf
