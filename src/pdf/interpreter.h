// SPDX-License-Identifier: Apache-2.0
// Draws the operators of a page's content (ISO 32000-1 sections 8 and 9) on a canvas: the inside of
// renderer.h, which says what is drawn. interpreter.cpp has the operators, the graphics state,
// paths, clips and text, everything a page of text runs through; interpreter_xobject.cpp images,
// forms and shadings; interpreter_effects.cpp blend modes, soft masks and transparency groups.
#pragma once

#include "gfx/canvas.h"
#include "pdf/colorspace.h"
#include "pdf/content.h"
#include "pdf/pagework.h"
#include "pdf/renderer.h"
#include "pdf/shading.h"
#include "text/glyphcache.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace rgui::pdf {

// A shading pattern where the content that names it puts it.
struct PlacedPattern {
    const Shading* shading = nullptr;
    gfx::Matrix toDevice;
    std::unique_ptr<gfx::Shader> shader;  // made when it is first painted with
    bool placed = false;                  // `shader` is there, or there is nothing to paint
};

// What a path or text is filled or stroked with.
struct Ink {
    const ColorSpace* space = nullptr;  // held by the interpreter
    PlacedPattern* pattern = nullptr;   // held there too; in place of the colour
    uint32_t color = 0xFF000000u;       // 0xFFRRGGBB
    uint8_t alpha = 255;
    bool paintable = true;              // false: a colour that is not drawn

    bool Paints() const { return paintable && alpha > 0; }
    uint32_t Premultiplied() const {
        return gfx::Premultiply(static_cast<uint8_t>(color >> 16), static_cast<uint8_t>(color >> 8),
                                static_cast<uint8_t>(color), alpha);
    }
};

// A soft mask of the graphics state (ISO 32000-1 section 11.6.5.3) where it was set.
struct SoftMask {
    const PdfValue* dict = nullptr;
    gfx::Matrix ctm;
    std::shared_ptr<const gfx::MaskPlane> plane;  // made when something is first drawn through it,
    gfx::RectI known;                             // for these pixels
    bool making = false;                          // it is not drawn through itself
};

struct GState {
    gfx::Matrix ctm;
    Ink fill;
    Ink stroke;
    gfx::StrokeStyle line;
    uint32_t clips = 0;           // canvas clips in effect
    // The effects, for which what is drawn goes through a layer (Interpreter::WithEffects).
    gfx::BlendMode blend = gfx::BlendMode::Normal;
    uint8_t mode = 0;             // of text, whose state follows
    SoftMask* mask = nullptr;     // held by the interpreter
    const PdfFont* font = nullptr;
    double fontSize = 0;
    double charSpacing = 0;
    double wordSpacing = 0;
    double hscale = 1;
    double leading = 0;
    double rise = 0;

    bool HasEffects() const { return mask || blend != gfx::BlendMode::Normal; }
};

// An image resampled for its place on a page (gfx::Canvas::SampleImage).
struct SampledImage {
    std::weak_ptr<const gfx::Image> image;  // expired once the image is gone: no stale match
    gfx::Matrix m;
    int surfaceWidth = 0;
    int surfaceHeight = 0;
    int surfaceTop = 0;
    gfx::ImageSamples samples;

    size_t Bytes() const { return samples.pixels.size() * sizeof(uint32_t) + sizeof(SampledImage); }
};

// What each rendering thread keeps from page to page.
struct Scratch {
    Scratch();

    text::GlyphCache glyphs;
    gfx::Canvas canvas;
    gfx::Path glyphPath;
    gfx::Path userPath;
    std::list<SampledImage> sampled;  // most recently used first, at most kSampledBytes
    size_t sampledBytes = 0;
};

Scratch& ThreadScratch();

// A band of a tall page (RenderPageRows): its device rows, and the groups of the page's content
// it passes over or notes (BandIndex).
struct Band {
    double scale = 1;    // device pixels per point
    double top = 0;      // device rows [top, bottom)
    double bottom = 0;
    const std::vector<BandIndex::Group>* skip = nullptr;
    std::vector<BandIndex::Group>* fill = nullptr;
};

class Interpreter {
public:
    // Draws on the canvas of `scratch`, user space mapped to it by `base`. `maskLimit`: bytes of clip
    // masks past which clips are intersected in place. `band`: the surface holds only these rows of
    // the page (RenderPageRows), so whole strings of text are often wholly above or below it; nullptr
    // for a whole page.
    Interpreter(const PdfFile& file, const RenderEnvironment& env, RenderStats& stats, Scratch& scratch, PageWork& work,
                const gfx::Matrix& base, uint64_t maskLimit, const Band* band);

    bool Stopped() const { return halt_ == kStopped; }
    // Whether `resources`, the page's, name a blend mode that the paper would change: then the page is to be
    // drawn as the isolated group it is (ISO 32000-1 section 11.4.7), with RunAsGroup.
    bool WantsGroup(const PdfValue& resources);
    // Stopped at such a mode that WantsGroup did not find: the page is to be drawn again as a group.
    bool NeedsGroup() const { return needsGroup_; }
    void RunAsGroup(std::string_view content, const PdfValue& resources);

    // Content at form depth `depth`. The page's (depth 0) in a band with a BandIndex: the groups
    // the index knows to lie outside the band are passed over; or, filling it, every group is
    // noted.
    void Run(std::string_view content, const PdfValue& resources, int depth);

private:
    using Matrix = gfx::Matrix;
    using RectI = gfx::RectI;
    using Operands = std::vector<PdfValue>;

    template <bool kWithEffects>
    void Loop(ContentLexer& lexer, const PdfValue& resources, int depth);

    // ---- the groups of a band's BandIndex
    bool Pass(ContentLexer& lexer, size_t at, size_t& next) const;
    void OpenGroup(size_t at);
    void CloseGroups(size_t end);
    void NoteRows(double y0, double y1);
    void NotePath(bool stroke);
    void NoteSquare(const Matrix& m);

    // ---- operands and resources
    static bool Numbers(const Operands& ops, size_t n, double* out);
    const PdfValue& Resource(const PdfValue& resources, std::string_view category, std::string_view name,
                             const PdfValue** entry = nullptr);
    const ColorSpace* SpaceOf(const PdfValue& value, const PdfValue& resources);
    const PdfFont* FontOf(const PdfValue& resources, std::string_view name);
    bool Content(const PdfValue& entry, PdfData& out);

    // ---- graphics state
    void Save();
    void Restore();
    void PopClipsTo(uint32_t clips);
    void Clip(const gfx::Path& path, gfx::FillRule rule);
    void SetDash(const PdfValue& array, double phase);
    void SetLineWidth(double w);
    void SetCap(int64_t v);
    void SetJoin(int64_t v);
    void SetMiter(double v);
    void ExtGState(const PdfValue& dict);
    void SetColorSpace(Ink& ink, const PdfValue& name, const PdfValue& resources);
    void SetColor(Ink& ink, int components, const Operands& ops);
    void SetColorComponents(Ink& ink, const Operands& ops, const PdfValue& resources);
    void SetPattern(Ink& ink, std::string_view name, const PdfValue& resources);
    gfx::Paint PaintOf(const Ink& ink);
    void Mix(Ink& ink, const double* c);

    // ---- paths
    float DrawnWidth() const;
    double Reach();
    void Stroke(const gfx::Path& path);
    void Paint(bool close, bool fill, gfx::FillRule rule, bool stroke);
    void PathOperator(char op, const Operands& ops);
    void SetCurrent(double x, double y, bool start);
    // The path under construction with all that belongs to it.
    struct PathState {
        gfx::Path path;
        bool hasCurrent = false;
        double curX = 0, curY = 0, startX = 0, startY = 0;
        bool pendingClip = false;
        gfx::FillRule clipRule = gfx::FillRule::NonZero;
    };
    void SwapPath(PathState& other);

    // ---- text
    static bool Upright(const Matrix& m);
    bool BandText(const Matrix& fontToText, bool fill, bool stroke, bool source);
    bool CountGlyph();
    // Whether glyphs come from the glyph cache: with baselines on rows of pixels, or, in forms, which other
    // programs' pages are, where they lie.
    enum class Kept : uint8_t { No, OnRows, Between };
    // What the glyphs of a string share: their matrix (ems to device) but for where each lies, whether
    // they come from the glyph cache, and what they may touch from their origins on.
    struct GlyphRun {
        Matrix trm;
        Kept kept;
        double x0, y0, x1, y1;
    };
    GlyphRun RunOf(const Matrix& fontToText, bool fill, bool stroke) const;
    void DrawGlyph(const text::GlyphSource& source, uint16_t glyph, const Matrix& fontToText, GlyphRun& run, bool fill,
                   bool stroke);
    void SetDown(const text::GlyphBitmap* bitmap, double x, double y);
    void DrawBetween(const text::GlyphSource& source, uint16_t glyph, const Matrix& trm);
    void ShowText(std::string_view bytes);
    void SkipText(const PdfFont& font, std::string_view bytes);
    void Advance(const PdfGlyph& glyph, bool down);
    void MoveBack(double thousandths, bool down);
    void ShowDownwards(const PdfFont& font, std::string_view bytes, const Matrix& fontToText, GlyphRun& run, bool fill,
                       bool stroke);
    void MoveLine(double tx, double ty);
    bool TextOperator(std::string_view op, const Operands& ops, const PdfValue& resources);

    // ---- blend modes, masks and groups (interpreter_effects.cpp)
    void SetMask(const PdfValue& mask);
    void SetBlend(const PdfValue& mode);
    void WithEffects(std::string_view op, const Operands& ops, const ContentLexer& lexer, const PdfValue& resources,
                     int depth);
    struct Touched {
        RectI box;
        bool ownMask = false;  // an image's, which takes the place of the state's
    };
    Touched Touches(std::string_view op, const Operands& ops, const PdfValue& resources);
    RectI PathBox(bool stroke);
    RectI TextBox(std::string_view op, const Operands& ops);
    std::shared_ptr<const gfx::MaskPlane> PlaneOf(SoftMask* mask, const RectI& box, int depth);
    void MakePlane(const SoftMask& mask, gfx::MaskPlane& plane, const RectI& within, int depth);
    uint32_t ModesOf(const PdfValue& resources, int depth);
    uint32_t ModesIn(const PdfValue& resources, int depth);
    // A group while it is drawn.
    struct Group {
        bool begun = false;
        bool layered = false;
        bool isolated = false;  // isolated_ and blind_ around it
        bool blind = false;
        uint32_t clips = 0;     // clipDepth_ around it
        gfx::BlendMode blend = gfx::BlendMode::Normal;
        uint8_t opacity = 255;
        std::shared_ptr<const gfx::MaskPlane> mask;
    };
    void BeginGroup(const PdfValue& dict, const PdfValue& resources, int depth, Group& group);
    void EndGroup(const Group& group);

    // ---- XObjects and shadings (interpreter_xobject.cpp)
    void Do(std::string_view name, const PdfValue& resources, int depth);
    void DrawImage(const ImageSource& source);
    std::shared_ptr<const gfx::Image> DecodedImage(const ImageSource& source, int level);
    void DrawSampled(const std::shared_ptr<const gfx::Image>& image, const Matrix& m, uint8_t opacity);
    bool OutsideClip(const Matrix& m) const;
    void DrawForm(const PdfValue& form, const PdfValue& entry, const PdfValue& resources, int depth);
    const Shading* ShadingOf(const PdfValue* entry, const PdfValue& resources);
    void Shade(std::string_view name, const PdfValue& resources);
    const gfx::Shader* ShaderOf(PlacedPattern& pattern);

    void Operator(std::string_view op, const Operands& ops, const ContentLexer& lexer, const PdfValue& resources, int depth);

    const PdfFile& file_;
    const RenderEnvironment& env_;
    RenderStats& stats_;
    Scratch& s_;
    gfx::Canvas& canvas_;
    PageWork& work_;
    uint64_t maskLimit_;
    uint64_t heldImageBytes_ = 0;  // memoized images the image cache does not keep
    uint64_t heldShaderBytes_ = 0;  // of patterns_
    GState gs_;
    Matrix base_;               // the space patterns lie in: the page's, or that of the form being run
    std::vector<GState> stack_;
    size_t floor_ = 0;          // saves a Q may not restore past (the running form's)
    size_t ignoredSaves_ = 0;   // q beyond kMaxSaves, matched by Qs that do nothing
    uint32_t clipDepth_ = 0;
    const Band* band_;
    std::vector<BandIndex::Group>* fill_;   // the BandIndex's groups this band fills
    // The groups being read, innermost last: the stack size before their q, the text matrices
    // then, and the device rows drawn in so far.
    struct Open {
        size_t group;
        size_t depth;
        Matrix tm;
        Matrix tlm;
        double y0;
        double y1;
    };
    std::vector<Open> open_;
    // Why the loop of operators ends before its content.
    enum Halt : uint8_t { kRunning, kEffects, kStopped };
    Halt halt_ = kRunning;
    bool isolated_ = false;    // what is drawn on is a layer that began with nothing, or the page as a group
    bool blind_ = false;       // it is such a layer though its group should see what is under it
    bool needsGroup_ = false;
    gfx::Path path_;
    bool hasCurrent_ = false;
    double curX_ = 0, curY_ = 0, startX_ = 0, startY_ = 0;
    bool pendingClip_ = false;
    gfx::FillRule clipRule_ = gfx::FillRule::NonZero;
    Matrix tm_;
    Matrix tlm_;
    std::unordered_map<const PdfValue*, std::shared_ptr<const PdfFont>> fonts_;
    std::unordered_map<const PdfValue*, std::shared_ptr<const ColorSpace>> spaces_;
    std::unordered_map<const PdfValue*, std::unique_ptr<const Shading>> shadings_;
    // By their dictionaries and base_, or the CTM.
    using PlaceKey = std::tuple<const PdfValue*, double, double, double, double, double, double>;
    static PlaceKey KeyOf(const PdfValue& dict, const Matrix& m) { return {&dict, m.a, m.b, m.c, m.d, m.e, m.f}; }
    std::map<PlaceKey, PlacedPattern> patterns_;
    // Made on a page with the first effect.
    struct Effects {
        std::map<PlaceKey, SoftMask> masks;
        uint64_t planeBytes = 0;  // of `masks`
        std::unordered_map<const PdfValue*, uint32_t> modes;  // ModesOf, by resources
    };
    std::unique_ptr<Effects> effects_;
    Effects& TheEffects() {
        if (!effects_) effects_ = std::make_unique<Effects>();
        return *effects_;
    }
    // Decoded images by dictionary address with the level in its low bits (values are aligned).
    std::unordered_map<uintptr_t, std::shared_ptr<const gfx::Image>> images_;
};

inline gfx::Paint Interpreter::PaintOf(const Ink& ink) {
    if (!ink.pattern) return gfx::Paint::Solid(ink.Premultiplied());
    const gfx::Shader* const shader = ShaderOf(*ink.pattern);
    return shader ? gfx::Paint::Shaded(*shader, ink.alpha) : gfx::Paint::Solid(0);
}

// Moves the text matrix past `glyph`, along the line or down it.
inline void Interpreter::Advance(const PdfGlyph& glyph, bool down) {
    const double along = glyph.width / 1000.0 * gs_.fontSize + gs_.charSpacing + (glyph.wordSpace ? gs_.wordSpacing : 0);
    if (down) {
        tm_.e += along * tm_.c;
        tm_.f += along * tm_.d;
        return;
    }
    const double tx = along * gs_.hscale;
    tm_.e += tx * tm_.a;
    tm_.f += tx * tm_.b;
}

// A number of TJ.
inline void Interpreter::MoveBack(double thousandths, bool down) {
    const double by = -thousandths / 1000.0 * gs_.fontSize;
    tm_ = (down ? Matrix::Translate(0, by) : Matrix::Translate(by * gs_.hscale, 0)).Multiply(tm_);
}

inline bool SameMatrix(const gfx::Matrix& x, const gfx::Matrix& y) {
    return x.a == y.a && x.b == y.b && x.c == y.c && x.d == y.d && x.e == y.e && x.f == y.f;
}

inline constexpr double kInfinity = std::numeric_limits<double>::infinity();

} // namespace rgui::pdf
