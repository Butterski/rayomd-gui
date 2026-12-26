// SPDX-License-Identifier: Apache-2.0
// The fonts of PDF files, in the objects of PdfOfObjects: object 1 is the font's dictionary. Every
// code of one and of two bytes 0 to 255 is read, and the first glyphs that show something are drawn.
#include "harness.h"

#include "gfx/path.h"
#include "pdf/fonts.h"

#include <string>

namespace rgui::fuzz {

int FuzzPdfFont(const uint8_t* data, size_t size) {
    static text::FontIndex index;
    index.Wait();
    const auto file = pdf::PdfFile::Parse(PdfOfObjects({reinterpret_cast<const char*>(data), size}), nullptr);
    if (!file) return 0;
    pdf::PageWork work;
    work.decode = uint64_t(1) << 26;
    work.geometry = uint64_t(1) << 20;
    const auto font = pdf::LoadFont(*file, file->Object(1), &index, work);
    if (!font) Fail("no font at all");
    if (font->Source() && !font->Unsupported().empty()) Fail("an unsupported font with outlines");
    std::string text;
    for (int code = 0; code < 512; code++) text += static_cast<char>(code);
    size_t at = 0;
    int drawn = 0;
    pdf::PdfGlyph glyph;
    gfx::Path path;
    for (size_t before = at; font->Next(text, at, glyph); before = at) {
        if (at <= before || at > text.size()) Fail("a code that takes no bytes");
        if (!font->Source() || !glyph.shown || drawn++ > 48) continue;
        font->Source()->GlyphPath(glyph.glyph, path, &work);
        const gfx::Matrix m = font->Source()->UnitsToEm(glyph.glyph);
        if (m.a - m.a != 0 || m.b - m.b != 0 || m.c - m.c != 0 || m.d - m.d != 0) Fail("a glyph's matrix");
    }
    return 0;
}

} // namespace rgui::fuzz
