// SPDX-License-Identifier: Apache-2.0
// What the readers of PDF fonts share: embedded font programs, the font that is not drawn, and the
// reader of each kind (LoadFont picks one).
#pragma once

#include "pdf/encodings.h"
#include "pdf/font_type1.h"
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

// Simple fonts (Type1, MMType1, TrueType), composite ones (Type0) and Type 3 fonts: `dict` is the font's
// dictionary, `entry` what led to it, `cache` may have its program.
std::shared_ptr<const PdfFont> LoadSimpleFont(const PdfFile& file, const PdfValue& dict, const text::FontIndex* index,
                                              PageWork& work, FontCache* cache);
std::shared_ptr<const PdfFont> LoadCompositeFont(const PdfFile& file, const PdfValue& dict, const text::FontIndex* index,
                                                 PageWork& work, FontCache* cache);
std::shared_ptr<const PdfFont> LoadType3Font(const PdfFile& file, const PdfValue& dict, const PdfValue& entry,
                                             PageWork& work);

// Pays for looking keys up in `dict`, which goes through its entries for each: fonts share dictionaries, and a
// file may make one as long as it likes. False when `work` ran out.
bool PayLookups(const PdfValue& dict, PageWork& work);

// The name in a font's /BaseFont, without a subset's tag, no longer than a
// PostScript name may be; empty for none.
std::string_view NameOf(const PdfFile& file, const PdfValue& font);

// What looking up the name of one glyph of a font may cost, in PageWork's units.
constexpr uint64_t kNameUnits = 128;

// The names that a simple font's codes have by its /Encoding.
struct SimpleEncoding {
    CodeNames names;
    bool declared = false;  // it names an encoding or differences from one
    bool own = false;       // codes without a name are as the font program itself has them
};
// `fallback`: the encoding of a font that declares no base; nullptr: its program's own.
void ReadEncoding(const PdfFile& file, const PdfValue& dict, const BaseEncoding* fallback, PageWork& work,
                  SimpleEncoding& out);
// The advances from /Widths; false without it. Codes it leaves out have `missing`.
bool ReadWidths(const PdfFile& file, const PdfValue& dict, double missing, double (&widths)[256]);

// The decoded bytes of a font program or a map, at most `limit` (filters.h) of them, held apart from the
// file; copying them is paid to `work` too, so it bounds what a page's fonts hold together. nullptr, with
// `what` set, when the stream is missing or cannot be decoded.
std::shared_ptr<const std::string> ReadFontStream(const PdfFile& file, const PdfValue& stream, size_t limit,
                                                  PageWork& work, std::string& what);

// An embedded font program and the bytes it reads.
struct FontProgram {
    enum class Kind : uint8_t { TrueType, Cff, Type1 };

    Kind kind = Kind::TrueType;
    std::shared_ptr<const std::string> bytes;
    text::FontFace face;     // TrueType
    text::CffOutlines cff;   // Cff: a bare one, or the one of an OpenType font
    Type1Outlines type1;

    const text::GlyphSource& Outlines() const {
        if (kind == Kind::TrueType) return face;
        return kind == Kind::Cff ? static_cast<const text::GlyphSource&>(cff) : type1;
    }
    // The program's own advance of `glyph`, in thousandths of an em; 0 for a glyph it does not have. A
    // charstring may be long before it tells, so reading it is paid to `work`.
    double Advance(uint16_t glyph, PageWork& work) const;
    size_t Bytes() const { return sizeof(*this) + bytes->capacity() + cff.TableBytes() + type1.TableBytes(); }
};

// The entry FontFile, FontFile2 or FontFile3 of a font descriptor, unresolved, as the file knows the hash of
// an object and not of its value; null for a font not embedded.
const PdfValue& ProgramStream(const PdfFile& file, const PdfValue& descriptor);

// The program in `stream`. Its first bytes say what it is, not its keys: files mix those up. nullptr,
// with `what` set, for one that cannot be read. One that a font in `cache` has is shared.
std::shared_ptr<const FontProgram> ReadFontProgram(const PdfFile& file, const PdfValue& stream, PageWork& work,
                                                   std::string& what, FontCache* cache);

} // namespace rgui::pdf
