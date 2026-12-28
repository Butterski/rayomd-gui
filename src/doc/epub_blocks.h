// SPDX-License-Identifier: Apache-2.0
// The blocks of an EPUB's chapters, for epub_reader.cpp: the styles elements get, kept by their path from
// the root, and the builder that makes the chunks of one chapter's markup.
#pragma once

#include "doc/css.h"
#include "doc/flow.h"
#include "doc/package.h"
#include "doc/xml.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rgui::doc::epub {

// Where a link in `part` leads: an address outside the book as it is written, "#" and a place in the book
// ("<part>#<id>", or "<part>" for its start), or nothing.
std::string LinkTarget(std::string_view part, std::string_view href);
// `text` with its character references decoded, HTML's names too, and white space at its ends off.
std::string DecodedValue(std::string_view text);
// The number an attribute gives, 0 for none: "300", "300px" (pixels), "50%" (`percent` set).
float AttributeLength(std::string_view text, bool& percent);
bool HasToken(std::string_view list, std::string_view word);

// The styles of a document's flows: each once, their numbers for good.
class StyleTable {
public:
    StyleTable();
    uint16_t Char(const CharStyle& style);
    uint16_t Paragraph(const ParagraphStyle& style);
    uint16_t Family(std::string_view list);
    const ParagraphStyle& ParagraphAt(uint16_t index) const { return styles_->paragraphs[index]; }
    // For a Flow: the same object as long as no style was added.
    std::shared_ptr<const Styles> Snapshot() {
        shared_ = true;
        return styles_;
    }
    // Whether the numbers run out: styles past them were given number 0 (`Overflowed`).
    bool NearlyFull() const;
    bool Overflowed() const { return overflowed_; }

private:
    Styles& Edit();
    std::shared_ptr<Styles> styles_;
    bool shared_ = false;
    bool overflowed_ = false;
    std::unordered_map<uint64_t, uint16_t> chars_;        // by hash, the next free number up for another style of the same
    std::unordered_map<uint64_t, uint16_t> paragraphs_;
    std::unordered_map<std::string, uint16_t> families_;
};

// The pictures of a document's flows by their parts' names, their numbers for good.
class MediaTable {
public:
    uint32_t Part(const std::string& name);
    // An inline <svg>, a picture of its own.
    uint32_t Inline(std::string_view markup);
    // Takes the parts' bytes as `package` has them; those that did not change stay the same strings.
    void Refresh(Package& package);
    const std::vector<Media>& All() const { return media_; }

private:
    uint32_t Add(std::string name);
    std::vector<Media> media_;
    std::vector<bool> inline_;
    std::unordered_map<std::string, uint32_t> index_;
};

// The attributes of a start tag the reader knows, as written; null views for those not there.
struct Attributes {
    std::string_view tag;        // the element's qualified name
    std::string_view local;
    std::string_view classes, style, id, type, role, href, src, alt, label, width, height, start, value, colspan, rowspan, display;
    bool hidden = false;
    size_t hintCount = 0;
};
struct Element : Attributes {
    // Presentational attributes, which the style depends on: the first `hintCount`.
    enum class Hint : char { Align = 1, Valign, Bgcolor, Border, Cellpadding, Color, Dir, Face, Size, Type, Width, Height, Text };
    struct Given {
        Hint hint;
        std::string_view value;
    };
    Given hints[8];

    void Read(const XmlReader& reader);
};

// What an element is to the block builder.
enum class Kind : uint8_t {
    Skip, Inline, Block, Page, List, Item, Table, TableGroup, TableHeader, TableRow, TableCell, Picture, Svg, Math,
    Break, Rule,
};

// An element's place in the document as far as styles see it: its names, classes and style attribute under
// those of its ancestors, and what its sheets ask of the element before it. Elements that agree in all of them share one node, so a style is computed once,
// and one pointer tells all there is to know of the elements open at a place.
struct StyleNode {
    const StyleNode* parent = nullptr;
    uint64_t hash = 0;
    std::string key;             // what sets it apart from its siblings: the tag first
    std::string tag;             // qualified, as written
    std::string name, id, classes, type, hints;   // what `element` views
    CssElement element;
    CssStyle style;
    Kind kind = Kind::Inline;
    bool block = false;
    // A box of its own for sure (a border, a fill, padding), or one when it has several blocks (margins).
    bool hard = false;
    bool soft = false;
    Role role = Role::Body;      // its paragraphs'
    Role boxRole = Role::Body;
    uint8_t level = 0;
    uint8_t alert = 0;
    Align align = Align::Left;
    bool preserve = false;
    bool pre = false;            // in a <pre>
    bool displayMath = false;    // RayoMD's p.math and span.md
    bool formula = false;        // RayoMD's svg.mi, before 6.1 img.mi
    bool code = false;
    bool mark = false;
    int8_t script = 0;
    uint64_t following = 0;      // CssElement::after of the element after it
    Color fill = 0;              // behind its text: an inline background's
    uint16_t chars = 0;
    // A list's or an item's padding where its lines start, an indent instead of a box's padding.
    float listLeft = 0;
    float listRight = 0;
    std::string cellHints;       // what a table's attributes say of its cells

    // The paragraph style last made for it: most of an element's paragraphs have the same.
    struct Made {
        bool valid = false;
        bool margins = false;
        float left = 0, right = 0;
        uint16_t style = 0;
    };
    mutable Made made;
};

// The style sheets of a chapter and the styles they gave so far.
class ChapterStyles {
public:
    // One <link> or <style>: the part it is from (the chapter's for a <style>) and its text.
    struct Source {
        std::string part;
        std::shared_ptr<const std::string> text;
    };

    // `width`: what percentages count from, in points.
    ChapterStyles(std::vector<Source> sources, StyleTable& table);

    // Whether these are the sheets `sources` make; takes over their strings if so.
    bool Same(const std::vector<Source>& sources);
    const StyleNode* Root() const { return &root_; }
    // The node of `element` in `parent`, `after` its CssElement::after. One past kMaxNodes is made in `spare` and not kept.
    const StyleNode* Child(const StyleNode* parent, const Element& element, uint64_t after, std::unique_ptr<StyleNode>& spare);
    // The bits of CssElement::after that tell elements apart.
    uint64_t Asked() const { return asked_; }
    bool Kept(const StyleNode* node) const { return node->hash != 0; }
    // Whether another reading might pass the limits here: better a new object for it.
    bool NearlyFull() const { return nodes_.size() > kMaxNodes / 4 * 3 || work_ > kMaxWork / 2; }
    // The time matching selectors took so far, StyleSheet::Resolve's `work`; past kMaxWork the sheets count
    // no more.
    static constexpr size_t kMaxWork = size_t(1) << 25;
    bool Exhausted() const { return work_ > kMaxWork; }
    size_t Bytes() const { return bytes_; }

    struct Font {
        FontFace face;
        std::string part;        // the sheet's
    };
    const std::vector<Font>& Fonts() const { return fonts_; }

    static constexpr float kRootSize = 12;
    static constexpr float kWidth = 480;

private:
    static constexpr size_t kMaxNodes = size_t(1) << 15;
    void Make(StyleNode& node, const StyleNode* parent, const Element& element, uint64_t after, bool idCounts);
    void Grow();

    std::vector<Source> sources_;
    StyleTable& table_;
    StyleSheet sheet_;
    uint64_t asked_ = 0;         // Asked()
    std::vector<Font> fonts_;
    size_t bytes_ = 0;
    size_t work_ = 0;
    StyleNode root_;
    std::deque<StyleNode> nodes_;
    std::vector<StyleNode*> slots_;   // open addressing by hash
    std::string key_;
};

// Where a chunk's markup starts, and what the reader knew there: enough to go on from it.
struct ChunkStart {
    size_t at = 0;
    size_t tagEnd = 0;                 // the end of the start tag there, which made the reader cut
    const StyleNode* state = nullptr;  // the innermost open element; nullptr when it was not kept
    uint64_t after = CssElement::kFirst;   // CssElement::after of the element there
};

// A chapter as it was read.
struct Chapter {
    std::string part;
    std::shared_ptr<const std::string> bytes;
    std::shared_ptr<ChapterStyles> styles;
    std::vector<ChunkStart> starts;
    std::vector<std::shared_ptr<const Chunk>> chunks;
};

// The notes of a book: which elements are notes that something refers to, and their numbers.
struct Notes {
    struct Note {
        bool note = false;             // the element is one, and
        bool referred = false;         // a reference names it
        std::string label;             // the first reference's text
        uint32_t id = 0;
        // Its element, once the chapter it is in was read.
        Chapter* chapter = nullptr;
        size_t at = 0;
        const StyleNode* parent = nullptr;
        uint64_t after = CssElement::kFirst;
    };
    std::unordered_map<std::string, Note> byName;   // "<part>#<id>"
    std::unordered_set<std::string> references;     // the ids of references, which notes link back to
    std::vector<Note*> order;                       // by id, from 1
    std::vector<Note*> taken;                       // out of the text, in its order

    // Adds the notes and references of a chapter.
    void Scan(const std::string& part, std::string_view xhtml);
    Note* Find(const std::string& name) {
        const auto found = byName.find(name);
        return found != byName.end() && found->second.note && found->second.referred ? &found->second : nullptr;
    }
    void Number(Note& note) {
        if (note.id != 0) return;
        order.push_back(&note);
        note.id = static_cast<uint32_t>(order.size());
    }
};

// Text written piece by piece without filling the room first.
class TextBuffer {
public:
    // Room for `size` more bytes at the end.
    char* Room(size_t size) {
        if (capacity_ - size_ < size) Grow(size);
        return data_.get() + size_;
    }
    void Take(size_t size) { size_ += size; }
    void Append(std::string_view text);
    void Cut(size_t size) { size_ = size; }
    size_t Size() const { return size_; }
    char At(size_t at) const { return data_[at]; }
    std::string_view View() const { return {data_.get(), size_}; }

private:
    void Grow(size_t size);
    std::unique_ptr<char[]> data_;
    size_t size_ = 0;
    size_t capacity_ = 0;
};

// Makes the chunks of chapters, one after the other; its buffers stay for the next.
class BlockBuilder {
public:
    // Nodes, paragraphs, runs and what counts like them in one flow, at most.
    static constexpr size_t kMaxUnits = size_t(64) << 20;
    static constexpr uint32_t kMaxColumns = 63;

    BlockBuilder(StyleTable& styles, MediaTable& media) : styles_(styles), media_(media) {}

    // Reads `chapter`, whose content starts at `at`, inside the elements `state` tells. With `old`, an earlier
    // reading of the same part with the same styles, takes over its chunks before and after what changed.
    // False when `cancel` was set.
    bool Read(Chapter& chapter, size_t at, const StyleNode* state, const Chapter* old, size_t chunkMarkup,
              const std::atomic<bool>* cancel);
    // With notes: the references to them become marks, and their elements stay out of the text.
    // `numbers`: whether the references met count for the notes' order.
    void SetNotes(Notes* notes, bool numbers) {
        notes_ = notes;
        numbers_ = numbers;
    }
    // The blocks of a note, without the way back to its reference and its number.
    std::shared_ptr<const Chunk> ReadNote(const Notes::Note& note, const std::atomic<bool>* cancel);
    // What a chunk counts towards kMaxUnits.
    static size_t Units(const Chunk& chunk);

private:
    struct Frame {
        const StyleNode* node = nullptr;
        Kind kind = Kind::Inline;       // what it acts as here, not always its node's
        uint32_t block = 0;             // the innermost block at or above it
        uint32_t link = kNone;
        uint32_t list = kNone;          // the item it is in
        uint8_t level = 0;
        bool transparent = false;       // a block that leaves no trace: chunks may be cut inside it
        bool soft = false;
        bool hard = false;
        bool lostNote = false;          // a note was taken out of it
        bool used = false;              // it had content
        uint32_t box = kNone;           // its Box node
        uint32_t paragraph = kNone;     // a soft one's first paragraph node, which has its margins
        float left = 0, right = 0;      // where it is in the innermost box or cell
        float inLeft = 0, inRight = 0;  // where its content is
        size_t tag = 0;
        uint32_t nodes = 0;             // the chunk's where it started
        size_t text = 0;                // the chunk's text there
        const char* closer = nullptr;   // text its end adds
        uint64_t after = CssElement::kFirst;   // CssElement::after of the next element in it
        // The last element in it, when it was one block, and its node.
        const StyleNode* last = nullptr;
        uint32_t lastNode = 0;
    };
    struct OpenList {
        uint32_t definition = kNone;
        uint32_t counter = 0;
        uint8_t level = 0;
        bool hasStart = false;
        int start = 1;
        ListStyle style = ListStyle::None;
    };
    struct OpenTable {
        struct Cover {                  // a cell from a row above that reaches down here
            uint32_t rows = 0;          // still to come
            uint32_t cell = kNone;
            Edge right;                 // its own, before neighbours took it
        };
        struct InRow {
            uint32_t cell = 0;
            uint32_t node = 0;
            uint32_t column = 0;
            uint32_t span = 1;
            uint32_t origin = kNone;    // a merged cell's
            Edge right;
        };
        const StyleNode* node = nullptr;
        const StyleNode* group = nullptr;
        const StyleNode* row = nullptr;
        uint32_t frame = 0;
        uint32_t table = kNone;         // chunk tables; kNone before its first row
        uint32_t tableNode = kNone;
        uint32_t boxNode = kNone;
        uint32_t rowNode = kNone;
        uint32_t cellNode = kNone;
        uint32_t columns = 0;
        uint32_t column = 0;            // the next free one
        size_t merged = 0;              // merged cells it may still make
        bool real = false;              // the row has a cell of its own
        bool firstRow = true;
        Cover cover[kMaxColumns];
        uint32_t above[kMaxColumns] = {};
        InRow cells[kMaxColumns];
        uint32_t cellCount = 0;
        std::vector<uint32_t> rowEnds;  // the last cell of each row, when the table has a right border
    };

    // The scratch of the chunk being made.
    struct Scratch {
        TextBuffer text;
        std::string side;               // names, addresses and alternative texts, put after `text`
        std::vector<Node> nodes;
        std::vector<Paragraph> paragraphs;
        std::vector<Run> runs;
        std::vector<Object> objects;
        std::vector<Box> boxes;
        std::vector<Table> tables;
        std::vector<Row> rows;
        std::vector<Cell> cells;
        std::vector<Link> links;
        std::vector<Anchor> anchors;
        std::vector<ListDefinition> lists;
        uint32_t counters = 0;
        void Clear();
    };

    void Open(size_t at, const StyleNode* state, uint64_t after);
    bool ReadTokens();
    void Start();
    void End();
    void MaybeCut(uint64_t after);
    std::shared_ptr<const Chunk> Finish(size_t end);
    void CutChunk(size_t at, size_t tagEnd, const StyleNode* state, uint64_t after);

    Frame& Block() { return frames_[frames_.back().block]; }
    void Push(const StyleNode* node, Kind kind);
    void StartBlock(const StyleNode* node, Kind kind);
    void EndBlock();
    void PopFrame();
    void SettleLast(Frame& frame);
    void EndBox(Frame& frame);
    void PrepareChild();
    void WrapInBox(Frame& frame);
    uint32_t AddBox(const StyleNode* node, const Frame& frame);
    uint32_t AddNode(Node::Kind kind, size_t index);
    void AddRule(const StyleNode* node);

    void OpenParagraph();
    void CloseParagraph();
    uint16_t ParagraphStyleOf(const StyleNode* node, float left, float right, bool margins);
    void TrimSpace();
    void Text(std::string_view text, bool references);
    void Collapsed(std::string_view text, bool references);
    void Preserved(std::string_view text, bool references);
    void AddRun(Run::Kind kind, size_t begin, size_t end, uint32_t object = kNone);
    void AddBreak();
    void AddObject(Object object);

    void StartItem(const StyleNode* node);
    void FlushItem();

    OpenTable& TableNow() { return *tables_[tableDepth_ - 1]; }
    void StartTable(const StyleNode* node);
    void EndTable();
    void ShowTable(OpenTable& table);
    void StartRow(OpenTable& table, const StyleNode* node);
    void EndRow(OpenTable& table);
    void StartCell(OpenTable& table, const StyleNode* node, uint32_t span, uint32_t rows);
    void EndCell(OpenTable& table);
    void Covered(OpenTable& table, bool rest);
    void ShareEdges(OpenTable& table);
    uint32_t AddCell(OpenTable& table, uint32_t column, uint32_t span, uint32_t origin);

    void AddPicture(const StyleNode* node);
    void AddSvg(const StyleNode* node);
    void AddMath(const StyleNode* node);
    void AddFormula(std::string_view tex);
    void BoxText();
    void ShowPicture(const StyleNode* node, uint32_t media, std::string_view alt, std::string_view width,
                     std::string_view height);

    void AddAnchor(std::string_view id);
    uint32_t AddLink(std::string_view href);
    std::pair<uint32_t, uint32_t> Side(std::string_view text);
    bool TakeNote(uint64_t after);
    bool TakeReference();
    bool IsWayBack();
    void StripNumber(const std::string& label);

    StyleTable& styles_;
    MediaTable& media_;
    Notes* notes_ = nullptr;
    bool numbers_ = false;
    const std::atomic<bool>* cancel_ = nullptr;

    // The chapter being read.
    Chapter* chapter_ = nullptr;
    ChapterStyles* sheets_ = nullptr;
    std::string_view xhtml_;
    XmlReader reader_{std::string_view()};
    Element element_;
    std::vector<Frame> frames_;
    std::vector<std::unique_ptr<StyleNode>> spares_;   // by depth
    std::vector<OpenList> lists_;
    std::vector<std::unique_ptr<OpenTable>> tables_;
    size_t tableDepth_ = 0;
    size_t opaque_ = 0;                 // open elements that are not transparent
    bool itemPending_ = false;          // the innermost item has not shown its marker
    size_t chunkAt_ = 0;
    size_t chunkMarkup_ = 0;
    bool inNote_ = false;
    size_t noteAt_ = 0;                 // the note element being read
    bool wayBack_ = false;              // a link back stood before the note's text
    bool formula_ = false;              // the last picture was one of RayoMD's formulas
    bool ended_ = false;                // nothing more of the chapter is wanted

    // The paragraph being made.
    bool open_ = false;
    bool atSpace_ = false;              // a space here would be one too many
    Paragraph paragraph_;

    // An earlier reading: where its chunks that are left start, once shifted.
    const Chapter* old_ = nullptr;
    size_t tail_ = 0;                   // the next of its chunks that may be taken over
    size_t shift_ = 0;                  // new minus old place, modulo 2^64
    size_t changedEnd_ = 0;

    Scratch out_;
};

} // namespace rgui::doc::epub
