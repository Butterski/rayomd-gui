// SPDX-License-Identifier: Apache-2.0
// What the readers of PDF fonts share: embedded font programs, the font that is not drawn, and the
// reader of each kind (LoadFont picks one).
#pragma once

#include "pdf/fonts.h"
#include "text/cff_outlines.h"
#include "text/sfnt.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace rgui::pdf {

// A font without glyphs or advances that says `what` it is.
std::shared_ptr<const PdfFont> UnsupportedFont(std::string what);

// Simple fonts (Type1, MMType1, TrueType) and composite ones (Type0): `dict` is the font's dictionary.
std::shared_ptr<const PdfFont> LoadSimpleFont(const PdfFile& file, const PdfValue& dict, const text::FontIndex* index,
                                              PageWork& work);
std::shared_ptr<const PdfFont> LoadCompositeFont(const PdfFile& file, const PdfValue& dict, PageWork& work);

// The decoded bytes of a font program or a map, held apart from the file; copying them is paid to
// `work` too, so it bounds what a page's fonts hold together. nullptr, with `what` set, when the
// stream is missing or cannot be decoded.
std::shared_ptr<const std::string> ReadFontStream(const PdfFile& file, const PdfValue& stream, PageWork& work,
                                                  std::string& what);

// An embedded font program and the bytes it reads.
struct FontProgram {
    enum class Kind : uint8_t { TrueType, Cff };

    Kind kind = Kind::TrueType;
    std::shared_ptr<const std::string> bytes;
    text::FontFace face;     // TrueType
    text::CffOutlines cff;   // Cff: a bare one, or the one of an OpenType font

    const text::GlyphSource& Outlines() const {
        return kind == Kind::Cff ? static_cast<const text::GlyphSource&>(cff) : face;
    }
    // The program's own advance of `glyph`, in thousandths of an em; 0 for a glyph it does not have.
    double Advance(uint16_t glyph) const;
    size_t Bytes() const { return sizeof(*this) + bytes->size() + (kind == Kind::Cff ? cff.TableBytes() : 0); }
};

// The stream of a font descriptor's FontFile, FontFile2 or FontFile3; null for a font not embedded.
const PdfValue& ProgramStream(const PdfFile& file, const PdfValue& descriptor);

// The program in `stream`. Its first bytes say what it is, not its keys: files mix those up. nullptr,
// with `what` set, for one that cannot be read.
std::shared_ptr<const FontProgram> ReadFontProgram(const PdfFile& file, const PdfValue& stream, PageWork& work,
                                                   std::string& what);

} // namespace rgui::pdf
