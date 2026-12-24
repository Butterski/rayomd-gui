// SPDX-License-Identifier: Apache-2.0
#include "doc/math.h"

#include "common/text_utils.h"
#include "core/cff.h"
#include "core/math_layout.h"
#include "gfx/path.h"
#include "gfx/stroke.h"
#include "gfx/svgpath.h"

#include <algorithm>
#include <atomic>
#include <deque>

namespace rgui::doc {
namespace {

using namespace TinyPdf::Internal;

// The outline of `path` filled, or stroked `stroke` wide, or both, as one path to fill.
gfx::Path Inked(const gfx::Path& path, bool filled, float stroke, bool round) {
    if (stroke <= 0) return path;
    gfx::Path out;
    if (filled) out = path;
    gfx::StrokeStyle style;
    style.width = stroke;
    if (round) style.cap = gfx::LineCap::Round;
    gfx::Path outline;
    gfx::StrokeOutline(path, gfx::Matrix(), style, outline);
    size_t p = 0;
    for (const gfx::Verb verb : outline.Verbs()) {
        const gfx::PointF* const at = outline.Points().data() + p;
        switch (verb) {
        case gfx::Verb::MoveTo: out.MoveTo(at[0].x, at[0].y); p += 1; break;
        case gfx::Verb::LineTo: out.LineTo(at[0].x, at[0].y); p += 1; break;
        case gfx::Verb::QuadTo: out.QuadTo(at[0].x, at[0].y, at[1].x, at[1].y); p += 2; break;
        case gfx::Verb::CubicTo: out.CubicTo(at[0].x, at[0].y, at[1].x, at[1].y, at[2].x, at[2].y); p += 3; break;
        case gfx::Verb::Close: out.Close(); break;
        }
    }
    return out;
}

// The engine's outlines into a Path.
class PathSink final : public Cff::OutlineSink {
public:
    explicit PathSink(gfx::Path& path) : path_(path) {}
    void Move(double x, double y) override { path_.MoveTo(static_cast<float>(x), static_cast<float>(y)); }
    void Line(double x, double y) override { path_.LineTo(static_cast<float>(x), static_cast<float>(y)); }
    void Curve(double x1, double y1, double x2, double y2, double x3, double y3) override {
        path_.CubicTo(static_cast<float>(x1), static_cast<float>(y1), static_cast<float>(x2), static_cast<float>(y2),
                      static_cast<float>(x3), static_cast<float>(y3));
    }
    void Close() override { path_.Close(); }

private:
    gfx::Path& path_;
};

// A formula font's glyphs in one look, by their codes.
class MathFace final : public text::GlyphSource {
public:
    MathFace(int face, const MathGlyphLook& look) : face_(face), look_(look), id_(text::NewGlyphSourceId()) {}
    uint32_t SourceId() const override { return id_; }
    bool GlyphPath(uint16_t glyph, gfx::Path& out) const override {
        out.Clear();
        gfx::Path path;
        PathSink sink(path);
        if (glyph > 255 || !MathGlyphOutline(face_, glyph, sink)) return false;
        out = Inked(path, look_.filled, static_cast<float>(look_.stroke), false);
        return true;
    }
    gfx::Matrix UnitsToEm(uint16_t) const override {
        return {look_.a / 1000.0, look_.b / 1000.0, look_.c / 1000.0, look_.d / 1000.0, 0, 0};
    }

private:
    const int face_;
    const MathGlyphLook look_;
    const uint32_t id_;
};

// The shapes formulas are made of (large delimiters, radicals, braces, arrows) as the glyphs of a font of
// their own: each shape once, its em its larger extent, so that a glyph's size is the shape's.
class ShapeFace final : public text::GlyphSource {
public:
    ShapeFace() : id_(text::NewGlyphSourceId()) {}
    uint32_t SourceId() const override { return id_; }
    bool GlyphPath(uint16_t glyph, gfx::Path& out) const override {
        std::lock_guard<std::mutex> lock(mutex_);
        out.Clear();
        if (glyph >= shapes_.size()) return false;
        out = shapes_[glyph].path;
        return true;
    }
    gfx::Matrix UnitsToEm(uint16_t glyph) const override {
        std::lock_guard<std::mutex> lock(mutex_);
        const double em = glyph < shapes_.size() ? 1.0 / shapes_[glyph].em : 0.0;
        return {em, 0, 0, em, 0, 0};
    }
    // The glyph of a shape and its size; false when there is no room or `d` is no path.
    bool Add(std::string_view d, double stroke, bool round, uint16_t& glyph, float& size) {
        std::string key(d);
        key.append(reinterpret_cast<const char*>(&stroke), sizeof(stroke));
        key += round ? 'r' : 'b';
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = index_.find(key);
        if (found != index_.end()) {
            glyph = found->second;
            size = shapes_[glyph].em;
            return true;
        }
        gfx::Path path;
        if (shapes_.size() >= 0xFFFF || !gfx::ParseSvgPath(d, path)) return false;
        Shape shape;
        shape.path = Inked(path, stroke <= 0, static_cast<float>(stroke), round);
        const gfx::RectF bounds = shape.path.Bounds();
        shape.em = std::max({bounds.w, bounds.h, 0.01f});
        glyph = static_cast<uint16_t>(shapes_.size());
        size = shape.em;
        shapes_.push_back(std::move(shape));
        index_.emplace(std::move(key), glyph);
        return true;
    }

private:
    struct Shape {
        gfx::Path path;
        float em = 1;
    };
    const uint32_t id_;
    mutable std::mutex mutex_;
    std::deque<Shape> shapes_;
    std::unordered_map<std::string, uint16_t> index_;
};

ShapeFace& Shapes() {
    static ShapeFace shapes;
    return shapes;
}

const MathFace& FaceOf(int face, const MathGlyphLook& look) {
    static std::atomic<const MathFace*> faces[kMathFontCount][kMathGlyphLooks];
    std::atomic<const MathFace*>& slot = faces[face][look.id];
    if (const MathFace* const made = slot.load(std::memory_order_acquire)) return *made;
    const MathFace* const made = new MathFace(face, look);
    const MathFace* expected = nullptr;
    if (slot.compare_exchange_strong(expected, made, std::memory_order_acq_rel)) return *made;
    delete made;
    return *expected;
}

template <class Each>
void EachGlyph(const Typeface& face, std::string_view text, Each&& each) {
    for (size_t i = 0; i < text.size();) {
        uint32_t cp = static_cast<unsigned char>(text[i]);
        size_t length = 1;
        if (cp >= 0x80 && !RayoMd::Text::DecodeUtf8(text, i, cp, length)) cp = 0xFFFD;
        each(face.Find(cp));
        i += length;
    }
}

class Collector final : public MathPainter {
public:
    Collector(Formula& formula, const Typeface& fallback) : formula_(formula), fallback_(fallback) {}
    void Glyph(int face, unsigned code, const MathGlyphLook& look, double x, double y, double size) override {
        formula_.glyphs.push_back({&FaceOf(face, look), static_cast<uint16_t>(code), static_cast<float>(x), static_cast<float>(-y), static_cast<float>(size)});
    }
    void Rule(double x, double y, double width, double height) override {
        formula_.rules.push_back({static_cast<float>(x), static_cast<float>(-y - height), static_cast<float>(width), static_cast<float>(height)});
    }
    void Shape(std::string_view path, double x, double y, double stroke, bool round) override {
        FormulaGlyph glyph;
        glyph.source = &Shapes();
        if (!Shapes().Add(path, stroke, round, glyph.glyph, glyph.size)) return;
        glyph.x = static_cast<float>(x);
        glyph.y = static_cast<float>(-y);
        formula_.glyphs.push_back(glyph);
    }
    void Text(std::string_view utf8, double x, double y, double size) override {
        float at = static_cast<float>(x);
        EachGlyph(fallback_, utf8, [&](const doc::Glyph& glyph) {
            formula_.glyphs.push_back({&fallback_.FaceAt(glyph.face), glyph.id, at, static_cast<float>(-y), static_cast<float>(size)});
            at += glyph.advance * static_cast<float>(size);
        });
    }

private:
    Formula& formula_;
    const Typeface& fallback_;
};

} // namespace

std::shared_ptr<const Formula> FormulaCache::Get(std::string_view tex, float size, bool display, bool bold) {
    std::string key(tex);
    key.append(reinterpret_cast<const char*>(&size), sizeof(size));
    key += static_cast<char>((display ? 1 : 0) | (bold ? 2 : 0));
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = formulas_.find(key);
        if (found != formulas_.end()) return found->second;
    }
    std::shared_ptr<Formula> formula;
    const Typeface& fallback = fonts_.Get("Times New Roman", bold, false);
    MathFallbackFont font;
    font.context = const_cast<Typeface*>(&fallback);
    font.measure = [](void* context, std::string_view text, double em) {
        double width = 0;
        EachGlyph(*static_cast<const Typeface*>(context), text, [&](const doc::Glyph& glyph) { width += glyph.advance; });
        return width * em;
    };
    font.emit = nullptr;
    font.ascent = 0.75;
    font.descent = 0.22;
    const MathFormula laid = MathFormula::Layout(tex, size, display, &font, 0.0, bold, 0.0);
    if (!laid.Empty() && !laid.SourceFallback()) {
        formula = std::make_shared<Formula>();
        formula->width = static_cast<float>(laid.Width());
        formula->ascent = static_cast<float>(laid.Ascent());
        formula->descent = static_cast<float>(laid.Descent());
        Collector collector(*formula, fallback);
        if (!laid.Paint(collector)) formula.reset();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (formulas_.size() >= 2 * kKept) {
        for (auto it = formulas_.begin(); it != formulas_.end() && formulas_.size() > kKept;) {
            it = !it->second || it->second.use_count() == 1 ? formulas_.erase(it) : std::next(it);
        }
    }
    return formulas_.emplace(std::move(key), std::move(formula)).first->second;
}

} // namespace rgui::doc
