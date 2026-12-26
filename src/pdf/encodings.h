// SPDX-License-Identifier: Apache-2.0
// Glyph names and what simple fonts say with them (ISO 32000-1 section 9.6.6 and annex D): the
// encodings by code, the names that font programs only number, code points and the advances of the
// standard 14 fonts. All of it is constant tables (glyph_names.inc, scripts/generate_glyph_names.py).
#pragma once

#include "pdf/pagework.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace rgui::pdf {

// A glyph's name: empty for none. `number` is its place in the tables, 0 for a name they do not have.
struct GlyphName {
    std::string_view text;
    uint16_t number = 0;
};

// The longest a PostScript name may be; what is longer names nothing.
constexpr size_t kMaxName = 127;

// The names of the 256 codes of a simple font.
using CodeNames = GlyphName[256];

enum class BaseEncoding : uint8_t { Standard, MacRoman, WinAnsi, MacExpert, Symbol, ZapfDingbats };

GlyphName NameIn(BaseEncoding encoding, uint8_t code);
// `text`, numbered when the tables have it (a binary search).
GlyphName FindName(std::string_view text);
// Name `index` of those that a TrueType 'post' table does not spell out; empty from kMacGlyphNames on.
constexpr uint16_t kMacGlyphNames = 258;
GlyphName MacGlyphName(uint16_t index);
// The standard string `sid` of CFF fonts; empty from text::kCffStandardStringCount on.
GlyphName CffStandardString(uint16_t sid);

// The code point a name stands for by the rules of the Adobe Glyph List: what comes before a period
// from the tables, as uniXXXX or as uXXXX to uXXXXXX. 0 for none, and for several.
uint32_t CodePointOf(const GlyphName& name);

// Sets codes[i] to the code of Mac OS Roman whose glyph has the name names[i], or to 0.
void MacCodesOf(const CodeNames& names, uint8_t (&codes)[256]);

// Finds the glyphs of codes by name: a font program's glyphs are offered one after the other, and
// each is looked up among the names that codes still want.
class NameMatcher {
public:
    // For the codes that have a name and no glyph yet; both stay the caller's. Names compared are paid to
    // `work`: once it is used up no code wants a glyph.
    NameMatcher(const CodeNames& names, uint16_t (&glyphs)[256], PageWork& work);

    // Whether any code still wants a glyph.
    bool Wanting() const { return left_ > 0; }
    // `glyph` is called `name`. The first of a name counts.
    void Offer(std::string_view name, uint16_t glyph);

private:
    static constexpr uint16_t kEnd = 256;

    const CodeNames& names_;
    uint16_t (&glyphs_)[256];
    PageWork& work_;
    uint16_t first_[256];  // the first code of a slot, kEnd for none
    uint16_t next_[256];   // the next one of the same slot
    size_t left_ = 0;
};

// The fonts every reader of PDF files knows the advances of. Oblique ones have the upright's.
enum class StandardFont : uint8_t {
    Helvetica, HelveticaBold, TimesRoman, TimesBold, TimesItalic, TimesBoldItalic, Symbol, ZapfDingbats, Courier,
};
// Sets the advances of `names` in thousandths of an em; those of glyphs the font does not have stay.
void StandardWidths(StandardFont font, const CodeNames& names, double (&widths)[256]);

} // namespace rgui::pdf
