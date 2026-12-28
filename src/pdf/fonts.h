// SPDX-License-Identifier: Apache-2.0
// PDF fonts of the preview: from a font dictionary to glyphs and advances.
//
// - Simple fonts (Type1, MMType1, TrueType; font_simple.cpp) show a glyph a byte, by the names /Encoding
//   gives the codes, else as the font program itself has them. Programs: TrueType, CFF, OpenType, Type 1
//   (font_type1.h).
// - Those not embedded, the standard 14 fonts among them, are drawn with the system's faces
//   (font_substitute.h), as wide as /Widths says, else as Adobe's metrics. An embedded program without
//   /Widths has its own advances.
// - Type0 fonts (font_cid.cpp) map codes to CIDs by /Identity-H, /Identity-V or a CMap in the file (cmap.h),
//   on Identity at most. CIDs are glyph numbers, through /CIDToGIDMap where there is one, or what the
//   charset of a CID-keyed CFF has; widths /W, /DW, downwards /W2, /DW2. Those not embedded show a system
//   face by the code points of /ToUnicode, of the CMaps in Unicode (Uni*-UCS2-*, Uni*-UTF16-*) and
//   90ms-RKSJ, of Adobe-Japan1, or of the glyph numbers that TrueType fonts have in common.
// - Type 3 fonts (font_type3.cpp) name the streams of their glyphs.
// Tables made as the font is read hold the glyph and the advance of every code; nothing is searched a letter.
// Anything else is unsupported: its text is not drawn and the renderer reports font:<what>.
//
// Fonts own a copy of their font program, so a cached font outlives the PdfFile it came from and
// the same font in the next preview build (same ValueHash) keeps its glyph-source id, and so its
// glyphs in the glyph caches.
#pragma once

#include "pdf/lru.h"
#include "pdf/pagework.h"
#include "pdf/reader.h"
#include "pdf/type3.h"
#include "text/fontindex.h"
#include "text/glyphsource.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace rgui::pdf {

// One shown code.
struct PdfGlyph {
    uint16_t glyph = 0;      // of Source(); of a Type 3 font the code
    bool shown = true;       // false: the code has no glyph, only its advance
    bool wordSpace = false;  // a single-byte code 32: Tw applies
    double width = 0;        // advance in thousandths of text space; of a vertical font downwards, negative
    double originX = 0;      // vertical: where the glyph's origin lies from the pen, in thousandths, taken
    double originY = 0;      // from it (the position vector)
};

class PdfFont {
public:
    virtual ~PdfFont() = default;

    // The next code of `bytes` from `at`, which moves past it. False at the end (a trailing
    // partial code is dropped). An unsupported font may have codes and advances too: what follows
    // its text then keeps its place.
    virtual bool Next(std::string_view bytes, size_t& at, PdfGlyph& out) const = 0;
    // Where the glyphs' outlines come from, with whatever shape the font gives them in its
    // UnitsToEm; nullptr for a Type 3 and for an unsupported font.
    virtual const text::GlyphSource* Source() const = 0;
    // The glyph streams of a Type 3 font.
    virtual const Type3Font* Type3() const { return nullptr; }
    // Whether text in it is outlines set along a line. Else Unsupported, Type3 or Vertical tells why not.
    bool Plain() const { return plain_; }
    // Whether lines run downwards (PdfGlyph::originX and originY count).
    virtual bool Vertical() const { return false; }
    // For an unsupported font, what the renderer reports ("font:no-substitute:Helvetica", ...); empty
    // otherwise.
    virtual std::string_view Unsupported() const { return {}; }
    // Memory the font holds, for the cache's budget.
    virtual size_t Bytes() const = 0;

protected:
    bool plain_ = true;
};

class FontCache;
struct FontProgram;

// Reads the font dictionary `font` (resolved) of `file`. Never nullptr: a font that cannot be
// read is an unsupported one, "font:budget" when `work` ran out before it had its glyphs; when it ran out
// among them, some are missing and `work` tells. `index` finds the faces of the
// standard fonts; nullptr has none. Font programs are shared with the fonts of `cache`.
std::shared_ptr<const PdfFont> LoadFont(const PdfFile& file, const PdfValue& font, const text::FontIndex* index,
                                        PageWork& work, FontCache* cache = nullptr);

// Fonts keyed by PdfFile::ValueHash of the font's entry (its dictionaries and programs, whatever
// the object numbers) and the font index, least recently used evicted beyond a byte budget.
// Safe to use from any number of threads at once.
class FontCache {
public:
    static constexpr size_t kDefaultBudget = 64u << 20;

    explicit FontCache(size_t budgetBytes = kDefaultBudget) : cache_(budgetBytes) {}

    // The font of `entry` (a font dictionary or a reference to one), from the cache or read now. Kept
    // but for Type 3 fonts, which live in their file, and what `work` ended.
    std::shared_ptr<const PdfFont> Load(const PdfFile& file, const PdfValue& entry, const text::FontIndex* index,
                                        PageWork& work);

    size_t Bytes() const { return cache_.Bytes(); }
    size_t Count() const { return cache_.Count(); }

    // The program of a font read before, by its stream's ValueHash, while any font has it: files name one in
    // several fonts.
    std::shared_ptr<const FontProgram> FindProgram(const PdfHash& key);
    void KeepProgram(const PdfHash& key, const std::shared_ptr<const FontProgram>& program);

private:
    LruCache<PdfHash, PdfFont, PdfHashHasher> cache_;
    std::mutex programsMutex_;
    std::unordered_map<PdfHash, std::weak_ptr<const FontProgram>, PdfHashHasher> programs_;
    size_t alive_ = 64;  // how many of them there were when the others were last let go
};

// The process's font cache, which preview builds share.
FontCache& SharedFontCache();

} // namespace rgui::pdf
