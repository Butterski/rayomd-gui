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

// How deep forms are searched for blend modes; one that lies deeper is taken to have some.
constexpr int kMaxSearch = 4;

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
    if (gs_.HasEffects()) halt_ = kEffects;
    // Only these leave a colour on white paper as it is where nothing was drawn before.
    const bool same = gs_.blend == gfx::BlendMode::Normal || gs_.blend == gfx::BlendMode::Multiply ||
                      gs_.blend == gfx::BlendMode::Darken;
    if (same || isolated_) return;
    needsGroup_ = true;
    halt_ = kStopped;
}

void Interpreter::SetMask(const PdfValue& mask) {
    gs_.mask = nullptr;
    if (!mask.IsDict()) return;  // /None
    const Matrix& m = gs_.ctm;
    if (!Finite(m.a + m.b + m.c + m.d + m.e + m.f) || !work_.Pay(1000)) return;
    auto& masks = TheEffects().masks;
    if (masks.size() >= RenderLimits::kSoftMasks) return stats_.AddUnknown("gs:SMask");
    SoftMask& placed = masks[KeyOf(mask, m)];
    placed.dict = &mask;
    placed.ctm = m;
    gs_.mask = &placed;
    halt_ = kEffects;
}

// ---- what is drawn with an effect ----------------------------------------------------

// An operator in content that has set an effect: what draws draws through a layer, if one is on now.
void Interpreter::WithEffects(std::string_view op, const Operands& ops, const ContentLexer& lexer, const PdfValue& resources,
                              int depth) {
    halt_ = kRunning;
    Touched touched;
    if (gs_.HasEffects()) touched = Touches(op, ops, resources);
    SoftMask* const through = touched.ownMask ? nullptr : gs_.mask;
    if (touched.box.Empty() || (!through && gs_.blend == gfx::BlendMode::Normal)) {
        Operator(op, ops, lexer, resources, depth);
        return;
    }
    const std::shared_ptr<const gfx::MaskPlane> mask = PlaneOf(through, touched.box, depth);
    // A clip set by the same operator is not the layer's.
    gfx::Path clip;
    const bool clips = pendingClip_;
    if (clips) clip = path_;
    pendingClip_ = false;
    const bool layered = canvas_.BeginLayer(touched.box, gfx::Canvas::Layer::Isolated);
    if (!layered && !work_.Stopped()) stats_.AddUnknown("group-budget");
    Operator(op, ops, lexer, resources, depth);
    if (layered) canvas_.EndLayer(gs_.blend, 255, mask.get());
    if (clips) Clip(clip, clipRule_);
}

// The pixels `op` may draw something of its own on. A form does not: its operators do, or its group.
Interpreter::Touched Interpreter::Touches(std::string_view op, const Operands& ops, const PdfValue& resources) {
    Touched touched;
    const auto is = [op](std::string_view name) { return op == name; };
    if (is("f") || is("F") || is("f*")) return {PathBox(false)};
    if (is("S") || is("s") || is("B") || is("B*") || is("b") || is("b*")) return {PathBox(true)};
    if (is("Tj") || is("TJ") || is("'") || is("\"")) return {TextBox(op, ops)};
    if (is("sh")) return {canvas_.ClipBounds()};
    if (is("Do")) {
        if (ops.size() != 1 || !ops[0].IsName()) return touched;
        const PdfValue& object = Resource(resources, "XObject", ops[0].Name());
        if (!file_.Get(object, "Subtype").IsName("Image")) {
            halt_ = kEffects;  // for the loop of the form
            return touched;
        }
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

// The strings of a text operator, from where each starts to where its last glyph stands: an em around
// their em boxes.
gfx::RectI Interpreter::TextBox(std::string_view op, const Operands& ops) {
    const Matrix tm = tm_, tlm = tlm_;
    const double word = gs_.wordSpacing, character = gs_.charSpacing;
    if (op == "'" || op == "\"") MoveLine(0, -gs_.leading);
    if (op == "\"" && ops.size() == 3 && ops[0].IsNumber() && ops[1].IsNumber()) {
        gs_.wordSpacing = ops[0].Number();
        gs_.charSpacing = ops[1].Number();
    }
    const Matrix fontToText{gs_.fontSize * gs_.hscale, 0, 0, gs_.fontSize, 0, gs_.rise};
    const bool down = gs_.font && gs_.font->Vertical();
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
            const double x = i & 1 ? 2 : -1, y = i & 2 ? 2 : -1, dx = em.a * x + em.c * y, dy = em.b * x + em.d * y;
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
std::shared_ptr<const gfx::MaskPlane> Interpreter::PlaneOf(SoftMask* mask, const RectI& box, int depth) {
    if (!mask || mask->making || box.Empty()) return nullptr;
    if (mask->plane && box.Intersect(mask->known) == box) return mask->plane;
    mask->known = mask->plane ? canvas_.SurfaceBounds() : box;
    auto plane = std::make_shared<gfx::MaskPlane>();
    mask->making = true;
    MakePlane(*mask, *plane, mask->known, depth);
    mask->making = false;
    Effects& effects = TheEffects();
    if (effects.planeBytes + plane->alpha.size() > RenderLimits::kHeldMaskBytes) {
        // The others are made again, and paid again, when they are drawn through again.
        for (auto& [key, other] : effects.masks) other.plane.reset();
        effects.planeBytes = 0;
    }
    effects.planeBytes += plane->alpha.size();
    mask->plane = std::move(plane);
    return mask->plane;
}

void Interpreter::MakePlane(const SoftMask& mask, gfx::MaskPlane& plane, const RectI& within, int depth) {
    const bool luminosity = file_.Get(*mask.dict, "S").IsName("Luminosity");
    const PdfValue* const entry = mask.dict->Find("G");
    const PdfValue& form = file_.Get(*mask.dict, "G");
    // What the group lies on: /BC in its colour space, else black.
    uint32_t ground = 0xFF000000u;
    const PdfValue& backdrop = file_.Get(*mask.dict, "BC");
    if (luminosity && backdrop.IsArray()) {
        const PdfValue& named = file_.Get(file_.Get(form, "Group"), "CS");
        const ColorSpace* const space = named.IsNull() ? ColorSpace::Device(static_cast<int>(backdrop.Array().size())).get()
                                                       : SpaceOf(named, file_.Get(form, "Resources"));
        double c[ColorSpace::kMaxComponents];
        if (space && space->Components() > 0 && file_.Numbers(backdrop, c, static_cast<size_t>(space->Components()))) {
            ground = space->Rgb(c);
        }
    }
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
    const bool isolated = std::exchange(isolated_, true);
    GState state = std::move(gs_);
    gs_ = GState();
    gs_.ctm = mask.ctm;
    gs_.fill.space = gs_.stroke.space = ColorSpace::Device(1).get();
    gs_.clips = clipDepth_;
    DrawForm(form, *entry, file_.Get(form, "Resources"), depth + 1);
    gs_ = std::move(state);
    isolated_ = isolated;
    canvas_.EndLayerAsMask(luminosity, ground, curve ? transfer : nullptr, plane);
}

// ---- groups --------------------------------------------------------------------------

void Interpreter::RunAsGroup(std::string_view content, const PdfValue& resources) {
    isolated_ = true;
    const bool layered = canvas_.BeginLayer(canvas_.SurfaceBounds(), gfx::Canvas::Layer::Isolated);
    if (!layered && !work_.Stopped()) stats_.AddUnknown("group-budget");
    Run(content, resources, 0);
    PopClipsTo(0);
    if (layered) canvas_.EndLayer(gfx::BlendMode::Normal, 255, nullptr);
}

// Whether something drawn with `resources` may set a blend mode, looked up once.
bool Interpreter::NamesBlend(const PdfValue& resources, int depth) {
    if (depth > kMaxSearch) return true;
    std::unordered_map<const PdfValue*, bool>& known = TheEffects().namesBlend;
    const auto [found, isNew] = known.emplace(&resources, false);
    if (!isNew) return found->second;
    const auto states = file_.Get(resources, "ExtGState").Entries();
    const auto objects = file_.Get(resources, "XObject").Entries();
    if (!work_.Pay(50 * (states.size() + objects.size()))) return false;
    bool names = false;
    for (const PdfDictEntry& state : states) {
        gfx::BlendMode mode = gfx::BlendMode::Normal;
        ModeOf(file_, file_.Get(file_.Resolve(state.value), "BM"), mode);
        names = names || mode != gfx::BlendMode::Normal;
    }
    for (const PdfDictEntry& object : objects) {
        if (names) break;
        const PdfValue& inner = file_.Get(file_.Resolve(object.value), "Resources");
        names = inner.IsDict() && NamesBlend(inner, depth + 1);
    }
    known[&resources] = names;
    return names;
}

// Starts the group `dict` of a form, whose box is the clip now: what the graphics state asks of drawing it
// asks of the group as a whole. There is a layer only where it changes something.
void Interpreter::BeginGroup(const PdfValue& dict, const PdfValue& resources, int depth, Group& group) {
    const bool isolated = file_.Get(dict, "I").Bool();
    if (file_.Get(dict, "K").Bool()) stats_.AddUnknown("group:knockout");
    group.begun = true;
    group.isolated = isolated_;
    group.blend = gs_.blend;
    group.opacity = gs_.fill.alpha;
    group.mask = PlaneOf(gs_.mask, canvas_.ClipBounds(), depth);
    halt_ = work_.Stopped() ? kStopped : kRunning;
    gs_.fill.alpha = gs_.stroke.alpha = 255;
    gs_.blend = gfx::BlendMode::Normal;
    gs_.mask = nullptr;
    isolated_ = isolated_ || isolated || group.blend != gfx::BlendMode::Normal;
    const bool alone = group.blend != gfx::BlendMode::Normal || (isolated && NamesBlend(resources, 0));
    if (!alone && group.opacity == 255 && !group.mask) return;
    const RectI box = canvas_.ClipBounds();
    if (box.Empty() || work_.Stopped()) return;  // nothing of it shows
    group.layered = canvas_.BeginLayer(box, alone || isolated ? gfx::Canvas::Layer::Isolated : gfx::Canvas::Layer::OnBackdrop);
    if (group.layered || work_.Stopped()) return;
    stats_.AddUnknown("group-budget");
    gs_.fill.alpha = gs_.stroke.alpha = group.opacity;
}

void Interpreter::EndGroup(const Group& group) {
    if (group.layered) canvas_.EndLayer(group.blend, group.opacity, group.mask.get());
    isolated_ = group.isolated;
}

} // namespace rgui::pdf
