// SPDX-License-Identifier: Apache-2.0
// The system's faces in place of fonts that a PDF names and does not embed.
#pragma once

#include "gfx/path.h"
#include "pdf/encodings.h"
#include "text/fontindex.h"
#include "text/glyphsource.h"
#include "text/sfnt.h"

#include <cstdint>
#include <memory>
#include <string_view>

namespace rgui::pdf {

// What a font's name and its descriptor's /Flags tell of its looks.
struct FontStyle {
    enum class Family : uint8_t { Sans, Serif, Mono, Symbol, Dingbats };
    Family family = Family::Sans;
    bool bold = false;
    bool italic = false;
    // One of the standard 14 fonts or of their usual other names (Arial, Times New Roman, Courier New).
    bool standard = false;
};

// `name` without a subset's tag; `flags` 0 for a font without a descriptor.
FontStyle StyleOf(std::string_view name, int64_t flags);
// The font whose advances a standard one has.
StandardFont MetricsOf(const FontStyle& style);

// The letters of a font not embedded, from the system's faces: glyph number i is code i - 1, so each letter
// can have a shape of its own in UnitsToEm, as wide as the PDF says and slanted where the system has no
// italic. Its faces stay open as long as the process.
class SubstituteOutlines final : public text::GlyphSource {
public:
    uint32_t SourceId() const override { return id_; }
    bool GlyphPath(uint16_t glyph, gfx::Path& out) const override;
    gfx::Matrix UnitsToEm(uint16_t glyph) const override;

private:
    friend struct Substitution;
    struct Letter {
        const text::FontFace* face = nullptr;
        uint16_t glyph = 0;
        float stretch = 1;
    };
    Letter letters_[257];  // by glyph number; none has number 0
    double slant_ = 0;
    uint32_t id_ = 0;
};

// How the codes of a font not embedded are drawn.
struct Substitution {
    // A face itself, `glyphs` its glyph numbers, when no letter needs another shape: fonts then share what
    // glyph caches hold of it. Else `own` and its numbers. 0 for a code that shows nothing.
    const text::GlyphSource* outlines = nullptr;
    std::shared_ptr<const SubstituteOutlines> own;
    uint16_t glyphs[256] = {};

    // Finds letters for `names`, which are to be `widths` wide in thousandths of an em; a width below 0
    // is not known, and becomes the letter's own. False when the system has no face of the style.
    bool Find(const FontStyle& style, std::string_view name, const text::FontIndex* index, const CodeNames& names,
              double (&widths)[256]);
};

} // namespace rgui::pdf
