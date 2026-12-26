// SPDX-License-Identifier: Apache-2.0
// Chunks into lines: the part of the layout that depends on a chunk, the width it is set in and little
// else, so that its results are kept from build to build (layout.h). Private to the doc module.
#pragma once

#include "doc/direction.h"
#include "doc/fonts.h"
#include "doc/layout.h"
#include "doc/math.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace rgui::doc {

// What the numbers in a chunk are, as far as its lines depend on them.
struct ChunkNumbers {
    const std::unordered_map<uint32_t, uint32_t>* notes = nullptr;   // by id
    uint32_t note = 0;                  // the number of the note the chunk is, 0 for none
    int page = 0;                       // of a band
    int pages = 0;
    std::vector<float> pushes;          // by list item: how much its marker moves the text beside it; empty: none does
};

// The styles of a flow with their faces: what every thread composing its chunks reads.
class ComposeStyles {
public:
    struct Font {
        const Typeface* face = nullptr;
        uint16_t index = 0;             // faces
        float size = 0;                 // as drawn, a script's own
        float rise = 0;
        float ascent = 0;               // of a line, as the flow's format has it
        float descent = 0;
    };

    explicit ComposeStyles(FontLibrary& library) : library_(library) {}
    // Takes the flow's styles; those it had before keep their fonts.
    void Take(const Flow& flow);
    const Font& Of(uint16_t style) const { return fonts_[style < fonts_.size() ? style : 0]; }
    const std::vector<const Typeface*>& Faces() const { return faces_; }

private:
    FontLibrary& library_;
    std::vector<Font> fonts_;           // by Styles::chars
    std::vector<const Typeface*> faces_;
    std::unordered_map<const Typeface*, uint16_t> faceIndex_;
};

// One thread's composing: its buffers kept from chunk to chunk.
class Composer {
public:
    Composer(const ComposeStyles& styles, FormulaCache& formulas) : styles_(styles), formulas_(formulas) {}
    // Whose emoji are pictures (FontLibrary::EmojiAdvance) in what is composed from now on; nullptr, as at first: none.
    void SetEmoji(FontLibrary* fonts) { emoji_ = fonts; }

    // Lays `chunk` out in `width`; pictures are at most `maxHeight` high.
    std::shared_ptr<ChunkLayout> Compose(const Flow& flow, const std::shared_ptr<const Chunk>& chunk, float width, float maxHeight,
                                         const ChunkNumbers& numbers);

private:
    // A word and the spaces after it, or a tab, a line break or an object.
    struct Segment {
        enum class Kind : uint8_t { Text, Tab, Break, Object, Display };
        uint32_t begin = 0;
        uint32_t end = 0;               // without the spaces
        uint32_t next = 0;              // with them
        uint32_t run = 0;
        float width = 0;                // without the spaces
        float spaces = 0;
        uint32_t spaceCount = 0;
        Kind kind = Kind::Text;
        bool breakAfter = false;
        bool kept = false;              // a line may end after it only where its CharStyle::keep cannot be had
        float ascent = 0;               // an object's
        float descent = 0;
    };
    // What a line holds of a segment.
    struct Piece {
        uint32_t begin = 0;
        uint32_t end = 0;
        uint32_t run = 0;
        float x = 0;
        float width = 0;                // its spaces included
        uint32_t spaceCount = 0;
        Segment::Kind kind = Segment::Kind::Text;
        float ascent = 0;
        float descent = 0;
        uint8_t level = 0;              // odd: from the right
    };
    // Sets the blocks of a cell, or of a page in one, under each other.
    friend class Stacker;

    void ComposeBlocks(uint32_t begin, uint32_t end, float x, float width, std::vector<Item>& items);
    void ComposeParagraph(uint32_t index, float x, float width, Item& item);
    void ComposeRows(uint32_t node, float x, float width, std::vector<Item>& items);
    float ComposeCell(uint32_t node, float x, float width, uint32_t& lineBegin, uint32_t& rectBegin);
    void ColumnWidths(uint32_t node, float width, std::vector<float>& columns);
    void ContentWidths(uint32_t begin, uint32_t end, float& least, float& most);

    void Measure(const Paragraph& paragraph, float width);
    void MeasureText(uint32_t run, const ComposeStyles::Font& font, uint32_t end);
    // Notes the emoji at `at` of a run that ends at `end` (ChunkLayout::emoji); nullptr for other text, and for one without a picture.
    const PlacedEmoji* TakeEmoji(uint32_t at, uint32_t end);
    void MeasureObject(uint32_t run, const ComposeStyles::Font& font, float width);
    float AdvanceAt(const ComposeStyles::Font& font, uint32_t at, size_t& length) const;
    void Order(float start, bool last);
    static bool Follows(const Span& span, const Piece& piece);
    void EndLine(const Paragraph& paragraph, const ParagraphStyle& style, float left, float right, float start, bool last, float& y);

    const ComposeStyles& styles_;
    FormulaCache& formulas_;
    FontLibrary* emoji_ = nullptr;
    const Flow* flow_ = nullptr;
    const Chunk* c_ = nullptr;
    const ChunkNumbers* numbers_ = nullptr;
    ChunkLayout* out_ = nullptr;
    float maxHeight_ = 0;
    std::vector<Segment> segments_;
    std::vector<Piece> pieces_;
    uint32_t lineStart_ = 0;            // where the line being filled starts in the text
    // Of the paragraph, where something in it runs from the right.
    bool mixed_ = false;
    bool anyFromRight_ = false;         // in the chunk
    Direction direction_;
    std::vector<uint8_t> levels_;
    std::vector<uint32_t> order_;
    std::vector<Piece> ordered_;
};

// The space between blocks set under each other in one column, and the boxes around them: the larger of
// the space after one and before the next, or both where a DOCX asks for that.
class Stacker {
public:
    // `paged`: as Word, else as CSS.
    explicit Stacker(const Flow& flow) : paged_(flow.paged), added_(flow.addedSpace) {}

    float y = 0;                        // where the last block ended

    // The space above a block with `before`, that below the last one included.
    float Gap(float before) const { return added_ ? gap_ + before : Collapsed(gap_, before); }
    // Goes to the top of a block that comes `gap` below the last.
    void Start(float gap) {
        y += gap;
        gap_ = 0;
        for (size_t i = opened_; i < boxes.size(); i++) boxes[i].top = y;
        opened_ = boxes.size();
    }
    void End(float height, float after) {
        y += height;
        gap_ = after;
    }
    // A box around the blocks to come; `before` is what its first block has above it. Word sets that and the
    // box's own padding outside and inside its border, CSS collapses margins as far as borders let it.
    struct Open {
        uint32_t part = 0;
        uint32_t box = 0;               // ChunkLayout::boxes
        float top = 0;
        size_t rects = 0;               // how many there were: what it draws lies under those of the boxes in it
    };
    void Enter(const Box& box, Open open, float before);
    // Ends the innermost box; its bottom is `y` then, until Pop takes it off `boxes`.
    void Leave(const Box& box);
    void Pop() {
        boxes.pop_back();
        if (opened_ > boxes.size()) opened_ = boxes.size();
    }
    // The space the first block of a box is to have above it: none where Enter took it already.
    float Before(float before) {
        const float left = taken_ ? 0 : before;
        taken_ = false;
        return left;
    }
    // A page ends: the space below the last block goes with it.
    void Drop() { gap_ = 0; }
    void Owe(float gap) { gap_ = gap; }
    bool Settled() const { return opened_ == boxes.size(); }

    std::vector<Open> boxes;

private:
    static float Collapsed(float a, float b) {
        if (a >= 0 && b >= 0) return a > b ? a : b;
        if (a < 0 && b < 0) return a < b ? a : b;
        return a + b;
    }

    bool paged_;
    bool added_;
    float gap_ = 0;
    size_t opened_ = 0;                 // boxes whose top is known
    bool taken_ = false;
};

// Adds the fill and borders of a box from `top` to `bottom`, its border's outer edges, as rects[at] and on.
void AddBox(std::vector<Rect>& rects, size_t at, const Box& box, const PlacedBox& placed, float top, float bottom);

} // namespace rgui::doc
