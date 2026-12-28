// SPDX-License-Identifier: Apache-2.0
// The Markdown editor: a TextBuffer on a cell grid (the interface family, soft-wrapped), with
// caret, selection, word motions, mouse selection, clipboard, undo/redo and IME preedit. Markdown
// syntax shows in foreground colours only (ui/markdownhighlight.h: same font, cells and characters;
// the selection's colour wins; the preedit stays plain); the preview shows the formatting. Enter
// continues list items and quotes and Tab indents list items (ui/markdownedit.h), each as one undo
// group. Metrics follow omawrite (src/Main.qml): 140 % line height, 24 px side margins, 16 px top
// margin, `# Start writing` as the placeholder.
#pragma once

#include "text/emoji.h"
#include "text/textlayout.h"
#include "ui/markdownhighlight.h"
#include "ui/textbuffer.h"
#include "ui/textwrap.h"
#include "ui/ui.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rgui::ui {

// The editor's text size ladder (times the `title` font token).
constexpr float kEditorZoomLadder[] = {0.8f, 0.9f, 1.0f, 1.1f, 1.25f, 1.5f, 1.75f, 2.0f};
constexpr int kEditorZoomCount = 8;
constexpr int kEditorZoomDefault = 2;

// Text padding inside the pane, logical px (omawrite).
constexpr float kEditorPadX = 24;
constexpr float kEditorPadTop = 16;

class TextEditor {
public:
    // Edits merge into one undo group while they follow each other within this time.
    static constexpr double kMergeMs = 1000;
    static constexpr size_t kUndoLimitBytes = size_t(64) << 20;

    TextEditor();
    TextEditor(const TextEditor&) = delete;
    TextEditor& operator=(const TextEditor&) = delete;

    // ---- The widget -------------------------------------------------------------------------
    // Runs the editor for a frame in `rect` (logical px): takes focus on a press, handles the
    // frame's keys, text, preedit, pointer and wheel while focused (Ctrl+wheel steps the text
    // size), keeps the IME's text-input rectangle on the caret and draws the visible rows.
    // Keys it does not use (the app's shortcuts) stay unconsumed. The font is ctx.Fonts() at
    // the `title` token times the zoom; colours are the tokens' derived colours.
    void Frame(Context& ctx, RectF rect);
    // The id it registers for focus and the clipboard ("##texteditor" under the id stack).
    Id WidgetId() const { return id_; }

    // The text size: an index into kEditorZoomLadder.
    int ZoomIndex() const { return zoom_; }
    void SetZoomIndex(int index);
    // The font size of the grid at a zoom, logical px: Context::FontSize(title) x the ladder.
    static float FontSize(const Context& ctx, int zoomIndex);
    // Rewraps every line (the interface font changed).
    void InvalidateLayout();
    // Rewraps up to `bytes` more of a line an edit left cut (WrapLayout::Settle); Frame does
    // kSettleBytes a frame. Returns whether rows are still left.
    static constexpr size_t kSettleBytes = 256 << 10;
    bool SettleWrap(size_t bytes) { return wrap_.Settle(buffer_, bytes); }
    // How far an edit rewraps past itself before cutting (WrapLayout::SetEditBudget).
    void SetWrapEditBudget(size_t bytes) { wrap_.SetEditBudget(bytes); }

    // ---- Syntax colours ---------------------------------------------------------------------
    // On by default. Off, the highlighter holds nothing and rows draw as they did without it.
    void SetSyntaxColors(bool on);
    bool SyntaxColors() const { return syntaxColors_; }
    // Emoji as pictures (Context::SetEmoji draws them): each takes two cells (text::kEmojiCells), and the caret, the
    // pointer and deleting go over all of its characters at once. Off by default.
    void SetEmoji(bool on);
    // Wiki links and embeds coloured (Obsidian's dialect).
    void SetWikiLinks(bool on) { highlight_.SetWikiLinks(on); }
    // Names marked as faults (MarkdownHighlighter::SetFaults).
    void SetFaults(std::vector<std::string> unknown, std::vector<std::string> repeated) {
        highlight_.SetFaults(std::move(unknown), std::move(repeated));
    }
    const MarkdownHighlighter& Highlighter() const { return highlight_; }
    // The work units Frame gives the highlighter's scan, and the line bytes its view may
    // tokenize, per frame (MarkdownHighlighter::kFrameBudget, kViewBudget; tests set small ones).
    void SetHighlightBudgets(size_t scan, size_t view) {
        highlightBudget_ = scan;
        viewBudget_ = view;
    }

    // ---- Text -------------------------------------------------------------------------------
    // Replaces the text (CRLF and CR become LF, malformed UTF-8 U+FFFD); clears undo, the
    // selection and the scroll. Does not count as a change (no OnChanged).
    void SetText(std::string_view text);
    // The text in place (moves the buffer's gap; valid until the next edit).
    std::string_view Text() { return buffer_.View(); }
    std::string CopyText() const { return buffer_.CopyText(); }
    const TextBuffer& Buffer() const { return buffer_; }
    // The place before `pos`, to which Backspace takes: a character back, or an emoji shown as a picture.
    size_t StepBack(size_t pos) const { return OutOfEmoji(buffer_.Prev(pos), false); }
    // Counts every change of the text (edits, undo, redo; not SetText).
    uint64_t Revision() const { return revision_; }
    // Called after every change of the text.
    void SetOnChanged(std::function<void()> callback) { onChanged_ = std::move(callback); }

    // ---- Geometry (logical px) --------------------------------------------------------------
    // The pane's size and the grid: the column width (the advance of 'M') and the line height.
    // Rewraps at floor((width - 48) / columnWidth) cells when that changes.
    void SetLayout(float paneWidth, float paneHeight, float columnWidth, float lineHeight);
    float ColumnWidth() const { return colWidth_; }
    float LineHeight() const { return lineHeight_; }
    int WrapCells() const { return wrap_.WrapCells(); }
    const WrapLayout& Wrap() const { return wrap_; }
    // Rows that fit the pane below the top padding (at least 1).
    int VisibleRows() const;
    // Scroll offset of the text, logical px, and its range.
    float ScrollY() const { return scrollY_; }
    float MaxScrollY() const;
    void SetScrollY(float y);
    // Moves the view to `y` (clamped), eased over 200 ms or at once; unlike SetScrollY it lasts
    // past the next Frame. Not a user scroll (UserScrolled).
    void ScrollTo(float y, bool ease, double nowMs);
    // Whether the last Frame's input moved the view: the wheel, keys, a click or drag that moved
    // the caret, auto-scroll, a text size step.
    bool UserScrolled() const { return userScrolled_; }
    // Whether the last Frame took a mouse press on the text.
    bool PressedThisFrame() const { return pressed_; }
    // The line at scroll offset `y`, as a line index plus how far into the line (its rows).
    double LineAtScrollY(float y) const;
    // The scroll offset of the top of fractional line `line` (the inverse of LineAtScrollY).
    float ScrollYOfLine(double line) const;
    // The text area's height below the top padding, logical px.
    float ViewHeight() const { return paneHeight_ - kEditorPadTop; }

    // The clock for undo merging and auto-scroll, ms; the frame sets it.
    void SetNow(double ms) { now_ = ms; }

    // ---- Caret and selection ----------------------------------------------------------------
    size_t Caret() const { return caret_; }
    size_t Anchor() const { return anchor_; }
    bool HasSelection() const { return caret_ != anchor_; }
    size_t SelectionStart() const { return caret_ < anchor_ ? caret_ : anchor_; }
    size_t SelectionEnd() const { return caret_ < anchor_ ? anchor_ : caret_; }
    std::string SelectedText() const { return buffer_.Copy(SelectionStart(), SelectionEnd() - SelectionStart()); }
    // Selects [anchor, caret) (clamped to code point boundaries); scrolls to the caret.
    void Select(size_t anchor, size_t caret);
    // The caret's visual row and its column in cells.
    size_t CaretRow() const;
    int CaretColumn() const;
    // The caret rectangle in pane coordinates (logical px): 1 px wide, a line high.
    gfx::RectF CaretRect() const;

    // ---- Input ------------------------------------------------------------------------------
    // A key press; false when the editor does not use it (the app's shortcuts). `ctx` serves
    // the clipboard (Context::SetClipboardText, RequestClipboard; a paste arrives in a later
    // Frame) and may be null (no clipboard).
    bool HandleKey(Key key, uint8_t mods, Context* ctx);
    // Committed text (typing, Compose, IME): replaces the selection; clears the preedit.
    void HandleText(std::string_view utf8);
    // The IME's preedit, drawn at the caret; not in the buffer.
    void SetPreedit(std::string text, int cursor);
    const std::string& Preedit() const { return preedit_; }

    // The pointer, in pane coordinates (logical px). `clicks` is 1, 2 or 3 (and on: 3).
    void PointerDown(float x, float y, int clicks, bool shift);
    void PointerDrag(float x, float y);
    void PointerUp();
    bool Dragging() const { return dragging_; }
    // While dragging outside the text area, scrolls toward the pointer (call every 16 ms);
    // true while it scrolled.
    bool AutoScroll();
    // The text position nearest a pane point.
    size_t PositionAt(float x, float y, bool* atRowEnd = nullptr) const;

    // ---- Editing ----------------------------------------------------------------------------
    bool Undo();
    bool Redo();
    bool CanUndo() const { return !undo_.empty(); }
    bool CanRedo() const { return !redo_.empty(); }
    size_t UndoBytes() const { return undoBytes_; }
    // The cap on undo data (kUndoLimitBytes unless changed); the oldest groups go beyond it.
    void SetUndoLimit(size_t bytes) { undoLimit_ = bytes; TrimUndo(); }
    size_t UndoGroups() const { return undo_.size(); }
    void SelectAll();
    void Copy(Context& ctx) const;
    void Cut(Context& ctx);
    // Asks for the clipboard; Frame inserts it when it arrives.
    void Paste(Context& ctx);
    // Inserts as one paste: its own undo group.
    void PasteText(std::string_view utf8);
    // Replaces [pos, pos + len) by `utf8` (CRLF and CR become LF) as one undo group of its own,
    // ending the group before it, and puts the caret at pos + caretOffset: inside the inserted
    // text, or past it into the text that follows (clamped to the text, back to a code point's
    // start). Undo puts the caret back where it was. Nothing to replace only moves the caret.
    void Replace(size_t pos, size_t len, std::string_view utf8, size_t caretOffset);
    // One of several replacements made together: [pos, pos + len) of the text as it is before all of them.
    struct Replacement {
        size_t pos = 0;
        size_t len = 0;
        std::string text;   // with LF line ends, well-formed UTF-8
    };
    // Makes `replacements` (ascending, not overlapping) as one undo group of its own, then selects
    // [anchor, caret) of the new text.
    void ReplaceAll(std::vector<Replacement> replacements, size_t anchor, size_t caret);

    // ---- Word classes -----------------------------------------------------------------------
    // 0: a word code point (ASCII alphanumerics, '_', any code point >= U+0080 outside
    // White_Space); 1: white space; 2: anything else (punctuation); 3: '\n'.
    static int CharClass(uint32_t cp);
    // Ctrl+Left / Ctrl+Right targets from `pos`.
    size_t WordLeft(size_t pos) const;
    size_t WordRight(size_t pos) const;

private:
    struct EditRecord {
        size_t pos = 0;
        std::string removed;
        std::string inserted;
    };
    struct UndoGroup {
        std::vector<EditRecord> edits;
        size_t caretBefore = 0, anchorBefore = 0;
        size_t caretAfter = 0, anchorAfter = 0;
        size_t bytes = 0;
    };
    enum class Merge : uint8_t { None, Typing, Backspace, Delete };

    // Replaces [pos, pos + len) by `bytes` in the buffer and the wrap layout.
    void Apply(size_t pos, size_t len, std::string_view bytes);
    // A recorded edit: replaces [pos, pos + len) by `bytes`, puts the caret after it.
    void Edit(size_t pos, size_t len, std::string_view bytes, Merge merge);
    void Changed();
    void PushGroup(UndoGroup group);
    void TrimUndo();
    void EndGroup() { groupOpen_ = false; }

    // Moves the caret (keeping the anchor when `extend`), ends the undo group, scrolls.
    void MoveTo(size_t pos, bool extend, bool atRowEnd = false, bool keepDesired = false);
    void MoveVertical(long rows, bool extend);
    void EnsureCaretVisible();
    void ClampScroll();

    // text::EmojiLength at `pos`.
    size_t EmojiAt(size_t pos) const;
    // The cells at `cell` of what is at `pos`, a character or an emoji, and its bytes: the next place of the caret is behind it.
    int StepAt(size_t pos, const CellCursor& cell, size_t& len) const {
        const uint32_t cp = buffer_.Decode(pos, len);
        if (const size_t emoji = wrap_.Emoji() ? EmojiAt(pos) : 0) {
            len = emoji;
            return text::kEmojiCells;
        }
        return cell.Width(cp);
    }
    // `pos`, or where that is inside an emoji shown as a picture, the emoji's end (`after`) or start.
    size_t OutOfEmoji(size_t pos, bool after) const;
    size_t StepOn(size_t pos) const { return OutOfEmoji(buffer_.Next(pos), true); }

    // Has the row being drawn show an emoji at `col`.
    void NoteEmoji(std::string_view emoji, int col, int slot);

    // The cells of [rowStart, pos) on one row.
    int ColumnOf(size_t rowStart, size_t pos) const;
    // The position on visual row `row` nearest column `col` (cells, fractional).
    size_t PositionInRow(size_t row, float col, bool* atRowEnd) const;
    void WordAt(size_t pos, size_t& start, size_t& end) const;
    void LineAt(size_t pos, size_t& start, size_t& end) const;
    void ExtendDragTo(size_t pos, bool atRowEnd);
    // The caret's line from its start, at most markdown::kLinePrefixBytes; `whole` when that is all of it.
    std::string LinePrefixAtCaret(size_t& lineStart, bool& whole) const;
    // Enter and Tab / Shift+Tab on Markdown lines (ui/markdownedit.h); false when they do not apply.
    bool ContinueLine();
    bool IndentLine(bool outdent);

    // Frame helpers.
    void HandleInput(Context& ctx, RectF rect, bool focused);
    void Draw(Context& ctx, RectF rect, bool focused);
    void DrawRow(Context& ctx, RectF rect, size_t row, float y, bool focused);

    TextBuffer buffer_;
    WrapLayout wrap_;
    uint64_t revision_ = 0;
    std::function<void()> onChanged_;

    float paneWidth_ = 0, paneHeight_ = 0;
    float colWidth_ = 8, lineHeight_ = 20;
    float scrollY_ = 0;
    double now_ = 0;

    size_t caret_ = 0, anchor_ = 0;
    bool atRowEnd_ = false;
    float desiredCol_ = -1;

    std::string preedit_;
    int preeditCursor_ = -1;
    int preeditCaret_ = 0;      // the cells before it, as DrawRow has drawn them

    bool dragging_ = false;
    int dragGranularity_ = 1;   // 1 characters, 2 words, 3 lines
    size_t dragOriginStart_ = 0, dragOriginEnd_ = 0;
    float dragX_ = 0, dragY_ = 0;

    std::deque<UndoGroup> undo_;
    std::vector<UndoGroup> redo_;
    size_t undoBytes_ = 0;
    size_t undoLimit_ = kUndoLimitBytes;
    bool groupOpen_ = false;
    Merge lastMerge_ = Merge::None;
    double lastEditTime_ = 0;

    // The widget.
    Id id_ = 0;
    int zoom_ = kEditorZoomDefault;
    float fontSize_ = 14;
    float ascent_ = 0, descent_ = 0;
    SmoothScroll scroll_;
    bool userScrolled_ = false;   // UserScrolled
    bool pressed_ = false;        // PressedThisFrame
    float zoomWheel_ = 0;
    double lastAutoScroll_ = 0;
    // The glyphs of a row being drawn, by colour: kSyntaxRoleCount roles, then the selected ones.
    static constexpr int kSelectedSlot = kSyntaxRoleCount;
    std::vector<GlyphInstance> glyphs_[kSyntaxRoleCount + 1];
    // Its emoji, their bytes one after the other in emojiText_.
    struct RowEmoji {
        uint32_t end = 0;     // in emojiText_
        int col = 0;
        int slot = 0;         // of glyphs_
    };
    std::vector<RowEmoji> emoji_;
    std::string emojiText_;

    MarkdownHighlighter highlight_;
    bool syntaxColors_ = true;
    size_t highlightBudget_ = MarkdownHighlighter::kFrameBudget;
    size_t viewBudget_ = MarkdownHighlighter::kViewBudget;
};

} // namespace rgui::ui
