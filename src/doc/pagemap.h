// SPDX-License-Identifier: Apache-2.0
// Places on the pages of a layout: where a text position is drawn, which one is at a point, which comes
// next in reading order, and, for the DOCX of a Markdown document, where a position is in the Markdown
// and back. Made with the layout on the worker's thread, read-only after.
#pragma once

#include "doc/layout.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace rgui::doc {

class ReferenceWriter;

inline constexpr size_t kNoSource = static_cast<size_t>(-1);

// Before the character at `at` (Chunk::text) of a paragraph, or at its end.
struct TextPosition {
    uint32_t part = kNone;      // Layout::parts
    uint32_t paragraph = 0;     // Chunk::paragraphs
    uint32_t at = 0;

    bool Valid() const { return part != kNone; }
    bool operator==(const TextPosition& o) const { return part == o.part && paragraph == o.paragraph && at == o.at; }
    bool operator!=(const TextPosition& o) const { return !(*this == o); }
    bool operator<(const TextPosition& o) const {
        return part != o.part ? part < o.part : paragraph != o.paragraph ? paragraph < o.paragraph : at < o.at;
    }
};

// Where a line is on the pages.
struct LinePlace {
    uint32_t page = kNone;
    uint32_t line = 0;          // ChunkLayout::lines
    float y = 0;                // its top on the page, points

    bool Valid() const { return page != kNone; }
};

// Text that was built with characters the document does not have: `bytes` of them at `at`, which offsets
// into the document's own text leave out.
struct Ghost {
    size_t at = kNoSource;
    size_t bytes = 0;
};

class PageMap {
public:
    // `references`: the names of the document's build, nullptr without any.
    explicit PageMap(std::shared_ptr<const Layout> layout, Ghost ghost = {},
                     std::shared_ptr<const ReferenceWriter> references = nullptr);

    const Layout& Of() const { return *layout_; }
    const std::shared_ptr<const Layout>& Shared() const { return layout_; }
    const Chunk& ChunkOf(const TextPosition& p) const { return *layout_->parts[p.part]->chunk; }
    const Paragraph& ParagraphOf(const TextPosition& p) const { return ChunkOf(p).paragraphs[p.paragraph]; }
    const ReferenceWriter* References() const { return references_.get(); }

    // ---- on the page ----
    // The line `p` is on; at the end of a wrapped line that is the next one.
    LinePlace Place(const TextPosition& p) const;
    // Its x on the page, points.
    float X(const TextPosition& p, const LinePlace& place) const;
    // The position nearest to a point of page `page`; none on a page without text. `exact` tells whether the
    // point is on text (not beside a line's end, between paragraphs or in a margin).
    TextPosition At(uint32_t page, float x, float y, bool* exact = nullptr) const;
    // The link, or the object, drawn at a point of page `page`: its index in the part's chunk, kNone for none.
    struct Hit {
        uint32_t part = kNone;
        uint32_t link = kNone;
        uint32_t object = kNone;
        TextPosition position;
    };
    Hit HitAt(uint32_t page, float x, float y) const;
    // Where the anchor `name` is.
    TextPosition Anchor(std::string_view name) const;

    // ---- in reading order ----
    // What is written as one thing may be several characters on the page: a reference, "fig. 1" for "@fig:rig", or the
    // words of a missing picture. None of the positions these functions and At give lies in one.
    // The position a character on or back; the next paragraph's start, the one before's end past the ends
    // of a paragraph. `p` itself at the ends of the document. Paragraphs without a place on a page are
    // passed over.
    TextPosition Next(const TextPosition& p) const;
    TextPosition Previous(const TextPosition& p) const;
    TextPosition NextWord(const TextPosition& p) const;
    TextPosition PreviousWord(const TextPosition& p) const;
    TextPosition First() const;
    TextPosition Last() const;
    // The start and end of p's line.
    TextPosition LineStart(const TextPosition& p) const;
    TextPosition LineEnd(const TextPosition& p) const;
    // The position on the line `down` lines below (above for a negative one), nearest to `x` on the page.
    TextPosition Vertical(const TextPosition& p, float x, int down) const;
    // The word around `p`.
    void Word(const TextPosition& p, TextPosition& begin, TextPosition& end) const;

    // ---- in the Markdown ----
    // Whether the paragraph's text is the document's to edit.
    bool Sourced(const TextPosition& p) const { return BaseOf(p) != kNoSource && ParagraphOf(p).sourced; }
    // The offset where text typed at `p` goes: after what the character before it is written as, so that
    // it takes that one's format; at a paragraph's start before the first one. kNoSource when the paragraph
    // has no place in the document.
    size_t SourceOf(const TextPosition& p) const;
    // The Markdown [begin, end) of the text [from, to) of one paragraph, without what its neighbours need;
    // false when nothing of it is the document's.
    bool SourceRange(const TextPosition& from, uint32_t to, size_t& begin, size_t& end) const;
    // The paragraph's content in the Markdown.
    bool ParagraphRange(const TextPosition& p, size_t& begin, size_t& end) const;
    // The position that shows the offset `source`: inside the text written there, else at the nearest text
    // before it, in its block.
    TextPosition PositionOf(size_t source) const;

private:
    struct Entry {
        uint32_t placed = 0;    // Layout::placed
        uint32_t page = 0;
    };

    enum class Side : uint8_t { Begin, End, Near };
    // `p`, or the side of the thing it lies in.
    TextPosition Outside(TextPosition p, Side side) const;
    TextPosition NearestTo(uint32_t page, float x, float y, bool* exact) const;
    size_t BaseOf(const TextPosition& p) const;
    size_t WithoutGhost(size_t built) const;
    size_t WithGhost(size_t source) const;
    bool Shown(uint32_t part, uint32_t paragraph) const;
    TextPosition InParagraph(uint32_t part, uint32_t paragraph, uint32_t relative) const;
    TextPosition InBlock(const Source& block, uint32_t firstPart, size_t markupBase, bool note, uint32_t relative) const;
    const Item& ItemOfLine(const ChunkLayout& part, uint32_t line, uint32_t& index) const;
    uint32_t LineOf(const TextPosition& p) const;

    std::shared_ptr<const Layout> layout_;
    Ghost ghost_;
    std::shared_ptr<const ReferenceWriter> references_;
    std::vector<uint32_t> partStart_;    // of each part's entries, by item and line; then the end
    std::vector<Entry> entries_;
};

} // namespace rgui::doc
