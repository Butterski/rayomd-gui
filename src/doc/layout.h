// SPDX-License-Identifier: Apache-2.0
// The layout of a Flow: each chunk into lines, table rows and rules of a given width (ChunkLayout, kept
// with the chunk from build to build), then those onto pages as Word sets them, or one sheet a chapter as
// a reading system does (Layout). Lengths are points, y down. Text is placed by spans of one style: whoever
// draws or measures inside one walks its characters through its typeface's advances.
#pragma once

#include "doc/flow.h"
#include "doc/fonts.h"
#include "doc/math.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace rgui::doc {

struct Span {
    uint32_t begin = 0;        // Chunk::text
    uint32_t end = 0;
    float x = 0;               // from the left edge of the page's text area
    float width = 0;
    float space = 0;           // added after every space (justified text)
    float size = 0;            // points to the em, a script's own
    float rise = 0;            // of its baseline above the line's
    uint16_t style = 0;        // Styles::chars
    uint16_t face = 0;         // Layout::faces
    uint32_t object = kNone;   // Chunk::objects
    uint32_t link = kNone;     // Chunk::links
    // Text that runs from the right: its first character is the rightmost. What it shows, a character for each of its
    // own in their order (joined letters, turned brackets), ChunkLayout::shown from here on.
    bool fromRight = false;
    uint32_t shown = 0;
};

struct Line {
    uint32_t spanBegin = 0;    // ChunkLayout::spans
    uint32_t spanEnd = 0;
    uint32_t begin = 0;        // its text, the spaces at its end included; `end` begins the next line's
    uint32_t end = 0;
    uint32_t paragraph = 0;    // Chunk::paragraphs
    float x = 0;               // where its text area starts
    float width = 0;
    float y = 0;               // its top, from its item's
    float height = 0;
    float baseline = 0;        // from its top
    float spare = 0;           // of its height, below its text: need not fit on the page
    bool mixed = false;        // its spans are in the order they are seen in, not in that of the text
};

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    Color color = 0;
};

// The number a list item's marker shows: its own, and through `parent` those of the levels above it.
struct Label {
    int value = 0;
    uint32_t parent = kNone;   // Layout::labels
};

// A piece of a chunk that pages are made of, top to bottom.
struct Item {
    enum class Kind : uint8_t {
        Paragraph,
        Row,        // of a table: its cells' lines and rects
        BoxOpen,    // ChunkLayout::boxes[index] starts, and ends
        BoxClose,
        Break,      // a page break
    };
    Kind kind = Kind::Paragraph;
    bool breakBefore = false;
    bool keepNext = false;
    bool keepLines = false;
    bool widowControl = false;
    bool contextual = false;
    bool header = false;       // a row repeated on every page
    bool whole = false;        // a row not to be split
    uint16_t name = 0;         // ParagraphStyle::name
    uint32_t index = 0;        // Chunk::paragraphs, Chunk::rows, ChunkLayout::boxes
    uint32_t table = kNone;    // a row's: Chunk::tables
    uint32_t lineBegin = 0;    // ChunkLayout::lines; both the line after it for a box's ends and a break: items are in the order of their lines
    uint32_t lineEnd = 0;
    uint32_t rectBegin = 0;    // ChunkLayout::rects: a row's fills and borders, from its top
    uint32_t rectEnd = 0;
    uint32_t closeEnd = 0;     // and from rectEnd on its bottom edges, drawn where the table or its page ends
    uint32_t markBegin = 0;    // ChunkLayout::marks
    uint32_t markEnd = 0;
    float height = 0;
    float before = 0;          // space above and below
    float after = 0;
    float padTop = 0;          // of a row: its cells' padding, which is on every page a split one is on
    float padBottom = 0;
};

struct PlacedBox {
    uint32_t box = 0;          // Chunk::boxes
    float x = 0;               // its border's outer left edge
    float width = 0;           // to its outer right edge
};

struct NoteMark {
    uint32_t line = 0;
    uint32_t id = 0;
};

struct PlacedFormula {
    uint32_t object = 0;       // Chunk::objects
    std::shared_ptr<const Formula> formula;
};
// The text an object shows that is not in the document: a note's or page's number, the source of a
// formula that cannot be set.
struct ObjectText {
    uint32_t object = 0;
    std::string text;
};

// An emoji of the text that is shown as one picture (text/emoji.h): a step of the caret, whole in one line and one span.
struct PlacedEmoji {
    uint32_t begin = 0;        // Chunk::text
    uint32_t end = 0;
    float advance = 0;         // em
};

struct ChunkLayout {
    std::shared_ptr<const Chunk> chunk;
    std::vector<Span> spans;
    std::vector<Line> lines;
    std::vector<Rect> rects;
    std::vector<Item> items;
    std::vector<PlacedBox> boxes;
    std::vector<NoteMark> marks;           // by line
    std::vector<PlacedFormula> formulas;   // by object
    std::vector<ObjectText> texts;         // by object
    std::vector<PlacedEmoji> emoji;        // in the order of the text
    std::string shown;                     // of spans from the right
    std::vector<uint32_t> listItems;       // the paragraphs with Paragraph::item: the n-th's label is the part's n-th

    const Formula* FormulaOf(uint32_t object) const;
    std::string_view TextOf(uint32_t object) const;   // empty for none
    // The first emoji that ends behind `at`; emoji.data() + emoji.size() for none.
    const PlacedEmoji* EmojiFrom(uint32_t at) const;
    // The emoji text[at] belongs to; nullptr for none.
    const PlacedEmoji* EmojiAt(uint32_t at) const {
        const PlacedEmoji* const from = EmojiFrom(at);
        return from != emoji.data() + emoji.size() && from->begin <= at ? from : nullptr;
    }
    // What it was made with besides the chunk.
    float width = 0;
    uint64_t numbers = 0;                  // of what moved its text besides: note numbers, list markers, pictures that give their own size
};

// An item on a page: a paragraph's lines [lineBegin, lineEnd), or a row between `top` and `bottom`, those
// from its own top. `y` is where the item's top is or would be.
struct Placed {
    uint32_t part = 0;         // Layout::parts
    uint32_t item = 0;
    uint32_t lineBegin = 0;    // ChunkLayout::lines: of a row all its lines whose bottom is in (top, bottom]
    uint32_t lineEnd = 0;
    float y = 0;
    float top = 0;
    float bottom = 0;
    float shown = 0;           // of a row: its fills and borders from `top - shown` on, to `bottom + shownBelow`
    float shownBelow = 0;
    bool repeated = false;     // a header row again
    bool closes = false;       // a row that is the last of its table on the page
};

struct Page {
    uint32_t section = 0;
    int number = 1;
    float width = 0;
    float height = 0;
    float left = 0;            // the text area's left edge: every x counts from it
    uint32_t placedBegin = 0;  // Layout::placed, by y but for notes and frames at the foot, which come last
    uint32_t placedEnd = 0;
    uint32_t footBegin = 0;    // from here on those at the foot
    uint32_t rectBegin = 0;    // Layout::rects
    uint32_t rectEnd = 0;
};

struct Layout {
    std::shared_ptr<const Flow> flow;
    std::vector<std::shared_ptr<const ChunkLayout>> parts;   // the chunks', then the notes'
    std::vector<const Typeface*> faces;
    std::vector<uint16_t> styleFaces;        // by Styles::chars
    std::vector<Placed> placed;
    std::vector<Rect> rects;                 // fills and borders of boxes, under the text: page coordinates, x from Page::left
    std::vector<Page> pages;
    std::vector<uint32_t> partLabels;        // where each part's list items start in `labels`, then the end
    std::vector<Label> labels;               // of the paragraphs with Paragraph::item, in order
    std::unordered_map<uint32_t, uint32_t> noteNumbers;   // by id
    std::vector<uint32_t> noteIds;           // of the notes' parts
    uint32_t chunks = 0;                     // parts [0, chunks) are the chunks'
    bool emoji = false;                      // whether it has pictures for emoji (ChunkLayout::emoji)

    const Typeface& FaceOf(const Span& span) const { return *faces[span.face]; }
    // Of a list item's marker, by its style.
    const Typeface& MarkerFace(uint16_t style) const { return *faces[styleFaces[style]]; }
};

struct LayoutParams {
    float sheetWidth = 480;    // of a sheet, margins included; a paged flow's sections have their own
    float sheetMargin = 36;
};

// Lays flows out one after the other, sharing chunk layouts between those of one document. One thread at a
// time.
class Layouter {
public:
    explicit Layouter(FontLibrary& fonts);
    ~Layouter();
    Layouter(const Layouter&) = delete;
    Layouter& operator=(const Layouter&) = delete;

    // Nullptr when `cancel` was set.
    std::shared_ptr<const Layout> LayOut(const std::shared_ptr<const Flow>& flow, const LayoutParams& params,
                                         const std::atomic<bool>* cancel = nullptr);
    // Band `band` (Flow::bands) of `body`, a layout of LayOut's, in `width`, with its page's numbers: a Layout of
    // that one part, without pages.
    std::shared_ptr<const Layout> LayOutBand(const Layout& body, uint32_t band, float width, int page, int pages);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// ---- inside a line ------------------------------------------------------------------------------------

// The text a span shows.
std::string_view TextOf(const ChunkLayout& part, const Span& span);
// Calls each(at, length, cp, advance) for the characters of a text span in the text's order, `cp` what is shown for
// the one at `at`; until it returns false. An emoji shown as a picture is one of them, `cp` then kPicture.
constexpr uint32_t kPicture = 0xFFFFFFFF;
template <class Each>
void Walk(const ChunkLayout& part, const Span& span, const Typeface& face, Each&& each);
// Sets `stretches` to where [begin, end) of the text is on `line`: from and to of each stretch, from left to right.
void Stretches(const Layout& layout, const ChunkLayout& part, const Line& line, uint32_t begin, uint32_t end,
               std::vector<std::pair<float, float>>& stretches);
// The x of the text position `at` (a character's start, or the line's end) in `line`.
float XOf(const Layout& layout, const ChunkLayout& part, const Line& line, uint32_t at);
// The text position nearest to `x` in `line`, at a character's start or end; the position after an object or
// a character when `x` is in its right half.
uint32_t PositionAt(const Layout& layout, const ChunkLayout& part, const Line& line, float x);
// "12.", "iv)", "•": the marker of the list item `paragraph` of `chunk` with label `label`.
std::string MarkerText(const Layout& layout, const Chunk& chunk, const Paragraph& paragraph, uint32_t label);

template <class Each>
void Walk(const ChunkLayout& part, const Span& span, const Typeface& face, Each&& each) {
    const std::string_view text = part.chunk->text, shown = part.shown;
    size_t other = span.shown;
    const PlacedEmoji* emoji = part.EmojiFrom(span.begin);
    const PlacedEmoji* const last = part.emoji.data() + part.emoji.size();
    for (uint32_t i = span.begin; i < span.end;) {
        if (emoji != last && emoji->begin == i) {
            const uint32_t bytes = emoji->end - i;
            if (!each(i, bytes, kPicture, emoji->advance * span.size)) return;
            i += bytes;
            other += bytes;   // shown as it is written
            emoji++;
            continue;
        }
        size_t length = 1;
        uint32_t cp = CharacterAt(text, i, length);
        const bool space = cp == ' ';
        if (span.fromRight) {
            size_t taken = 1;
            cp = CharacterAt(shown, other, taken);
            other += taken;
        }
        const float advance = face.Find(cp).advance * span.size + (space ? span.space : 0);
        if (!each(i, static_cast<uint32_t>(length), cp, advance)) return;
        i += static_cast<uint32_t>(length);
    }
}

} // namespace rgui::doc
