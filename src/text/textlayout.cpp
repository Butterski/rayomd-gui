// SPDX-License-Identifier: Apache-2.0
#include "text/textlayout.h"

#include "common/text_utils.h"
#include "text/emoji.h"
#include "text/unicode.h"

namespace rgui::text {

float GlyphAdvance(const FontFace& face, uint16_t glyph, float sizePx) {
    if (face.UnitsPerEm() == 0) return 0;
    return static_cast<float>(face.AdvanceWidth(glyph)) * sizePx / static_cast<float>(face.UnitsPerEm());
}

void ShapeRun(std::string_view utf8, const FontSet& fonts, float sizePx, bool bold, bool emoji, GlyphRun& run) {
    run.glyphs.clear();
    run.advance = 0;
    if (!fonts.IsLoaded()) return;
    run.glyphs.reserve(utf8.size());
    float x = 0;
    for (size_t at = 0; at < utf8.size();) {
        uint32_t cp = static_cast<unsigned char>(utf8[at]);
        size_t length = 1;
        if (cp >= 0x80 && !RayoMd::Text::DecodeUtf8(utf8, at, cp, length)) {
            cp = 0xFFFD;
            length = 1;
        }
        PositionedGlyph g;
        g.x = x;
        g.byteOffset = static_cast<uint32_t>(at);
        if (const size_t whole = emoji ? EmojiLength(utf8, at) : 0) {
            const FontFace& face = fonts.Face(bold);
            g.advance = static_cast<float>(CellWidth(cp)) * GlyphAdvance(face, face.GlyphForCodePoint('M'), sizePx);
            length = whole;
        } else {
            const FontSet::Resolved resolved = fonts.Resolve(cp, bold);
            g.face = resolved.face;
            g.glyph = resolved.glyph;
            g.advance = GlyphAdvance(*resolved.face, resolved.glyph, sizePx);
        }
        run.glyphs.push_back(g);
        x += g.advance;
        at += length;
    }
    run.advance = x;
}

GlyphRun ShapeRun(std::string_view utf8, const FontSet& fonts, float sizePx, bool bold) {
    GlyphRun run;
    ShapeRun(utf8, fonts, sizePx, bold, false, run);
    return run;
}

} // namespace rgui::text
