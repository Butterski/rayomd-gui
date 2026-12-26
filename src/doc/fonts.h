// SPDX-License-Identifier: Apache-2.0
// The fonts of the EPUB and DOCX views: which faces draw text of a family list, weight and slant, with
// the usual stand-ins for families the system lacks (Liberation Sans for Arial), and which glyph of
// them shows a character. Faces and typefaces live as long as their library and are read by any
// number of threads without locks; a page of 256 characters is looked up once.
#pragma once

#include "common/text_utils.h"
#include "doc/flow.h"
#include "text/fontindex.h"
#include "text/glyphsource.h"
#include "text/sfnt.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace rgui::doc {

// The character at text[at] and the bytes it takes: U+FFFD for a byte that is not UTF-8.
inline uint32_t CharacterAt(std::string_view text, size_t at, size_t& length) {
    uint32_t cp = static_cast<unsigned char>(text[at]);
    length = 1;
    if (cp >= 0x80 && !RayoMd::Text::DecodeUtf8(text, at, cp, length)) {
        cp = 0xFFFD;
        length = 1;
    }
    return cp;
}

// A face as the views draw it: a font's, or one slanted or made heavier from it where the family has
// no face of its own. Lengths are in em.
class Face final : public text::GlyphSource {
public:
    uint32_t SourceId() const override { return id_; }
    bool GlyphPath(uint16_t glyph, gfx::Path& out, gfx::WorkBudget* budget = nullptr) const override;
    gfx::Matrix UnitsToEm(uint16_t glyph) const override;

    // A line of CSS's normal height: hhea's ascent, descent (positive) and gap.
    float Ascent() const { return ascent_; }
    float Descent() const { return descent_; }
    float Gap() const { return gap_; }
    // Word's single line: OS/2's win ascent and descent, and what the font's own gap adds above.
    float WordAscent() const { return wordAscent_; }
    float WordDescent() const { return wordDescent_; }
    float WordGap() const { return wordGap_; }
    // The middle of the underline (below the baseline) and of the strikeout (above it).
    float Underline() const { return underline_; }
    float UnderlineWidth() const { return underlineWidth_; }
    float Strike() const { return strike_; }
    float StrikeWidth() const { return strikeWidth_; }

private:
    friend class FontLibrary;
    friend class Typeface;
    const text::FontFace* font_ = nullptr;   // nullptr: the system has no font, nothing is drawn
    uint32_t id_ = 0;
    bool slanted_ = false;
    bool heavier_ = false;
    float ascent_ = 0.8f, descent_ = 0.2f, gap_ = 0;
    float wordAscent_ = 0.9f, wordDescent_ = 0.2f, wordGap_ = 0;
    float underline_ = 0.11f, underlineWidth_ = 0.05f, strike_ = 0.25f, strikeWidth_ = 0.05f;
};

struct Glyph {
    uint16_t id = 0;       // in its face
    uint16_t face = 0;     // Typeface::FaceAt
    float advance = 0;     // em
};

class FontLibrary;

// The faces of one family list, weight and slant, the first the family's own.
class Typeface {
public:
    static constexpr uint16_t kMaxFaces = 48;

    // The glyph of `cp` (below 0x110000). A character no font has gives glyph 0 of the first face.
    const Glyph& Find(uint32_t cp) const {
        const Glyph* const page = Page(cp >> 8);
        const Glyph& glyph = (page ? page : MakePage(cp >> 8))[cp & 0xFF];
        return glyph.face != kSought ? glyph : Seek(cp);
    }
    // The glyphs of U+0000 to U+00FF.
    const Glyph* Latin() const {
        const Glyph* const page = Page(0);
        return page ? page : MakePage(0);
    }
    // How wide `text` is on one line, em.
    float Width(std::string_view text) const;
    const Face& FaceAt(uint16_t index) const { return *faces_[index].load(std::memory_order_acquire); }
    const Face& First() const { return FaceAt(0); }

    ~Typeface();
    Typeface(const Typeface&) = delete;
    Typeface& operator=(const Typeface&) = delete;

private:
    friend class FontLibrary;
    static constexpr uint16_t kSought = 0xFFFF;   // Glyph::face: the usual fonts lack it, all others not asked
    static constexpr uint32_t kPages = 0x1100;
    using Pages = std::atomic<const Glyph*>;

    explicit Typeface(FontLibrary& library, bool bold, bool italic) : library_(library), bold_(bold), italic_(italic) {}

    const Glyph* Page(uint32_t page) const {
        if (page < 256) return low_[page].load(std::memory_order_acquire);
        if (page >= kPages) return blank_;
        const Pages* const high = high_.load(std::memory_order_acquire);
        return high ? high[page - 256].load(std::memory_order_acquire) : nullptr;
    }
    const Glyph* MakePage(uint32_t page) const;
    const Glyph& Seek(uint32_t cp) const;

    static const Glyph blank_[256];

    FontLibrary& library_;
    const bool bold_;
    const bool italic_;
    mutable std::atomic<const Face*> faces_[kMaxFaces] = {};
    mutable uint16_t faceCount_ = 0;           // under the library's lock
    mutable uint16_t ownFaces_ = 0;            // those of the family list, asked before the fallbacks
    mutable Pages low_[256] = {};
    mutable std::atomic<Pages*> high_{nullptr};
    mutable std::vector<std::unique_ptr<const Glyph[]>> made_;   // every page ever published
};

class FontLibrary {
public:
    // At most this many font files are open, and fonts of documents.
    static constexpr size_t kMaxOpen = 512;

    explicit FontLibrary(const text::FontIndex& index);
    ~FontLibrary();
    FontLibrary(const FontLibrary&) = delete;
    FontLibrary& operator=(const FontLibrary&) = delete;

    // The typeface of `families`, a CSS list ("Lora,Georgia,serif"; Styles::families), the fonts in
    // `embedded` before the system's. Waits for the font index's scan. Any thread.
    const Typeface& Get(std::string_view families, bool bold, bool italic, const std::vector<EmbeddedFont>* embedded = nullptr);

    // Whether what is laid out from now on has pictures for emoji (text/emoji.h); at first not. Any thread.
    void SetEmoji(bool on);
    bool Emoji() const;
    // The advance in em of `emoji` (all of text::EmojiLength), 0 for one that stays text. The first call reads the system's
    // emoji font, and each new emoji is measured: for a thread nobody waits for. Any thread.
    float EmojiAdvance(std::string_view emoji);

private:
    friend class Typeface;
    struct Impl;

    std::unique_ptr<Impl> impl_;
};

} // namespace rgui::doc
