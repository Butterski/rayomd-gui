// SPDX-License-Identifier: Apache-2.0
#include "ui/texteditor.h"

#include "common/exact_math.h"
#include "common/text_utils.h"
#include "text/emoji.h"
#include "text/unicode.h"
#include "ui/emojipictures.h"
#include "ui/markdownedit.h"

#include <algorithm>
#include <type_traits>

namespace rgui::ui {

namespace {

constexpr int kDefaultWrapCells = 80;

} // namespace

TextEditor::TextEditor() {
    wrap_.Reset(buffer_, kDefaultWrapCells);
    highlight_.Reset(buffer_);
}

void TextEditor::SetSyntaxColors(bool on) {
    if (on == syntaxColors_) return;
    syntaxColors_ = on;
    if (on) highlight_.Reset(buffer_);
    else highlight_.Clear();
}

void TextEditor::SetEmoji(bool on) {
    if (on == wrap_.Emoji()) return;
    wrap_.SetEmoji(buffer_, on);
    caret_ = OutOfEmoji(caret_, true);
    anchor_ = OutOfEmoji(anchor_, true);
    desiredCol_ = -1;
    ClampScroll();
}

// ---- Text -----------------------------------------------------------------------------------

void TextEditor::SetText(std::string_view text) {
    buffer_.SetText(NormalizeEditorText(text));
    wrap_.Reset(buffer_, wrap_.WrapCells());
    if (syntaxColors_) highlight_.Reset(buffer_);
    caret_ = anchor_ = 0;
    atRowEnd_ = false;
    desiredCol_ = -1;
    preedit_.clear();
    preeditCursor_ = -1;
    dragging_ = false;
    undo_.clear();
    redo_.clear();
    undoBytes_ = 0;
    groupOpen_ = false;
    lastMerge_ = Merge::None;
    scrollY_ = 0;
}

void TextEditor::Apply(size_t pos, size_t len, std::string_view bytes) {
    WrapLayout::Edit edit;
    edit.pos = std::min(pos, buffer_.Size());
    edit.removed = std::min(len, buffer_.Size() - edit.pos);
    edit.inserted = bytes.size();
    edit.firstLine = buffer_.LineOf(edit.pos);
    edit.oldLastLine = buffer_.LineOf(edit.pos + edit.removed);
    edit.oldLastStart = buffer_.LineStart(edit.oldLastLine);
    buffer_.Erase(edit.pos, edit.removed);
    buffer_.Insert(edit.pos, bytes);
    edit.newLastLine = edit.firstLine + static_cast<size_t>(std::count(bytes.begin(), bytes.end(), '\n'));
    wrap_.OnEdit(buffer_, edit);
    if (syntaxColors_) highlight_.OnEdit(buffer_, edit);
}

void TextEditor::Changed() {
    revision_++;
    if (onChanged_) onChanged_();
}

void TextEditor::Edit(size_t pos, size_t len, std::string_view bytes, Merge merge) {
    if (len == 0 && bytes.empty()) return;
    std::string removed = buffer_.Copy(pos, len);
    const size_t caretBefore = caret_;
    const size_t anchorBefore = anchor_;
    Apply(pos, len, bytes);
    const size_t after = OutOfEmoji(pos + bytes.size(), true);

    for (const UndoGroup& group : redo_) undoBytes_ -= group.bytes;
    redo_.clear();

    bool merged = false;
    const bool mergeable = groupOpen_ && merge != Merge::None && merge == lastMerge_ && !undo_.empty() &&
        now_ - lastEditTime_ < kMergeMs;
    if (mergeable) {
        UndoGroup& group = undo_.back();
        EditRecord& last = group.edits.back();
        size_t added = 0;
        if (merge == Merge::Typing && len == 0 && pos == last.pos + last.inserted.size()) {
            last.inserted.append(bytes.data(), bytes.size());
            added = bytes.size();
            merged = true;
        } else if (merge == Merge::Backspace && bytes.empty() && last.inserted.empty() && pos + len == last.pos) {
            last.removed.insert(0, removed);
            last.pos = pos;
            added = removed.size();
            merged = true;
        } else if (merge == Merge::Delete && bytes.empty() && last.inserted.empty() && pos == last.pos) {
            last.removed += removed;
            added = removed.size();
            merged = true;
        }
        if (merged) {
            group.caretAfter = group.anchorAfter = after;
            group.bytes += added;
            undoBytes_ += added;
        }
    }
    if (!merged) {
        UndoGroup group;
        group.caretBefore = caretBefore;
        group.anchorBefore = anchorBefore;
        group.caretAfter = group.anchorAfter = after;
        group.bytes = removed.size() + bytes.size() + sizeof(EditRecord);
        group.edits.push_back(EditRecord{pos, std::move(removed), std::string(bytes)});
        PushGroup(std::move(group));
    }
    TrimUndo();

    caret_ = anchor_ = after;
    atRowEnd_ = false;
    desiredCol_ = -1;
    groupOpen_ = merge != Merge::None;
    lastMerge_ = merge;
    lastEditTime_ = now_;
    Changed();
    EnsureCaretVisible();
}

void TextEditor::ReplaceAll(std::vector<Replacement> replacements, size_t anchor, size_t caret) {
    UndoGroup group;
    group.caretBefore = caret_;
    group.anchorBefore = anchor_;
    // From the last to the first, so that no place moves before its turn.
    for (size_t i = replacements.size(); i-- > 0;) {
        Replacement& r = replacements[i];
        if (r.pos > buffer_.Size()) continue;
        r.len = std::min(r.len, buffer_.Size() - r.pos);
        if (r.len == 0 && r.text.empty()) continue;
        EditRecord record{r.pos, buffer_.Copy(r.pos, r.len), std::move(r.text)};
        Apply(record.pos, record.removed.size(), record.inserted);
        group.bytes += record.removed.size() + record.inserted.size() + sizeof(EditRecord);
        group.edits.push_back(std::move(record));
    }
    EndGroup();
    if (!group.edits.empty()) {
        for (const UndoGroup& undone : redo_) undoBytes_ -= undone.bytes;
        redo_.clear();
        group.caretAfter = std::min(caret, buffer_.Size());
        group.anchorAfter = std::min(anchor, buffer_.Size());
        PushGroup(std::move(group));
        TrimUndo();
        lastMerge_ = Merge::None;
        Changed();
    }
    Select(anchor, caret);
}

void TextEditor::PushGroup(UndoGroup group) {
    undoBytes_ += group.bytes;
    undo_.push_back(std::move(group));
}

void TextEditor::TrimUndo() {
    // The newest group stays even when it alone passes the limit.
    while (undoBytes_ > undoLimit_ && undo_.size() > 1) {
        undoBytes_ -= undo_.front().bytes;
        undo_.pop_front();
    }
}

bool TextEditor::Undo() {
    if (undo_.empty()) return false;
    UndoGroup group = std::move(undo_.back());
    undo_.pop_back();
    for (auto it = group.edits.rbegin(); it != group.edits.rend(); ++it) {
        Apply(it->pos, it->inserted.size(), it->removed);
    }
    // Out of an emoji: the group may be older than the switch.
    caret_ = OutOfEmoji(std::min(group.caretBefore, buffer_.Size()), true);
    anchor_ = OutOfEmoji(std::min(group.anchorBefore, buffer_.Size()), true);
    redo_.push_back(std::move(group));
    atRowEnd_ = false;
    desiredCol_ = -1;
    EndGroup();
    Changed();
    EnsureCaretVisible();
    return true;
}

bool TextEditor::Redo() {
    if (redo_.empty()) return false;
    UndoGroup group = std::move(redo_.back());
    redo_.pop_back();
    for (const EditRecord& edit : group.edits) Apply(edit.pos, edit.removed.size(), edit.inserted);
    caret_ = OutOfEmoji(std::min(group.caretAfter, buffer_.Size()), true);
    anchor_ = OutOfEmoji(std::min(group.anchorAfter, buffer_.Size()), true);
    undo_.push_back(std::move(group));
    atRowEnd_ = false;
    desiredCol_ = -1;
    EndGroup();
    Changed();
    EnsureCaretVisible();
    return true;
}

// ---- Geometry -------------------------------------------------------------------------------

void TextEditor::SetLayout(float paneWidth, float paneHeight, float columnWidth, float lineHeight) {
    paneWidth_ = paneWidth;
    paneHeight_ = paneHeight;
    colWidth_ = columnWidth > 0 ? columnWidth : 1;
    lineHeight_ = lineHeight > 0 ? lineHeight : 1;
    const float usable = paneWidth - 2 * kEditorPadX;
    const int cells = usable > colWidth_ ? static_cast<int>(usable / colWidth_) : 1;
    wrap_.SetWrapCells(buffer_, cells);
    ClampScroll();
}

int TextEditor::VisibleRows() const {
    const float h = paneHeight_ - kEditorPadTop;
    const int rows = h > 0 ? static_cast<int>(h / lineHeight_) : 0;
    return std::max(1, rows);
}

float TextEditor::MaxScrollY() const {
    // Room for one row below the last, so the caret keeps its margin there too.
    const float content = static_cast<float>(wrap_.RowCount() + 1) * lineHeight_ + kEditorPadTop;
    return std::max(0.0f, content - paneHeight_);
}

void TextEditor::ClampScroll() {
    scrollY_ = std::min(std::max(scrollY_, 0.0f), MaxScrollY());
}

void TextEditor::SetScrollY(float y) {
    scrollY_ = y;
    ClampScroll();
}

void TextEditor::ScrollTo(float y, bool ease, double nowMs) {
    scroll_.SetMax(MaxScrollY());
    if (ease) scroll_.EaseTo(y, nowMs);
    else scroll_.JumpTo(y);
}

double TextEditor::LineAtScrollY(float y) const {
    const size_t rows = wrap_.RowCount();
    if (lineHeight_ <= 0 || rows == 0) return 0;
    // Past the last row counts as its bottom; the bound keeps the cast to size_t defined.
    const double rowF = std::min(std::max(0.0, static_cast<double>(y) / lineHeight_), static_cast<double>(rows));
    const size_t row = std::min(static_cast<size_t>(rowF), rows - 1);
    size_t line = 0, rowInLine = 0;
    wrap_.LineOfRow(row, line, rowInLine);
    const double into = static_cast<double>(rowInLine) + std::min(1.0, rowF - static_cast<double>(row));
    return static_cast<double>(line) + into / static_cast<double>(wrap_.RowsOf(line));
}

float TextEditor::ScrollYOfLine(double line) const {
    const size_t lines = wrap_.LineCount();
    if (lines == 0) return 0;
    const double at = std::min(std::max(0.0, line), static_cast<double>(lines));
    const size_t whole = std::min(static_cast<size_t>(at), lines - 1);
    const double frac = std::min(std::max(at - static_cast<double>(whole), 0.0), 1.0);
    const double row = static_cast<double>(wrap_.FirstRowOf(whole)) + frac * static_cast<double>(wrap_.RowsOf(whole));
    return static_cast<float>(row * lineHeight_);
}

void TextEditor::EnsureCaretVisible() {
    if (paneHeight_ <= 0) return;
    const float top = static_cast<float>(CaretRow()) * lineHeight_;
    const float view = paneHeight_ - kEditorPadTop;
    if (top - lineHeight_ < scrollY_) {
        scrollY_ = top - lineHeight_;
    } else if (top + 2 * lineHeight_ > scrollY_ + view) {
        scrollY_ = top + 2 * lineHeight_ - view;
    }
    ClampScroll();
}

// ---- Caret ----------------------------------------------------------------------------------

size_t TextEditor::EmojiAt(size_t pos) const {
    std::string scratch;
    return text::EmojiLength(buffer_.Range(pos, text::kEmojiWindow, scratch), 0);
}

size_t TextEditor::OutOfEmoji(size_t pos, bool after) const {
    if (!wrap_.Emoji() || pos >= buffer_.Size()) return pos;
    // An emoji begins and ends in one row.
    const size_t line = buffer_.LineOf(pos);
    const size_t row = wrap_.RowStart(buffer_, line, wrap_.RowOfPos(buffer_, line, pos, false));
    std::string scratch;
    size_t begin = 0, end = 0;
    if (!text::EmojiAround(buffer_.Range(row, pos - row + text::kEmojiWindow, scratch), pos - row, begin, end)) return pos;
    return row + (after ? end : begin);
}

int TextEditor::ColumnOf(size_t rowStart, size_t pos) const {
    CellCursor cell;
    for (size_t p = rowStart; p < pos;) {
        size_t len;
        cell.Advance(StepAt(p, cell, len));
        p += len;
    }
    return cell.col;
}

size_t TextEditor::CaretRow() const {
    const size_t line = buffer_.LineOf(caret_);
    return wrap_.FirstRowOf(line) + wrap_.RowOfPos(buffer_, line, caret_, atRowEnd_);
}

int TextEditor::CaretColumn() const {
    const size_t line = buffer_.LineOf(caret_);
    const size_t r = wrap_.RowOfPos(buffer_, line, caret_, atRowEnd_);
    return ColumnOf(wrap_.RowStart(buffer_, line, r), caret_);
}

gfx::RectF TextEditor::CaretRect() const {
    float x = kEditorPadX + static_cast<float>(CaretColumn()) * colWidth_;
    x = std::min(x, std::max(kEditorPadX, paneWidth_ - kEditorPadX));
    const float y = kEditorPadTop + static_cast<float>(CaretRow()) * lineHeight_ - scrollY_;
    return {x, y, 1, lineHeight_};
}

size_t TextEditor::PositionInRow(size_t row, float col, bool* atRowEnd) const {
    size_t line, r;
    wrap_.LineOfRow(row, line, r);
    const size_t start = wrap_.RowStart(buffer_, line, r);
    const size_t end = wrap_.RowEnd(buffer_, line, r);
    if (atRowEnd) *atRowEnd = false;
    CellCursor cell;
    for (size_t p = start; p < end;) {
        size_t len;
        const int w = StepAt(p, cell, len);
        if (col < static_cast<float>(cell.col) + static_cast<float>(w) * 0.5f) return p;
        cell.Advance(w);
        p += len;
    }
    if (atRowEnd && r + 1 < wrap_.RowsOf(line)) *atRowEnd = true;
    return end;
}

size_t TextEditor::PositionAt(float x, float y, bool* atRowEnd) const {
    const float rowF = (y - kEditorPadTop + scrollY_) / lineHeight_;
    size_t row = 0;
    if (rowF > 0) row = std::min(static_cast<size_t>(rowF), wrap_.RowCount() - 1);
    return PositionInRow(row, (x - kEditorPadX) / colWidth_, atRowEnd);
}

void TextEditor::MoveTo(size_t pos, bool extend, bool atRowEnd, bool keepDesired) {
    caret_ = std::min(pos, buffer_.Size());
    if (!extend) anchor_ = caret_;
    atRowEnd_ = atRowEnd;
    if (!keepDesired) desiredCol_ = -1;
    EndGroup();
    EnsureCaretVisible();
}

void TextEditor::Select(size_t anchor, size_t caret) {
    anchor_ = OutOfEmoji(std::min(anchor, buffer_.Size()), anchor >= caret);
    MoveTo(OutOfEmoji(caret, caret >= anchor), true);
}

void TextEditor::SelectAll() {
    anchor_ = 0;
    MoveTo(buffer_.Size(), true);
}

void TextEditor::MoveVertical(long rows, bool extend) {
    if (desiredCol_ < 0) desiredCol_ = static_cast<float>(CaretColumn());
    const long target = static_cast<long>(CaretRow()) + rows;
    if (target < 0) {
        MoveTo(0, extend, false, true);
    } else if (target >= static_cast<long>(wrap_.RowCount())) {
        MoveTo(buffer_.Size(), extend, false, true);
    } else {
        bool end = false;
        const size_t pos = PositionInRow(static_cast<size_t>(target), desiredCol_, &end);
        MoveTo(pos, extend, end, true);
    }
}

// ---- Words ----------------------------------------------------------------------------------

int TextEditor::CharClass(uint32_t cp) {
    if (cp == '\n') return 3;
    if (cp < 0x80) {
        if ((cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || cp == '_') return 0;
        if (cp == ' ' || cp == '\t' || cp == '\v' || cp == '\f' || cp == '\r') return 1;
        return 2;
    }
    return text::IsWhiteSpace(cp) ? 1 : 0;
}

size_t TextEditor::WordLeft(size_t pos) const {
    size_t len;
    while (pos > 0) {
        const size_t prev = buffer_.Prev(pos);
        if (CharClass(buffer_.Decode(prev, len)) == 0) break;
        pos = prev;
    }
    while (pos > 0) {
        const size_t prev = buffer_.Prev(pos);
        if (CharClass(buffer_.Decode(prev, len)) != 0) break;
        pos = prev;
    }
    return OutOfEmoji(pos, false);
}

size_t TextEditor::WordRight(size_t pos) const {
    const size_t size = buffer_.Size();
    size_t len;
    while (pos < size && CharClass(buffer_.Decode(pos, len)) != 0) pos += len;
    while (pos < size && CharClass(buffer_.Decode(pos, len)) == 0) pos += len;
    return OutOfEmoji(pos, true);
}

void TextEditor::WordAt(size_t pos, size_t& start, size_t& end) const {
    const size_t size = buffer_.Size();
    size_t len;
    // The code point under the pointer; at a line's end, the one before it.
    size_t at = pos;
    if (at >= size || buffer_.Decode(at, len) == '\n') {
        if (at == 0) {
            start = end = pos;
            return;
        }
        at = buffer_.Prev(at);
    }
    const int cls = CharClass(buffer_.Decode(at, len));
    if (cls == 3) {
        start = end = pos;
        return;
    }
    start = at;
    while (start > 0) {
        const size_t prev = buffer_.Prev(start);
        if (CharClass(buffer_.Decode(prev, len)) != cls) break;
        start = prev;
    }
    end = at;
    while (end < size && CharClass(buffer_.Decode(end, len)) == cls) end += len;
    start = OutOfEmoji(start, false);
    end = OutOfEmoji(end, true);
}

void TextEditor::LineAt(size_t pos, size_t& start, size_t& end) const {
    const size_t line = buffer_.LineOf(pos);
    start = buffer_.LineStart(line);
    end = line + 1 < buffer_.LineCount() ? buffer_.LineStart(line + 1) : buffer_.Size();
}

// ---- Keys and text --------------------------------------------------------------------------

bool TextEditor::HandleKey(Key key, uint8_t mods, Context* ctx) {
    if (mods & kModSuper) return false;
    const bool alt = (mods & kModAlt) != 0;
    // A Ctrl shortcut never fires with Alt held (AltGr is Ctrl+Alt on Windows).
    const bool ctrl = (mods & kModCtrl) != 0;
    if (alt) return false;
    const bool shift = (mods & kModShift) != 0;
    const size_t size = buffer_.Size();

    switch (key) {
    case Key::Left:
        if (ctrl) MoveTo(WordLeft(caret_), shift);
        else if (!shift && HasSelection()) MoveTo(SelectionStart(), false);
        else MoveTo(StepBack(caret_), shift);
        return true;
    case Key::Right:
        if (ctrl) MoveTo(WordRight(caret_), shift);
        else if (!shift && HasSelection()) MoveTo(SelectionEnd(), false);
        else MoveTo(StepOn(caret_), shift);
        return true;
    case Key::Up:
        if (ctrl) return false;
        MoveVertical(-1, shift);
        return true;
    case Key::Down:
        if (ctrl) return false;
        MoveVertical(1, shift);
        return true;
    case Key::Home:
        if (ctrl) {
            MoveTo(0, shift);
        } else {
            const size_t line = buffer_.LineOf(caret_);
            MoveTo(wrap_.RowStart(buffer_, line, wrap_.RowOfPos(buffer_, line, caret_, atRowEnd_)), shift);
        }
        return true;
    case Key::End:
        if (ctrl) {
            MoveTo(size, shift);
        } else {
            const size_t line = buffer_.LineOf(caret_);
            const size_t r = wrap_.RowOfPos(buffer_, line, caret_, atRowEnd_);
            MoveTo(wrap_.RowEnd(buffer_, line, r), shift, r + 1 < wrap_.RowsOf(line));
        }
        return true;
    case Key::PageUp:
    case Key::PageDown: {
        if (ctrl) return false;
        const long rows = std::max(1, VisibleRows() - 1);
        const long dir = key == Key::PageUp ? -1 : 1;
        scrollY_ += static_cast<float>(dir * rows) * lineHeight_;
        ClampScroll();
        MoveVertical(dir * rows, shift);
        return true;
    }
    case Key::Backspace:
        if (HasSelection()) {
            Edit(SelectionStart(), SelectionEnd() - SelectionStart(), {}, Merge::None);
        } else if (caret_ > 0) {
            const size_t start = ctrl ? WordLeft(caret_) : StepBack(caret_);
            Edit(start, caret_ - start, {}, ctrl ? Merge::None : Merge::Backspace);
        }
        return true;
    case Key::Delete:
        if (HasSelection()) Edit(SelectionStart(), SelectionEnd() - SelectionStart(), {}, Merge::None);
        else if (ctrl) Edit(caret_, WordRight(caret_) - caret_, {}, Merge::None);
        else if (caret_ < size) Edit(caret_, StepOn(caret_) - caret_, {}, Merge::Delete);
        return true;
    case Key::Enter:
        if (ctrl) return false;
        // Shift+Enter is a plain line break.
        if (!shift && !HasSelection() && ContinueLine()) return true;
        HandleText("\n");
        return true;
    case Key::Tab:
        if (ctrl) return false;
        if (!HasSelection() && IndentLine(shift)) return true;
        if (shift) return false;
        HandleText("\t");
        return true;
    case Key::Insert:
        if (shift && !ctrl) {
            if (ctx) Paste(*ctx);
            return true;
        }
        return false;
    default:
        break;
    }

    if (!ctrl) return false;
    switch (key) {
    case Key::A:
        if (shift) return false;
        SelectAll();
        return true;
    case Key::C:
        if (shift) return false;
        if (ctx) Copy(*ctx);
        return true;
    case Key::X:
        if (shift) return false;
        if (ctx) Cut(*ctx);
        return true;
    case Key::V:
        if (shift) return false;
        if (ctx) Paste(*ctx);
        return true;
    case Key::Z:
        if (shift) Redo();
        else Undo();
        return true;
    case Key::Y:
        if (shift) return false;
        Redo();
        return true;
    default:
        return false;
    }
}

void TextEditor::HandleText(std::string_view utf8) {
    std::string text = NormalizeEditorText(utf8);
    // Control characters other than LF and tab are not text.
    text.erase(std::remove_if(text.begin(), text.end(), [](char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return (u < 0x20 && c != '\n' && c != '\t') || u == 0x7F;
    }), text.end());
    preedit_.clear();
    preeditCursor_ = -1;
    if (text.empty()) return;
    Edit(SelectionStart(), SelectionEnd() - SelectionStart(), text, Merge::Typing);
}

void TextEditor::SetPreedit(std::string text, int cursor) {
    preedit_ = std::move(text);
    preeditCursor_ = cursor;
}

void TextEditor::PasteText(std::string_view utf8) {
    const std::string text = NormalizeEditorText(utf8);
    if (text.empty() && !HasSelection()) return;
    EndGroup();
    Edit(SelectionStart(), SelectionEnd() - SelectionStart(), text, Merge::None);
}

void TextEditor::Replace(size_t pos, size_t len, std::string_view utf8, size_t caretOffset) {
    const size_t size = buffer_.Size();
    pos = std::min(pos, size);
    len = std::min(len, size - pos);
    const std::string text = NormalizeEditorText(utf8);
    preedit_.clear();
    preeditCursor_ = -1;
    EndGroup();
    // The caret at a code point's start, also when nothing is replaced.
    auto snapped = [this](size_t caret) {
        while (caret > 0 && caret < buffer_.Size() && (static_cast<unsigned char>(buffer_.At(caret)) & 0xC0) == 0x80) {
            caret--;
        }
        return OutOfEmoji(caret, true);
    };
    if (len == 0 && text.empty()) {
        MoveTo(snapped(pos + std::min(caretOffset, size - pos)), false);
        return;
    }
    Edit(pos, len, text, Merge::None);
    const size_t caret = snapped(pos + std::min(caretOffset, buffer_.Size() - pos));
    caret_ = anchor_ = caret;
    undo_.back().caretAfter = undo_.back().anchorAfter = caret;
    EnsureCaretVisible();
}

std::string TextEditor::LinePrefixAtCaret(size_t& lineStart, bool& whole) const {
    const size_t line = buffer_.LineOf(caret_);
    lineStart = buffer_.LineStart(line);
    const size_t length = buffer_.LineEnd(line) - lineStart;
    whole = length <= markdown::kLinePrefixBytes;
    return buffer_.Copy(lineStart, std::min(length, markdown::kLinePrefixBytes));
}

bool TextEditor::ContinueLine() {
    size_t start = 0;
    bool whole = false;
    const std::string line = LinePrefixAtCaret(start, whole);
    markdown::TextEdit edit;
    if (!markdown::ContinueOnEnter(line, whole, caret_ - start, edit)) return false;
    Replace(start + edit.pos, edit.len, edit.text, edit.caret);
    return true;
}

bool TextEditor::IndentLine(bool outdent) {
    size_t start = 0;
    bool whole = false;
    const std::string line = LinePrefixAtCaret(start, whole);
    markdown::TextEdit edit;
    if (!markdown::IndentListItem(line, caret_ - start, outdent, edit)) return false;
    Replace(start + edit.pos, edit.len, edit.text, edit.caret);
    return true;
}

void TextEditor::Copy(Context& ctx) const {
    if (HasSelection()) ctx.SetClipboardText(SelectedText());
}

void TextEditor::Cut(Context& ctx) {
    if (!HasSelection()) return;
    ctx.SetClipboardText(SelectedText());
    EndGroup();
    Edit(SelectionStart(), SelectionEnd() - SelectionStart(), {}, Merge::None);
}

void TextEditor::Paste(Context& ctx) {
    if (id_ == 0) id_ = ctx.MakeId("##texteditor");
    ctx.RequestClipboard(id_);
}

// ---- Pointer --------------------------------------------------------------------------------

void TextEditor::PointerDown(float x, float y, int clicks, bool shift) {
    bool end = false;
    const size_t pos = PositionAt(x, y, &end);
    clicks = std::min(std::max(clicks, 1), 3);
    dragging_ = true;
    dragX_ = x;
    dragY_ = y;
    desiredCol_ = -1;
    EndGroup();
    if (shift && clicks == 1) {
        dragGranularity_ = 1;
        dragOriginStart_ = dragOriginEnd_ = anchor_;
        caret_ = pos;
        atRowEnd_ = end;
    } else {
        dragGranularity_ = clicks;
        size_t s = pos, e = pos;
        if (clicks == 2) WordAt(pos, s, e);
        else if (clicks == 3) LineAt(pos, s, e);
        dragOriginStart_ = s;
        dragOriginEnd_ = e;
        anchor_ = s;
        caret_ = e;
        atRowEnd_ = clicks == 1 && end;
    }
    EnsureCaretVisible();
}

void TextEditor::ExtendDragTo(size_t pos, bool atRowEnd) {
    if (dragGranularity_ == 1) {
        caret_ = pos;
        atRowEnd_ = atRowEnd;
        return;
    }
    size_t s = pos, e = pos;
    if (dragGranularity_ == 2) WordAt(pos, s, e);
    else LineAt(pos, s, e);
    atRowEnd_ = false;
    if (pos < dragOriginStart_) {
        anchor_ = dragOriginEnd_;
        caret_ = s;
    } else {
        anchor_ = dragOriginStart_;
        caret_ = std::max(e, dragOriginEnd_);
    }
}

void TextEditor::PointerDrag(float x, float y) {
    if (!dragging_) return;
    dragX_ = x;
    dragY_ = y;
    bool end = false;
    const size_t pos = PositionAt(x, y, &end);
    ExtendDragTo(pos, end);
}

void TextEditor::PointerUp() {
    dragging_ = false;
}

bool TextEditor::AutoScroll() {
    if (!dragging_) return false;
    float distance = 0;
    if (dragY_ < 0) distance = dragY_;
    else if (dragY_ > paneHeight_) distance = dragY_ - paneHeight_;
    if (distance == 0) return false;
    // Faster the farther the pointer is, from a quarter row to three rows per tick.
    const float magnitude = std::min(std::max(distance < 0 ? -distance : distance, lineHeight_ * 0.25f),
        lineHeight_ * 3);
    const float before = scrollY_;
    scrollY_ += distance < 0 ? -magnitude : magnitude;
    ClampScroll();
    bool end = false;
    const size_t pos = PositionAt(dragX_, dragY_, &end);
    ExtendDragTo(pos, end);
    return scrollY_ != before;
}

// ---- The widget -----------------------------------------------------------------------------

float TextEditor::FontSize(const Context& ctx, int zoomIndex) {
    zoomIndex = std::min(std::max(zoomIndex, 0), kEditorZoomCount - 1);
    return ctx.FontSize(ctx.GetTokens().font.title) * kEditorZoomLadder[zoomIndex];
}

void TextEditor::SetZoomIndex(int index) {
    zoom_ = std::min(std::max(index, 0), kEditorZoomCount - 1);
}

void TextEditor::InvalidateLayout() {
    wrap_.Reset(buffer_, wrap_.WrapCells());
    ClampScroll();
}

namespace {

// The grid of the editor font at `size`: the advance of 'M' and omawrite's 140 % line height.
void GridMetrics(const Context& ctx, float size, float& column, float& line, float& ascent, float& descent) {
    line = static_cast<float>(RayoMd::ExactMath::LlRound(1.4 * size));
    column = 0.6f * size;
    const FontMetrics m = ctx.Metrics(size);
    ascent = m.ascent > 0 ? m.ascent : 0.8f * size;
    descent = m.ascent > 0 ? m.descent : 0.2f * size;
    const text::FontSet* fonts = ctx.Fonts();
    if (fonts && fonts->IsLoaded()) {
        const text::FontSet::Resolved m0 = fonts->Resolve('M', false);
        if (m0.face) {
            const float advance = text::GlyphAdvance(*m0.face, m0.glyph, size);
            if (advance > 0) column = advance;
        }
    }
}

} // namespace

void TextEditor::Frame(Context& ctx, RectF rect) {
    id_ = ctx.MakeId("##texteditor");
    SetNow(ctx.NowMs());
    float column, line;
    auto layout = [&] {
        fontSize_ = FontSize(ctx, zoom_);
        GridMetrics(ctx, fontSize_, column, line, ascent_, descent_);
        SetLayout(rect.w, rect.h, column, line);
    };
    layout();

    // The view as it is now: keys and the pointer work on what is on screen.
    scroll_.SetMax(MaxScrollY());
    const float shown = scroll_.Value(now_, ctx.Scale());
    scrollY_ = shown;
    ClampScroll();

    const Interaction in = ctx.Interact(id_, rect, kInteractFocusable);
    pressed_ = in.pressed;
    const bool focused = ctx.FocusBehavior(id_);
    if (in.hovered || in.held) ctx.SetCursor(Cursor::IBeam);
    const int zoomBefore = zoom_;
    HandleInput(ctx, rect, focused);
    if (zoom_ != zoomBefore) {
        layout();
        EnsureCaretVisible();
    }
    if (in.pressed) {
        const PointerInput& pointer = ctx.Pointer();
        PointerDown(pointer.pressX - rect.x, pointer.pressY - rect.y, in.clickCount, (ctx.Mods() & kModShift) != 0);
        lastAutoScroll_ = now_;
    }
    // The release frame counts too: the selection ends where the button came up.
    if ((in.held || in.released) && !in.pressed) PointerDrag(ctx.Pointer().x - rect.x, ctx.Pointer().y - rect.y);
    if (in.released || (!in.held && dragging_)) PointerUp();
    if (dragging_ && (dragY_ < 0 || dragY_ > rect.h)) {
        if (now_ - lastAutoScroll_ >= 16) {
            AutoScroll();
            lastAutoScroll_ = now_;
        }
        ctx.WakeAt(lastAutoScroll_ + 16);
    }

    // A line an edit left cut is rewrapped a budget a frame, the frames going on until it is
    // done.
    if (wrap_.Pending() && wrap_.Settle(buffer_, kSettleBytes)) ctx.RequestAnimation();
    // Likewise the syntax states an edit or a new text left unknown; settled, nothing runs.
    if (syntaxColors_ && highlight_.Pending() && highlight_.Settle(buffer_, highlightBudget_)) ctx.RequestAnimation();

    // Keys, clicks and auto-scroll move the view at once; the wheel eases.
    scroll_.SetMax(MaxScrollY());
    userScrolled_ = scrollY_ != shown;
    if (scrollY_ != shown) scroll_.JumpTo(scrollY_);
    float pixels = 0;
    const float notches = ctx.ConsumeWheel(rect, pixels);
    if (notches != 0) scroll_.AddNotches(notches, now_);
    if (pixels != 0) scroll_.AddPixels(pixels);
    if (notches != 0 || pixels != 0) userScrolled_ = true;
    scrollY_ = scroll_.Value(now_, ctx.Scale());
    if (scroll_.Animating(now_)) ctx.RequestAnimation();

    if (focused) {
        const gfx::RectF caret = CaretRect();
        ctx.SetTextInputRect({rect.x + caret.x, rect.y + caret.y, caret.w, caret.h});
    } else {
        preedit_.clear();
        preeditCursor_ = -1;
    }
    Draw(ctx, rect, focused);
}

void TextEditor::HandleInput(Context& ctx, RectF rect, bool focused) {
    // Ctrl+wheel steps the text size, a step per notch (or 120 px of a touchpad).
    float pixels = 0;
    zoomWheel_ += ctx.ConsumeWheel(rect, pixels, true);
    zoomWheel_ += pixels / SmoothScroll::kNotchStep;
    // Rolling away from the user (negative notches) enlarges, as in browsers.
    while (zoomWheel_ <= -1) {
        SetZoomIndex(zoom_ + 1);
        zoomWheel_ += 1;
    }
    while (zoomWheel_ >= 1) {
        SetZoomIndex(zoom_ - 1);
        zoomWheel_ -= 1;
    }
    std::string pasted;
    if (ctx.TakeClipboard(id_, pasted)) PasteText(pasted);
    if (!focused) return;
    const std::vector<InputEvent>& events = ctx.Events();
    for (size_t i = 0; i < events.size(); i++) {
        if (ctx.IsConsumed(i)) continue;
        const InputEvent& e = events[i];
        switch (e.type) {
        case InputEvent::Type::KeyDown:
            if (HandleKey(e.key, e.mods, &ctx)) ctx.ConsumeEvent(i);
            break;
        case InputEvent::Type::Text:
            HandleText(e.text);
            ctx.ConsumeEvent(i);
            break;
        case InputEvent::Type::Preedit:
            SetPreedit(e.text, e.preeditCursor);
            ctx.ConsumeEvent(i);
            break;
        default:
            break;
        }
    }
}

void TextEditor::Draw(Context& ctx, RectF rect, bool focused) {
    const DerivedColors& colors = ctx.GetTokens().colors;
    ctx.FillRect(rect, colors.windowBackground);
    ctx.PushClip(rect);
    const size_t rows = wrap_.RowCount();
    const size_t first = static_cast<size_t>(scrollY_ / lineHeight_);
    float y = rect.y + kEditorPadTop + static_cast<float>(first) * lineHeight_ - scrollY_;
    if (buffer_.Empty() && !focused) {
        const float baseline = ctx.SnapToDevice(y + (lineHeight_ - ascent_ - descent_) / 2 + ascent_);
        ctx.DrawText("# Start writing", rect.x + kEditorPadX, baseline, fontSize_, colors.mutedText);
    } else {
        // The syntax runs of the lines in view: made for lines that lack them, kept otherwise.
        if (syntaxColors_ && first < rows) {
            const size_t shown = static_cast<size_t>((rect.Bottom() - y) / lineHeight_) + 1;
            size_t firstLine = 0, lastLine = 0, rowInLine = 0;
            wrap_.LineOfRow(first, firstLine, rowInLine);
            wrap_.LineOfRow(std::min(rows - 1, first + shown), lastLine, rowInLine);
            if (highlight_.PrepareView(buffer_, firstLine, lastLine, viewBudget_)) ctx.RequestAnimation();
        }
        for (size_t row = first; row < rows && y < rect.Bottom(); row++, y += lineHeight_) {
            DrawRow(ctx, rect, row, y, focused);
        }
    }
    if (focused) {
        gfx::RectF caret = CaretRect();
        if (!preedit_.empty() && preeditCursor_ > 0) {
            // The IME's caret inside the preedit.
            const std::string_view before(preedit_.data(), std::min(preedit_.size(), static_cast<size_t>(preeditCursor_)));
            CellCursor cell;
            cell.col = CaretColumn();
            const int start = cell.col;
            for (size_t i = 0; i < before.size();) {
                uint32_t cp = static_cast<unsigned char>(before[i]);
                size_t len = 1;
                if (cp >= 0x80 && !RayoMd::Text::DecodeUtf8(before, i, cp, len)) {
                    cp = 0xFFFD;
                    len = 1;
                }
                int w = cell.Width(cp);
                if (const size_t emoji = wrap_.Emoji() ? text::EmojiLength(before, i) : 0) {
                    len = emoji;
                    w = text::kEmojiCells;
                }
                cell.Advance(w);
                i += len;
            }
            caret.x += static_cast<float>(cell.col - start) * colWidth_;
        }
        ctx.FillRect({rect.x + caret.x, rect.y + caret.y, 1, lineHeight_}, colors.caret);
    }
    ctx.PopClip();
}

// They are drawn once the selection behind them is.
void TextEditor::NoteEmoji(std::string_view emoji, int col, int slot) {
    emojiText_ += emoji;
    emoji_.push_back({static_cast<uint32_t>(emojiText_.size()), col, slot});
}

void TextEditor::DrawRow(Context& ctx, RectF rect, size_t row, float y, bool focused) {
    const DerivedColors& colors = ctx.GetTokens().colors;
    const text::FontSet* fonts = ctx.Fonts();
    size_t line, r;
    wrap_.LineOfRow(row, line, r);
    const size_t start = wrap_.RowStart(buffer_, line, r);
    const size_t end = wrap_.RowEnd(buffer_, line, r);
    const float textX = rect.x + kEditorPadX;
    const bool lastRowOfLine = r + 1 == wrap_.RowsOf(line);

    const size_t selStart = SelectionStart();
    const size_t selEnd = SelectionEnd();
    const float scale = static_cast<float>(ctx.Scale());
    const float baseline = static_cast<float>(RayoMd::ExactMath::LlRound(
        (static_cast<double>(y) + (lineHeight_ - ascent_ - descent_) / 2.0 + ascent_) * ctx.Scale()));
    const text::FontFace* main = fonts && fonts->IsLoaded() ? &fonts->Face(false) : nullptr;
    // The row's syntax runs (line-relative): the last one starting at or before the row's start,
    // its role and where the next one starts (absolute; never, without runs).
    size_t runCount = 0, run = 0, lineStart = 0;
    const SyntaxRun* runs = syntaxColors_ ? highlight_.Runs(line, runCount) : nullptr;
    int runSlot = 0;
    size_t nextRun = static_cast<size_t>(-1);
    if (runs) {
        lineStart = buffer_.LineStart(line);
        const uint32_t from = static_cast<uint32_t>(start - lineStart);
        run = static_cast<size_t>(std::upper_bound(runs, runs + runCount, from,
                                                   [](uint32_t at, const SyntaxRun& entry) { return at < entry.start; }) - runs);
        run = run > 0 ? run - 1 : 0;
        runSlot = static_cast<int>(runs[run].role);
        if (run + 1 < runCount) nextRun = lineStart + runs[run + 1].start;
    }
    // At most kMaxRowBytes of text, and at most kMaxZeroWidthRun marks per cell (CellCursor).
    CellCursor cell;
    const int& col = cell.col;
    // The colours the row uses (a bit each; their glyph lists are empty otherwise) and, with
    // syntax colours, each one's leftmost pen and the right end of its advances (device px), for
    // its bounds.
    uint32_t used = 0;
    float slotLeft[kSelectedSlot + 1] = {}, slotRight[kSelectedSlot + 1] = {};
    auto place = [&](uint32_t cp, int w, int slot) {
        if (!main || cp == ' ' || cp == '\t' || cp < 0x20 || cp == 0x7F) return;
        const text::FontSet::Resolved g = fonts->Resolve(cp, false);
        if (!g.face) return;
        float x = textX + static_cast<float>(col) * colWidth_;
        float advance = colWidth_;
        if (w > 0 && (g.face != main || w == 2)) {
            // Fallback glyphs and wide code points sit centred in their cells.
            advance = text::GlyphAdvance(*g.face, g.glyph, fontSize_);
            x += (static_cast<float>(w) * colWidth_ - advance) / 2;
        }
        glyphs_[slot].push_back({g.face, g.glyph, x * scale, baseline});
        const uint32_t bit = 1u << slot;
        if (syntaxColors_) {
            const float left = x * scale, right = (x + std::max(advance, colWidth_)) * scale;
            slotLeft[slot] = used & bit ? std::min(slotLeft[slot], left) : left;
            slotRight[slot] = used & bit ? std::max(slotRight[slot], right) : right;
        }
        used |= bit;
    };

    // The preedit shows at the caret, pushing the rest of the row right, underlined.
    const bool preeditHere = focused && !preedit_.empty() && row == CaretRow();
    float preeditX0 = 0, preeditX1 = 0;
    auto drawPreedit = [&]() {
        preeditX0 = textX + static_cast<float>(col) * colWidth_;
        for (size_t i = 0; i < preedit_.size();) {
            uint32_t cp = static_cast<unsigned char>(preedit_[i]);
            size_t len = 1;
            if (cp >= 0x80 && !RayoMd::Text::DecodeUtf8(preedit_, i, cp, len)) {
                cp = 0xFFFD;
                len = 1;
            }
            int w = cell.Width(cp);
            if (const size_t emoji = wrap_.Emoji() ? text::EmojiLength(preedit_, i) : 0) {
                len = emoji;
                w = text::kEmojiCells;
                NoteEmoji(std::string_view(preedit_).substr(i, len), col, 0);
            } else {
                place(cp, w, 0);
            }
            cell.Advance(w);
            i += len;
        }
        preeditX1 = textX + static_cast<float>(col) * colWidth_;
    };

    // The selected cells of the row, found on the way.
    int selColA = -1, selColB = -1;
    // Made twice, so that a row without emoji pays nothing for them.
    const auto drawText = [&](auto pictures) {
        for (size_t p = start; p < end;) {
            if (preeditHere && p == caret_) drawPreedit();
            size_t len;
            const uint32_t cp = buffer_.Decode(p, len);
            int w = cell.Width(cp);
            const bool selected = p >= selStart && p < selEnd;
            if (selected && selColA < 0) selColA = col;
            if (p >= nextRun) {
                while (run + 1 < runCount && lineStart + runs[run + 1].start <= p) run++;
                runSlot = static_cast<int>(runs[run].role);
                nextRun = run + 1 < runCount ? lineStart + runs[run + 1].start : static_cast<size_t>(-1);
            }
            const int slot = runSlot;
            size_t emoji = 0;
            if constexpr (pictures.value) emoji = EmojiAt(p);
            if (emoji != 0) {
                len = emoji;
                w = text::kEmojiCells;
                std::string scratch;
                NoteEmoji(buffer_.Range(p, len, scratch), col, selected ? kSelectedSlot : slot);
            } else {
                place(cp, w, selected ? kSelectedSlot : slot);
            }
            cell.Advance(w);
            if (selected) selColB = col;
            p += len;
        }
    };
    bool mayHaveEmoji = false;
    if (wrap_.Emoji()) {
        std::string_view head, tail;
        buffer_.Pieces(start, end - start, head, tail);
        mayHaveEmoji = text::MayHaveEmoji(head) || text::MayHaveEmoji(tail);
    }
    if (mayHaveEmoji) drawText(std::true_type());
    else drawText(std::false_type());
    if (preeditHere && caret_ == end) drawPreedit();

    // The selection behind the text; a selected line break shows as one more cell.
    const bool lineBreak = lastRowOfLine && selStart <= end && selEnd > end && line + 1 < buffer_.LineCount();
    if (lineBreak) {
        if (selColA < 0) selColA = col;
        selColB = col + 1;
    }
    if (selColA >= 0 && selColB > selColA) {
        ctx.FillRect({textX + static_cast<float>(selColA) * colWidth_, y,
            static_cast<float>(selColB - selColA) * colWidth_, lineHeight_}, colors.selection);
    }

    static_assert(kSyntaxRoleCount == 9, "a colour for every SyntaxRole");
    const Rgba* const roleColors[kSyntaxRoleCount + 1] = {
        &colors.text,        &colors.syntaxMarker, &colors.syntaxHeading, &colors.syntaxCode,    &colors.syntaxLink,
        &colors.syntaxUrl,   &colors.syntaxMath,   &colors.syntaxInfo,    &colors.syntaxComment, &colors.selectedText,
    };
    const float em = fontSize_ * scale, room = text::kEmojiCells * colWidth_ * scale;
    size_t emojiBegin = 0;
    for (const RowEmoji& e : emoji_) {
        const std::string_view emoji = std::string_view(emojiText_).substr(emojiBegin, e.end - emojiBegin);
        emojiBegin = e.end;
        const float x = (textX + static_cast<float>(e.col) * colWidth_) * scale;
        if (ctx.Emoji() && ctx.Emoji()->Draw(ctx.List(), emoji, x, baseline, em, room, ctx.Color(*roleColors[e.slot]))) continue;
        cell.col = e.col;
        place(text::FirstCharacter(emoji), text::kEmojiCells, e.slot);
    }
    emoji_.clear();
    emojiText_.clear();

    // Glyph ink stays near the row; a quarter line of slack for tall accents. One command per
    // colour the row uses (at most kSyntaxRoleCount + 1). Without syntax colours, the text's and
    // the selection's span the row, as before. With them, each command covers its own glyphs from
    // 1 em left of the first pen (a combining mark's ink reaches back over its base) to 0.5 em past
    // the farthest advance (a glyph's overhang), so a colour touches only its own tiles and the
    // compositor's tiles hold fewer commands than one per row across the pane would give them.
    const gfx::RectI ink = ctx.ToDevice({rect.x, y - lineHeight_ * 0.25f, rect.w, lineHeight_ * 1.5f});
    for (int k = 0; used != 0; k++, used >>= 1) {
        if (!(used & 1)) continue;
        std::vector<GlyphInstance>& glyphs = glyphs_[k];
        gfx::RectI bounds = ink;
        if (syntaxColors_) {
            bounds.x0 = std::max(ink.x0, static_cast<int>(RayoMd::ExactMath::Floor(slotLeft[k] - em)));
            bounds.x1 = std::min(ink.x1, static_cast<int>(RayoMd::ExactMath::Ceil(slotRight[k] + 0.5f * em)));
        }
        ctx.List().Glyphs(glyphs.data(), glyphs.size(), em, ctx.Color(*roleColors[k]), &bounds);
        glyphs.clear();
    }
    if (preeditX1 > preeditX0) {
        ctx.FillRect({preeditX0, y + lineHeight_ - 1, preeditX1 - preeditX0, 1}, colors.text);
    }
}

} // namespace rgui::ui
