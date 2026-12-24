// SPDX-License-Identifier: Apache-2.0
// The document model of the EPUB and DOCX views: what a reader (docx_reader.h, epub_reader.h) makes
// of a package's markup, before any layout. A Flow is a list of immutable Chunks, runs of the
// markup's top-level elements of some kilobytes each: a new build of an edited document shares the
// chunks whose markup did not change with the build before it, and their layouts with them
// (layout.h). Text is UTF-8 in one buffer a chunk; paragraphs, runs and nodes are flat arrays of
// offsets into it, so a chunk of a hundred paragraphs is a dozen allocations.
//
// Sizes are points, colours straight 0xAARRGGBB (0: none).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rgui::doc {

using Color = uint32_t;
inline constexpr Color kBlack = 0xFF000000u;
inline constexpr uint32_t kNone = 0xFFFFFFFFu;
// An object (a picture, a formula, a note reference) stands in the text as this character, U+FFFC.
inline constexpr char kObject[] = "\xEF\xBF\xBC";
inline constexpr size_t kObjectBytes = 3;
inline constexpr uint32_t kEndnotes = 0x40000000u;

// ---- styles -------------------------------------------------------------------------------------

struct CharStyle {
    uint16_t family = 0;       // Styles::families
    int8_t script = 0;         // 1 superscript, -1 subscript: drawn smaller and raised or lowered
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strike = false;
    bool code = false;         // inline code
    bool mark = false;         // highlighted text
    bool keep = false;         // no line ends in it, as long as it fits one
    float size = 11;           // points, a script's before it is made smaller
    Color color = kBlack;
    Color fill = 0;            // behind the text

    bool operator==(const CharStyle& o) const {
        return family == o.family && script == o.script && bold == o.bold && italic == o.italic &&
               underline == o.underline && strike == o.strike && code == o.code && mark == o.mark && keep == o.keep && size == o.size &&
               color == o.color && fill == o.fill;
    }
};

enum class Align : uint8_t { Left, Center, Right, Justify };

enum class LineRule : uint8_t {
    Multiple,   // `line` times the font's line, the room it adds above the text (Word)
    Css,        // `line` times the font size, the text in the middle of it (CSS line-height)
    Exact,      // `line` points
    AtLeast,    // `line` points or the font's line, whichever is more
};

// What a paragraph is, for the toolbar, for editing and for the Markdown of an opened file.
enum class Role : uint8_t { Body, Heading, Title, Quote, Code, MathSource, Figure, Rule, Cell, Contents, Note };

enum class TabKind : uint8_t { Left, Center, Right };
struct TabStop {
    float at = 0;              // from the paragraph's text area, before its indent
    TabKind kind = TabKind::Left;
    bool operator==(const TabStop& o) const { return at == o.at && kind == o.kind; }
};

struct ParagraphStyle {
    Role role = Role::Body;
    uint8_t level = 0;         // a heading's, 1 to 6
    Align align = Align::Left;
    LineRule rule = LineRule::Multiple;
    bool keepNext = false;
    bool keepLines = false;
    bool widowControl = true;
    bool breakBefore = false;  // starts a page
    bool contextual = false;   // no `before` and `after` against a neighbour of the same `name`
    bool fromRight = false;    // runs from the right: its first line's indent, marker and lines start there
    bool preserve = false;     // white space as written, no wrapping at the end of a line's spaces (<pre>)
    float line = 1;
    float left = 0;            // indents within the container
    float right = 0;
    float first = 0;           // the first line's, from `left`: negative for a hanging one
    float before = 0;
    float after = 0;
    uint16_t tabs = 0;         // Styles::tabs
    uint16_t mark = 0;         // Styles::chars: an empty paragraph's text would have it
    uint16_t name = 0;         // the same for paragraphs of one named style (a DOCX's)

    bool operator==(const ParagraphStyle& o) const {
        return role == o.role && level == o.level && align == o.align && rule == o.rule && keepNext == o.keepNext &&
               keepLines == o.keepLines && widowControl == o.widowControl && breakBefore == o.breakBefore &&
               contextual == o.contextual && name == o.name && fromRight == o.fromRight && preserve == o.preserve && line == o.line && left == o.left && right == o.right && first == o.first &&
               before == o.before && after == o.after && tabs == o.tabs && mark == o.mark;
    }
};

// The styles a document's chunks name by index, each once. A reader only adds to them, so a chunk
// kept from an earlier build names the same styles in a later one's.
struct Styles {
    std::vector<std::string> families;                 // "Arial"; a CSS list in order, unquoted: "Lora,Georgia,serif"
    std::vector<CharStyle> chars;
    std::vector<ParagraphStyle> paragraphs;
    std::vector<std::vector<TabStop>> tabs;            // [0] is empty: stops every defaultTab points
    float defaultTab = 36;
};

// ---- a chunk's content ----------------------------------------------------------------------------

enum class ObjectKind : uint8_t {
    Picture,    // `media`, `width` x `height`; `text` its alternative text
    Formula,    // `text` its TeX; `display`: a display formula, on a line of its own, centred
    NoteMark,   // a reference to note `id`, shown as its number
    NoteNumber, // the note's own number, at its start
    Page,       // the page's number and the number of pages (a header's or footer's fields)
    Pages,
    Label,      // text in a box of its own `width`, as an EPUB's "☐" and "☑" of a task: `text`
};

struct Object {
    ObjectKind kind = ObjectKind::Picture;
    bool display = false;
    uint32_t textBegin = 0;    // Chunk::text, outside any paragraph
    uint32_t textEnd = 0;
    uint32_t media = kNone;    // Flow::media
    uint32_t id = 0;           // a note's
    float width = 0;           // 0: from the picture (its pixels at 96 to the inch), with `height`'s if that is given
    float height = 0;
    float percent = 0;         // over 0: the width is so many hundredths of the container's instead
    float drop = 0;            // how far below the baseline its bottom is
    float left = 0;            // room on its sides in a line; below 0 it reaches over what is beside it
    float right = 0;
};

struct Run {
    enum class Kind : uint8_t { Text, Tab, Break, Object };
    uint32_t begin = 0;        // Chunk::text; a tab is '\t', a line break '\n', an object U+FFFC
    uint32_t end = 0;
    uint16_t style = 0;        // Styles::chars
    Kind kind = Kind::Text;
    uint32_t object = kNone;   // Chunk::objects
    uint32_t link = kNone;     // Chunk::links
};

// Where a stretch of a paragraph's text comes from in the document's Markdown (rayomd's
// BuildDocxEntriesWithSource): text [begin, end) is the source's [source, sourceEnd), counted from the
// Markdown block's start (Flow::sources). `copied`: byte for byte, else one thing.
struct Piece {
    uint32_t begin = 0;
    uint32_t end = 0;
    uint32_t source = 0;
    uint32_t sourceEnd = 0;
    bool copied = false;
};

struct Paragraph {
    uint32_t textBegin = 0;    // Chunk::text
    uint32_t textEnd = 0;
    uint32_t runBegin = 0;     // Chunk::runs
    uint32_t runEnd = 0;
    uint32_t pieceBegin = 0;   // Chunk::pieces
    uint32_t pieceEnd = 0;
    uint16_t style = 0;        // Styles::paragraphs
    // A list item's: its list (Flow::lists of a DOCX, Chunk::lists of an EPUB) and level; kNone for
    // none. `item` marks the first paragraph of an item, which has the marker.
    uint32_t list = kNone;
    uint8_t listLevel = 0;
    bool item = false;
    bool task = false;         // a task item: its box is its first text, or a Label object
    bool sourced = false;      // source and sourceEnd are its content's place in the Markdown
    uint32_t source = 0;
    uint32_t sourceEnd = 0;
    uint32_t markup = 0;       // where its markup starts in the chunk's
};

struct Edge {
    float width = 0;           // 0: none
    Color color = 0;
    bool operator==(const Edge& o) const { return width == o.width && color == o.color; }
};
struct Sides {
    float top = 0, left = 0, bottom = 0, right = 0;
    bool operator==(const Sides& o) const { return top == o.top && left == o.left && bottom == o.bottom && right == o.right; }
};
struct Borders {
    Edge top, left, bottom, right;
    bool operator==(const Borders& o) const { return top == o.top && left == o.left && bottom == o.bottom && right == o.right; }
};

// Blocks with a border, a fill or a margin of their own: Word's paragraphs that share a border, a CSS box.
struct Box {
    Sides margin;
    Sides padding;             // between the border and the content
    Borders borders;
    Color fill = 0;
    Role role = Role::Body;    // Quote, Code: what its paragraphs are together
    uint8_t alert = 0;         // a GitHub alert's or callout's kind
    bool keepNext = false;
    bool keepTogether = false;
    bool foot = false;         // set at the bottom of its page's text area (a frame), the flow goes on without it
};

// `borders` are what is drawn where cells meet, decided already; neighbours may both name the edge
// between them.
struct Cell {
    uint32_t column = 0;
    uint32_t span = 1;         // columns
    bool merged = false;       // goes on the cell above it: draws nothing of its own
    uint32_t rows = 1;         // rows a merged cell covers
    Color fill = 0;
    Borders borders;
    Sides padding;
    uint8_t valign = 0;        // 0 top, 1 middle, 2 bottom
    // Of an automatic table: the least and the most its text's width may count for, 0 for as it is, and whether
    // words may be cut wherever the column ends.
    float least = 0;
    float most = 0;
    bool cuts = false;
};
struct Row {
    bool header = false;       // repeated on every page the table reaches
    bool whole = false;        // not split between pages
    float height = 0;          // at least
};
struct Table {
    std::vector<float> columns;   // their widths; for `automatic`, only their number counts
    float indent = 0;          // from the left, or where it runs from the right from there
    float before = 0;
    float after = 0;
    bool fromRight = false;    // its first column is at the right
    bool automatic = false;    // widths from the content (CSS), at most the container's
    Align align = Align::Left;
};

// The blocks of a chunk in document order, containers before their content: nodes [i + 1, end) are in
// node i.
struct Node {
    enum class Kind : uint8_t { Paragraph, Box, Table, Row, Cell, PageBreak };
    Kind kind = Kind::Paragraph;
    uint32_t index = 0;        // of its kind's array; none for a page break
    uint32_t end = 0;
};

struct Link {
    uint32_t begin = 0;        // Chunk::text, outside any paragraph: an address, or "#" and an anchor
    uint32_t end = 0;
};
struct Anchor {
    uint32_t begin = 0;        // its name: Chunk::text, outside any paragraph
    uint32_t end = 0;
    uint32_t paragraph = 0;    // Chunk::paragraphs, the one it stands at or before
};

inline constexpr uint16_t kMarkStyle = 0xFFFF;   // ListLevel::style: that of the paragraph's mark

// How the lists of a document count: a definition and level for each of the numbers paragraphs name.
struct ListLevel {
    bool ordered = false;
    int start = 1;
    std::string text;          // a bullet, or an ordered level's pattern: "%1." with "%N" for level N
    uint8_t format = 0;        // 0 decimal, 1 lower letters, 2 upper letters, 3 lower roman, 4 upper roman
    float indent = 0;          // the text's left edge, for information: paragraphs have it in their style
    uint16_t style = kMarkStyle;   // Styles::chars, its size the paragraph's
};
struct ListDefinition {
    uint32_t counter = 0;      // instances with the same counter go on from each other
    bool restart[9] = {};      // levels at which this instance starts over at their `start`
    std::vector<ListLevel> levels;
};

// Where a section of a DOCX ends: after node `node`, its w:sectPr at `markup` in the chunk's.
struct SectionEnd {
    uint32_t node = 0;
    uint32_t markup = 0;
};

struct Chunk {
    std::string text;
    std::vector<Node> nodes;
    std::vector<Paragraph> paragraphs;
    std::vector<Run> runs;
    std::vector<Object> objects;
    std::vector<Piece> pieces;
    std::vector<Box> boxes;
    std::vector<Table> tables;
    std::vector<Row> rows;
    std::vector<Cell> cells;
    std::vector<Link> links;
    std::vector<Anchor> anchors;
    std::vector<ListDefinition> lists;   // an EPUB's, whose markup numbers no lists
    std::vector<SectionEnd> sectionEnds;
    size_t markup = 0;         // bytes of the markup it was read from
    bool joins = false;        // its last block may join the next chunk's first (Word's bordered paragraphs)

    std::string_view Text(uint32_t begin, uint32_t end) const { return std::string_view(text).substr(begin, end - begin); }
    std::string_view Text(const Paragraph& p) const { return Text(p.textBegin, p.textEnd); }
};

// ---- the document -----------------------------------------------------------------------------------

// The size and margins of pages from chunk `chunk`'s block `node` on (a DOCX's sections).
struct Section {
    uint32_t chunk = 0;
    uint32_t node = 0;
    float width = 595;
    float height = 842;
    Sides margin{72, 72, 72, 72};
    float headerAt = 36;       // from the page's top edge
    float footerAt = 36;       // from its bottom edge
    uint32_t header = kNone;   // Flow::bands
    uint32_t footer = kNone;
    uint32_t firstHeader = kNone;   // of its first page, where `titlePage`
    uint32_t firstFooter = kNone;
    bool titlePage = false;
    bool continuous = false;   // starts on the page the section before ends on
    int restart = -1;          // its first page's number, when not the next one
};

// A top-level block of the Markdown and the part of the body's markup it became (of an EPUB: of the
// markup of chapter `sheet`).
struct Source {
    uint32_t sheet = 0;
    size_t source = 0;
    size_t sourceEnd = 0;
    size_t begin = 0;
    size_t end = 0;
};

struct Media {
    std::string name;
    std::shared_ptr<const std::string> bytes;
    std::shared_ptr<const std::string> svg;   // the vector picture `bytes` stands in for, when there is one
    uint64_t key = 0;                          // of its bytes and `turn`: equal for equal pictures
    // The EXIF orientation it is shown by, 1 to 8 (doc::PictureTurn): an EPUB's photos, as browsers and readers show
    // them. 1 in a DOCX, whose pictures Word shows as their files are.
    uint8_t turn = 1;
};

// A font an EPUB brings (@font-face), TrueType or OpenType.
struct EmbeddedFont {
    std::string family;
    bool bold = false;
    bool italic = false;
    std::shared_ptr<const std::string> bytes;
    uint64_t key = 0;
};

struct Flow {
    bool paged = false;        // pages of its sections (DOCX), else a sheet for each of `sheets` (EPUB)
    bool addedSpace = false;   // between two paragraphs of a DOCX the space after the first and before the second, not the larger
    std::string title;
    std::shared_ptr<const Styles> styles;
    std::vector<std::shared_ptr<const Chunk>> chunks;
    std::vector<size_t> chunkMarkup;           // where each chunk's markup starts in the body's (chapter's) part
    std::vector<Section> sections;             // at least one when paged
    std::vector<std::shared_ptr<const Chunk>> bands;   // headers and footers
    std::vector<uint32_t> sheets;              // the first chunk of each chapter
    std::vector<std::string> sheetParts;       // its part's name
    // By id (Object::id): a DOCX's endnotes from kEndnotes on, set after the text, as an EPUB's; its
    // footnotes below, set at the foot of their reference's page.
    std::unordered_map<uint32_t, std::shared_ptr<const Chunk>> notes;
    std::vector<ListDefinition> lists;         // by Paragraph::list, but where the chunk has its own
    std::vector<Media> media;
    std::vector<EmbeddedFont> fonts;
    std::vector<Source> sources;               // empty for an opened file
    std::unordered_map<uint32_t, Source> noteSources;
    Color background = 0xFFFFFFFFu;
};

} // namespace rgui::doc
