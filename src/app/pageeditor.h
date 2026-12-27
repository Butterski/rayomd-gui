// SPDX-License-Identifier: Apache-2.0
// Editing a document on its DOCX page. The Markdown in the text editor stays the only document: the page
// shows the editor's caret and selection, and every edit made on it is an edit of the Markdown through the
// editor, in its one undo history, as small as it can be: what is typed is what shows, a character that
// Markdown would read as syntax gets a backslash; Enter, Backspace and Delete split and join paragraphs,
// items, quotes and code lines; styles are set as the fewest delimiters that say them.
//
// A reference ("fig. 1", written "@fig:rig") is one thing to delete, copy and move, and text beside it stays beside it.
// The words of a caption are edited where they are written, in the figure's brackets, a paragraph or a fence; its
// "Figure 1: " is made by the engine and never gets into the Markdown.
//
// Where the caret is on the page, and what a key means there, is told by a PageMap of the pages shown. Text
// typed where the page is plain goes in at once, however long the next build takes; what needs a map of
// the text as it is now waits for it, in order.
#pragma once

#include "app/pagemarkdown.h"
#include "doc/markdown.h"
#include "doc/pagemap.h"
#include "ui/markdownedit.h"
#include "ui/texteditor.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace rgui {

class PageEditor {
public:
    using Style = pagemarkdown::Style;
    enum class Block : uint8_t { Body, Heading1, Heading2, Heading3, Heading4, Heading5, Heading6, Quote, Code, Bullets, Numbers, Tasks };
    // What the toolbar shows of the text at the caret, or of all the selected text.
    struct State {
        bool editable = false;
        bool styled = false;        // styles and links show there
        bool styles[5] = {};        // by Style
        bool link = false;
        Block block = Block::Body;
    };

    explicit PageEditor(ui::TextEditor& editor) : editor_(editor) {}

    // Obsidian's dialect: == and [[ are syntax too.
    void SetObsidian(bool on) { obsidian_ = on; }
    // The pages shown: a map of the editor's text at `revision`; nullptr for none.
    void SetMap(std::shared_ptr<const doc::PageMap> map, uint64_t revision);
    const std::shared_ptr<const doc::PageMap>& Map() const { return map_; }
    // Whether the map is of the text as it is now.
    bool Current() const { return map_ && revision_ == editor_.Revision(); }
    // What the text to be built needs at the caret so that the page has a place for it: an empty paragraph
    // or list item is no text of a Markdown document. ZERO WIDTH SPACE, which the page does not show.
    static constexpr std::string_view kGhost = pagemarkdown::kGhost;
    doc::Ghost GhostOf() const;

    // ---- the caret and the selection, on the page ----
    // Takes over what changed in the editor; does what waited for a map. Each frame, before the events.
    void Sync(ui::Context* ctx);
    // Invalid when the caret has no place on the page.
    doc::TextPosition Caret() const { return caret_; }
    // False without one.
    bool Selection(doc::TextPosition& begin, doc::TextPosition& end) const;
    // Counts the moves the user made on the page (not those of the editor's own caret).
    uint64_t Moves() const { return moves_; }

    // ---- input ----
    // A key press; false for one the page does not use. `view`: the pane's height in points, for Page Up
    // and Page Down.
    bool Key(rgui::Key key, uint8_t mods, ui::Context* ctx, float view);
    void Type(std::string_view text);
    void Paste(std::string text);
    // The pointer went down on `p`, or moved there with the button held.
    void Press(const doc::TextPosition& p, int clicks, bool extend);
    void Drag(const doc::TextPosition& p);

    void Toggle(Style style);
    void Set(Block block);
    // The link around the caret or at the selection: its target, empty for none; and setting it (empty
    // removes it). Without a selection the text of a new link is its target.
    std::string LinkTarget() const;
    void SetLink(std::string_view target);
    // Ticks the task whose box is at `p`; false when there is none.
    bool ToggleTask(const doc::TextPosition& p);
    State StateAt() const;
    // The next cell of the table the caret is in (the one before for -1); past the last one a new row.
    bool MoveCell(int by);

private:
    // Where the words of a caption are written, which decides what they may hold: "![words](file){#fig:x}", the paragraph
    // ": words {#tbl:x}", or ```{#lst:x caption="words"}.
    enum class Caption : uint8_t { None, Figure, Line, Fence };
    using Position = doc::TextPosition;
    using Replacement = ui::TextEditor::Replacement;
    struct Event {
        enum class Kind : uint8_t { Key, Text, Paste, Style, Block, Link };
        Kind kind = Kind::Key;
        rgui::Key key = rgui::Key::None;
        uint8_t mods = 0;
        float view = 0;
        std::string text;
        Style style = Style::Bold;
        Block block = Block::Body;
    };
    // A paragraph of the page and its place in the Markdown.
    struct Paragraph {
        Position at;                // its start on the page
        uint32_t textEnd = 0;
        size_t begin = 0;           // its content
        size_t end = 0;
        size_t lineStart = 0;       // of the line `begin` is on
        std::string prefix;         // the line up to `begin`: quotes, indentation, markers
        const doc::ParagraphStyle* style = nullptr;
        bool cell = false;
        bool code = false;
        bool styled = false;        // shows styles and links: not code, nor a heading, whose text is all alike
        bool item = false;          // has a list marker or a task box
        bool empty = false;         // shows nothing
        bool whole = false;         // a rule, a picture or a formula that is a block: text goes beside it
        bool named = false;         // such a picture or formula with a name: it stays a block, or it would lose that
        // Such a formula leaves the sentence it stands in in pieces, each a paragraph of the page: whether others are
        // on its first line before it, on its last one behind it.
        bool led = false;
        bool followed = false;
        Caption caption = Caption::None;
        std::string label;          // a heading's " {#sec:method}" behind its content

        doc::InlinePlace Place() const {
            return cell ? doc::InlinePlace::Cell : style->role == doc::Role::Heading ? doc::InlinePlace::Heading
                 : caption != Caption::None ? doc::InlinePlace::Within : doc::InlinePlace::Line;
        }
        Position End() const { return {at.part, at.paragraph, textEnd}; }
    };

    // [begin, end) of the Markdown written anew as `text`, in the document then: where the text put in begins and ends.
    struct Rewrite {
        size_t begin = 0;
        size_t end = 0;
        std::string text;
        size_t first = 0;
        size_t last = 0;
    };
    // What the steps of one edit share, each defined beside them.
    struct Erasure;
    struct Split;
    struct Typing;
    struct Placing;
    struct Gaps;
    struct Recast;
    struct Selected;
    struct Renewal;
    struct Pasted;
    // The Markdown for text typed: in place of `back` bytes before the caret, which goes `behind` bytes further than it. Empty
    // when nothing is left to put there.
    struct Typed {
        std::string markdown;
        size_t back = 0;
        size_t behind = 0;
    };

    // ---- the page, places on it and moves (pageeditor.cpp) ----
    void Do(Event event, ui::Context* ctx);
    void DoKey(const Event& event, ui::Context* ctx);
    void Step(const Event& event);
    void MoveOn(bool forward, bool word, bool extend);
    void MoveLines(int lines, bool extend);
    Position Beyond(const Position& p, bool forward, bool word) const;
    void Settle();
    bool Waiting(Event event);      // puts it in the queue when it cannot be done now
    void Again(std::string text, Event::Kind kind);
    void Take();                    // the caret, the selection and what is around them from the editor and the map
    void MoveTo(Position to, bool extend, float x = -1);
    uint32_t FirstAt(const Position& p) const;
    bool SourceBetween(const Position& from, const Position& to, size_t& begin, size_t& end) const;
    bool Placeless(size_t at) const;
    bool LosesSpace(size_t at) const;
    bool HidesBlank(std::string_view after) const;
    bool BetweenBlanks(size_t at) const;
    bool BehindBreak(size_t at) const;
    bool EndsCode(size_t at) const;
    bool StandsAlone(size_t start, size_t end, std::string_view line) const;
    bool FormulaBeside(const Paragraph& p, bool below) const;
    bool Find(const Position& p, Paragraph& out) const;
    bool FindCaption(const Position& p, Paragraph& out) const;
    bool FindThing(Paragraph& out) const;
    bool AloneAsThing(const Paragraph& p) const;
    // What stands before and behind `p` in the sentence it is a piece of.
    void Beside(const Paragraph& p, std::string& before, std::string& after) const;
    Position ParagraphStart(const Position& p) const;
    bool NextParagraph(const Position& p, Position& next) const;
    bool PreviousParagraph(const Position& p, Position& previous) const;
    bool NextUpTo(Position& at, const Position& end) const;
    static bool OneParagraph(const Position& a, const Position& b) { return a.part == b.part && a.paragraph == b.paragraph; }
    Position FirstPlace() const;
    Position LastPlace() const;
    bool BelowItem(const Paragraph& p) const;
    bool InItem(const Paragraph& p) const { return p.item || BelowItem(p); }

    // ---- typing (pageeditor_typing.cpp) ----
    bool TypeOn(std::string_view text, size_t at);
    bool TypeSpace(std::string_view text, size_t at);
    void PassedMarks(const std::string& before, const std::string& after, size_t& opening, size_t& closing) const;
    void PutTyped(std::string_view text, size_t at, const Paragraph& p, bool found);
    void TypeNow(std::string_view text);
    bool AtFence(const Paragraph& p, size_t& mark) const;
    size_t WidenFence(const Paragraph& p, std::string_view content, std::vector<Replacement>& edits) const;
    std::string CodeInside(const Paragraph& p) const;
    void PutCode(const Paragraph& p, size_t begin, size_t end, std::string_view code);
    bool OpenCode(const Paragraph& p);
    bool InNoteName(size_t at) const;
    bool AtThing(size_t at) const;
    void PutApart(const std::string& own);
    void TypeBeside(const Paragraph& p, std::string_view line);
    bool TypeStyled(const Paragraph& p, std::string_view text);
    bool GoesOn(size_t lineStart) const;
    bool BesideCode(const Paragraph& p) const;
    bool AutoBlock(size_t at, const Paragraph& p, bool known);
    bool WriteTyped(size_t at, std::string_view text, const Paragraph& p, bool found, Typed& out);
    std::string Fitted(size_t at, std::string_view text) const;
    void Surround(Typing& t) const;
    bool Shows(const Typing& t, const std::string& head, const std::string& piece) const;
    size_t Past(const Typing& t, const std::string& piece) const;
    // Each a way to write it, false where it does not show the text.
    bool WriteDialect(const Typing& t, Typed& out) const;
    bool WriteAsTyped(const Typing& t, Typed& out) const;
    bool WriteEscaped(const Typing& t, Typed& out) const;
    bool WriteAtReference(const Typing& t, Typed& out);
    bool WriteOpening(const Typing& t, Typed& out) const;
    void WriteAnew(const Typing& t, Typed& out);
    doc::InlineSpan LikeBefore(const Paragraph& p, std::string_view text) const;

    // ---- Enter, and splitting a paragraph (pageeditor_enter.cpp) ----
    void EnterInCode(const Paragraph& p);
    void LeaveCode(const Paragraph& p, const Paragraph& above);
    void EnterInItem(const Paragraph& p, const ui::markdown::LinePrefix& prefix);
    std::vector<Replacement> NumbersBehind(const Paragraph& p, const ui::markdown::LinePrefix& prefix) const;
    void EnterInHeading(const Paragraph& p, const std::string& continuation, std::string between);
    void EnterInText(const Paragraph& p, const std::string& continuation, const std::string& between);
    bool EnterBlock(const Paragraph& p, const std::string& continuation);
    void EnterNow(bool soft);
    bool AllText(const Paragraph& p) const;
    std::string HeadingEnd(const Paragraph& p, std::vector<Replacement>& edits) const;
    std::string Below(const Paragraph& p, const std::string& between) const;
    void SplitAt(const Paragraph& p, const std::string& between, std::vector<Replacement> edits = {}, const std::string& first = {},
                 const std::string& last = {});
    size_t HiddenFirst(const Split& split, std::string_view tail) const;
    bool SplitPlainly(Split& split);
    void SplitAnew(Split& split);
    void BreakLine(const Paragraph& p, const std::string& between);
    bool StyledAcross(const Paragraph& p) const;
    static bool LastLineTurns(const Split& split, const std::string& head);
    bool BeginsBlock(const Split& split, const std::string& head) const;
    bool HalvesTurn(const Split& split, const std::string& before, const std::string& behind, const std::string& head,
                    const std::string& tail) const;
    std::string HeadAsText(const Split& split, std::string head) const;
    size_t BehindEnds(size_t at, size_t end) const;

    // ---- erasing, and joining two paragraphs (pageeditor_erasing.cpp) ----
    void EraseNow(bool forward, bool word);
    bool EraseSpace(const Paragraph& p, bool word);
    bool EraseStep(bool forward, bool word);
    void EraseEmpty(const Paragraph& p, const Paragraph& next);
    bool EraseSelection(bool& refused);
    std::vector<Replacement> NoBlock(const Paragraph& p, size_t at) const;
    bool EraseBeside(const Position& from, const Position& to, size_t begin, size_t end);
    bool MayLead(const Paragraph& p, size_t blanks) const;
    void Lead(bool kept);
    void KeepLead();
    void EraseText(const Paragraph& p, size_t begin, size_t end, uint32_t upTo, bool more);
    void EraseWithin(const Position& from, const Position& to, const Paragraph& a);
    bool EraseSimply(const Paragraph& a, size_t begin, size_t end, uint32_t upTo, const std::string& wanted);
    void EraseLines(const Position& to, const Paragraph& a, const Paragraph& b);
    void EraseSeveral(const Position& from, const Position& to, const Paragraph& a);
    bool EraseOne(const Position& at, const Paragraph& p, Erasure& all) const;
    void EraseWhole(const Paragraph& p, Erasure& all) const;
    void EraseCodeLine(const Position& at, const Paragraph& p, Erasure& all) const;
    bool EraseSome(const Position& at, uint32_t stop, const Paragraph& p, const std::string& wanted, Erasure& all) const;
    void ApplyErasure(Erasure all);
    bool OneListing(const Paragraph& a, const Paragraph& b) const;
    std::string TextBelow(const Paragraph& p) const;
    void EraseAcross(const Position& from, const Position& to, const Paragraph& a, const Paragraph& b);
    void EraseRange(const Position& from, const Position& to);
    bool SplitsCaption(const Position& picture, const Position& to) const;
    bool ContentIn(const Paragraph& p, doc::InlinePlace place, bool item, std::string& content, bool& anew) const;
    void KeepDash(size_t line, bool item, std::vector<Replacement>& edits) const;
    bool RemoveMarker(const Paragraph& p);
    bool LoneBox(const Paragraph& p) const;
    static std::string Hashes(const Paragraph& p);
    void NoHeading(const Paragraph& p);
    void NoItem(const Paragraph& p, const ui::markdown::LinePrefix& prefix);
    void NoQuote(const Paragraph& p);
    bool JoinPast(const Paragraph& first, const Paragraph& second);
    bool Joinable(const Paragraph& first, const Paragraph& second) const;
    void Join(const Paragraph& first, const Paragraph& second);
    void JoinText(const Paragraph& first, const Paragraph& second);
    bool JoinedAnew(const Paragraph& first, const Paragraph& second, const std::string& kept, bool captioned, std::string& text,
                    size_t& caret) const;
    std::string Apart(const Paragraph& p, const std::string& tail) const;

    // ---- kinds of blocks (pageeditor_blocks.cpp) ----
    void MoveInside(size_t line, const Paragraph& item, const std::string& inside, std::vector<Replacement>& edits) const;
    void SetNow(Block block);
    bool Gather(Recast& all) const;
    static bool IsHeading(Block block);
    static bool IsList(Block block);
    static Block HeadingOf(int level);
    static Block KindOf(const Paragraph& p);
    bool FindContainer(Recast& all) const;
    bool AddBlock(Recast& all, size_t i) const;
    bool BlockContent(const Recast& all, size_t i, std::string& content, bool& anew) const;
    size_t CaretIn(const Recast& all, const Paragraph& p, const std::string& content, bool anew) const;
    void SetOff(Recast& all) const;
    bool Indent(bool outdent);
    size_t IndentStep(const Paragraph& p, const ui::markdown::LinePrefix& prefix, bool outdent) const;
    static bool Linked(const Paragraph& p);
    static bool TakesPictures(const Paragraph& p);
    static bool IsTitle(const Paragraph& p);
    bool HasPicture(const Paragraph& p) const;
    bool WholeCode(std::vector<Paragraph>& lines) const;
    bool AsCode(const Paragraph& p, uint32_t from, uint32_t to, std::string& code) const;

    // ---- styles and links (pageeditor_styles.cpp) ----
    void ToggleNow(Style style);
    std::vector<Selected> StyledText(const Position& begin, const Position& end) const;
    bool AllStyled(const Selected& one, Style style) const;
    std::vector<Replacement> SetStyle(const Selected& one, Style style, bool on, size_t& first, size_t& last) const;
    void SetLinkNow(std::string_view target);

    // ---- copying and pasting (pageeditor_clipboard.cpp) ----
    void PasteNow(std::string text);
    void PasteSpans(const Paragraph& p, std::vector<doc::InlineSpan> copied);
    std::string BlocksOf(std::string text, bool own) const;
    void PasteMarkdown(const Paragraph& p, std::string text, bool own);
    static Pasted ReadPasted(std::string_view text);
    void PasteBlocks(const Paragraph& p, std::string_view text);
    void PasteAbove(const Paragraph& p, const Pasted& pasted);
    void PasteWithin(const Paragraph& p, const Pasted& pasted);
    static std::string Paragraphs(std::string_view text);
    void CopySelection(ui::Context& ctx);
    void CopyMarkdown(const Position& begin, const Position& end, bool table);
    std::string CopiedCode() const;

    // ---- what Markdown shows, with the references of the document, and what the page has (pageeditor_text.cpp) ----
    std::string Shown(std::string_view content, doc::InlinePlace place) const;
    std::string Shown(const std::vector<doc::InlineSpan>& spans, doc::InlinePlace place) const;
    std::string Reading(const Paragraph& p, std::string_view content) const;
    bool Ambiguous(std::string_view content) const;
    size_t BehindLetters(std::string_view content, size_t letters, doc::InlinePlace place, bool item = false) const;
    // Where the caret is, by what is known around it.
    doc::InlinePlace Here() const {
        return inCell_ ? doc::InlinePlace::Cell : inHeading_ ? doc::InlinePlace::Heading : doc::InlinePlace::Line;
    }
    // Whether text at a place may belong to a reference, or make one: '@' in its word.
    bool Refers(std::string_view before, std::string_view text, std::string_view after) const;
    // A character as text at the caret, whatever stands around it.
    std::string Escaped(char c) const;
    std::string Escaped(std::string_view text) const;
    // Whether a caption's place can hold `content`.
    static bool Holds(Caption caption, std::string_view content);
    static bool ShowsPicture(const doc::InlineSpan& span);
    static bool IsNoteLink(const doc::InlineSpan& span);   // "[[note|words]]"
    static bool IsReference(const doc::InlineSpan& span);
    // `spans` with what the writer of inline Markdown does not know of: names that would be taken for references, references
    // beside letters, what a caption's place does not take.
    // `sentence`: they are of one, in the rest of which a mark in them could end.
    std::vector<doc::InlineSpan> Placed(const std::vector<doc::InlineSpan>& spans, Caption caption, doc::InlinePlace place,
                                        bool sentence) const;
    static std::string ReferenceAt(const std::vector<doc::InlineSpan>& spans, size_t k, doc::InlinePlace place);
    std::string SignAt(const Placing& one, size_t at) const;

    size_t EndOf(const Paragraph& p) const;
    bool Blocks(const Paragraph& p, std::string_view text) const;
    size_t BehindBlanks(const Paragraph& p) const;
    std::string TextOf(const Paragraph& p, uint32_t from, uint32_t to) const;
    doc::CharStyle Base(const Paragraph& p) const;
    std::string PieceSource(const Paragraph& p, const doc::Piece& piece) const;
    std::vector<doc::InlineSpan> Spans(const Paragraph& p, uint32_t from, uint32_t to, bool behind = true, bool marks = false) const;
    Gaps ReadGaps(const Paragraph& p, bool marks) const;
    void FindNote(const Paragraph& p, uint32_t k, const std::string& gap, size_t begin, Gaps& gaps) const;
    static void HideDialect(std::string& gap, bool last, std::vector<doc::InlineSpan>& hidden);
    static std::string_view TargetOf(const doc::Chunk& chunk, const doc::Run& run);
    bool BlanksUpTo(const Paragraph& p, uint32_t k, size_t end) const;
    doc::InlineSpan LookOf(const doc::Run& run, const doc::CharStyle& base) const;
    // The Markdown of a paragraph's content with [from, to) of its text replaced by nothing or styled anew.
    std::string Written(const std::vector<doc::InlineSpan>& spans, Caption caption, doc::InlinePlace place, bool sentence = false) const;
    std::string Written(const std::vector<doc::InlineSpan>& spans, const Paragraph& p) const;
    std::string NoCaption(std::string text, const Paragraph& p) const;
    size_t Behind(const std::string& shown, std::string_view text, const Paragraph& p) const;
    static std::vector<doc::InlineSpan> Begun(std::vector<doc::InlineSpan> spans, const Paragraph& p);
    bool Seam(const Paragraph& p, uint32_t at, bool before) const;
    static bool FallsApart(std::string_view content);
    bool InSentence(const Paragraph& p, const std::string& content) const;
    static std::string Marker(const Paragraph& p);
    bool Says(const Paragraph& p, const std::string& content, const std::string& wanted) const;
    bool KeepsComments(const Paragraph& p, uint32_t from, uint32_t to, const Rewrite& out) const;
    bool Rewritten(const Paragraph& p, uint32_t from, uint32_t to, const std::vector<doc::InlineSpan>& with, bool marks,
                   Rewrite& out) const;
    bool WriteStretch(const Renewal& anew, Rewrite& out) const;
    std::vector<doc::InlineSpan> StretchSpans(const Renewal& anew) const;
    std::string ContentAsText(const Paragraph& p, const std::string& content) const;
    bool Rewritten(const Paragraph& p, uint32_t from, uint32_t to, const std::vector<doc::InlineSpan>& with, Rewrite& out) const;
    bool Styled(const Position& p, uint32_t at, Style style) const;
    std::string Copy(size_t begin, size_t end) const { return editor_.Buffer().Copy(begin, end - begin); }
    size_t LineStart(size_t at) const;
    size_t LineEnd(size_t at) const;
    size_t PastBlanks(size_t at) const;
    bool BlankAt(size_t from) const;
    // The place around `at` that inline Markdown is read in: a table's cell, or the line after its markers.
    void Around(size_t at, size_t& begin, size_t& end) const;
    void Apply(std::vector<Replacement> replacements, size_t caret) { Apply(std::move(replacements), caret, caret); }
    void Apply(std::vector<Replacement> replacements, size_t anchor, size_t caret);
    void Put(const Rewrite& anew, size_t caret) { Apply({{anew.begin, anew.end - anew.begin, anew.text}}, caret); }

    ui::TextEditor& editor_;
    bool obsidian_ = false;
    std::shared_ptr<const doc::PageMap> map_;
    uint64_t revision_ = 0;
    std::vector<Event> queue_;
    uint64_t moves_ = 0;

    // On the page, and the editor's offsets they were taken from.
    Position caret_, anchor_;
    size_t caretSource_ = doc::kNoSource, anchorSource_ = doc::kNoSource;
    uint64_t takenRevision_ = ~uint64_t(0);
    const doc::PageMap* takenMap_ = nullptr;
    float x_ = -1;                  // where Up and Down want to be on the page, points
    bool dragging_ = false;
    int dragClicks_ = 1;
    Position dragBegin_, dragEnd_;  // the word or paragraph a double or triple click took

    // What is known around the caret until the next map: the text [plainBegin_, plainEnd_) shows as it is
    // written, and what kind of paragraph it is in.
    size_t plainBegin_ = doc::kNoSource, plainEnd_ = doc::kNoSource;
    bool inCode_ = false;           // a code block or inline code: nothing in it is syntax
    bool inCodeBlock_ = false;
    bool inIndented_ = false;       // in one by its indentation, without a fence
    bool inCell_ = false;
    bool inHeading_ = false;
    Caption inCaption_ = Caption::None;
    // Styles to turn on or off for the text typed next.
    bool pending_[5] = {};
    // Delimiters put behind a space typed at a style's end go back behind the next word: "**a** |" + "b" is
    // "**a b|**".
    size_t heldAt_ = doc::kNoSource;
    std::string held_;
    // Where an edit left the caret at its paragraph's start before blanks. They show while it is there; those that are not
    // `kept_`, as they would move the text in, come back with what is typed.
    size_t leads_ = doc::kNoSource;
    bool kept_ = false;
    // What was copied last: as text; for a paste on the page, its text in its styles, a line break between two
    // paragraphs, paragraphs also as Markdown, or whether it is code.
    std::string copied_, copiedMarkdown_;
    std::vector<doc::InlineSpan> copiedSpans_;
    bool copiedCode_ = false;
};

} // namespace rgui
