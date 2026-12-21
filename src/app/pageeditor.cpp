// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include "ui/markdownedit.h"

#include <algorithm>
#include <utility>

namespace rgui {
namespace {

using doc::kNoSource;
using doc::kNone;

constexpr std::string_view kStand = "\xEE\x80\x80";   // U+E000, which stands for typed text in a trial reading
constexpr size_t kMaxChecked = 16 * 1024;             // longer lines are not read again on a key press

bool Blank(char c) { return c == ' ' || c == '\t'; }
bool Digit(char c) { return c >= '0' && c <= '9'; }
bool Punctuation(char c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}
bool AllBlank(std::string_view text) { return std::all_of(text.begin(), text.end(), Blank); }

// What a comparison of texts looks at: spaces and line ends of any number as one space, none at the ends,
// no ghosts.
std::string Plain(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool space = false;
    for (size_t i = 0; i < text.size(); i++) {
        if (text.compare(i, PageEditor::kGhost.size(), PageEditor::kGhost) == 0) {
            i += PageEditor::kGhost.size() - 1;
            continue;
        }
        if (text[i] == ' ' || text[i] == '\n' || text[i] == '\t') {
            space = true;
            continue;
        }
        if (space && !out.empty()) out += ' ';
        space = false;
        out += text[i];
    }
    return out;
}

// A paragraph's source as one line: line ends, with the quote markers and indentation after them, as spaces.
std::string OneLine(std::string_view source) {
    std::string out;
    out.reserve(source.size());
    for (size_t i = 0; i < source.size(); i++) {
        if (source[i] != '\n') {
            out += source[i];
            continue;
        }
        while (!out.empty() && Blank(out.back())) out.pop_back();
        size_t next = i + 1;
        while (next < source.size() && (Blank(source[next]) || source[next] == '>')) next++;
        out += ' ';
        i = next - 1;
    }
    return out;
}

// A character of syntax as text: behind a backslash where the engine takes one, else by its number.
std::string Escaped(char c) {
    switch (c) {
    case '<': return "&lt;";
    case '&': return "&amp;";
    default: break;
    }
    if (std::string_view("\\`*_{}[]()#+-.!$|>").find(c) != std::string_view::npos) return std::string("\\") + c;
    if (Punctuation(c)) return "&#" + std::to_string(static_cast<int>(c)) + ";";
    return std::string(1, c);
}

// Whether a line of content (after its container's markers) starts another block than a paragraph.
bool StartsBlock(std::string_view line) {
    size_t at = 0;
    while (at < line.size() && line[at] == ' ' && at < 3) at++;
    line.remove_prefix(at);
    if (line.empty()) return false;
    const auto run = [&](char c) {
        size_t n = 0;
        while (n < line.size() && line[n] == c) n++;
        return n;
    };
    const auto ends = [&](size_t n) { return n >= line.size() || Blank(line[n]); };
    switch (line[0]) {
    case '#': return run('#') <= 6 && ends(run('#'));
    case '>': return true;
    case '`': return run('`') >= 3;
    case '~': return run('~') >= 3;
    case '-':
    case '+':
    case '*':
    case '_': {
        if (line[0] != '_' && line.size() > 1 && Blank(line[1])) return true;
        size_t marks = 0;
        for (const char c : line) {
            if (c == line[0]) marks++;
            else if (!Blank(c)) return false;
        }
        return marks >= 3 && line[0] != '+';
    }
    case '=': return AllBlank(line.substr(run('=')));   // under a line of text, a heading
    case '|': return true;
    case '<': return line.size() > 1 && (line[1] == '!' || line[1] == '?' || line[1] == '/' || (line[1] | 32) >= 'a');
    case '$': return run('$') >= 2 && line.substr(2).find("$$") == std::string_view::npos;
    case '\\': return line.compare(0, 10, "\\pagebreak") == 0 || line.compare(0, 8, "\\newpage") == 0;
    case '[': {
        const size_t close = line.find("]:");
        if (close != std::string_view::npos && close > 1) return true;
        return line == "[TOC]" || line == "[[_TOC_]]";
    }
    default: break;
    }
    if (!Digit(line[0])) return false;
    size_t digits = 0;
    while (digits < line.size() && Digit(line[digits])) digits++;
    return digits <= 9 && digits < line.size() && (line[digits] == '.' || line[digits] == ')') && ends(digits + 1) && digits + 1 < line.size();
}

// The markers of a line up to its content: what the next line of the same paragraph starts with, quotes
// kept, list markers and headings as spaces.
std::string Continuation(std::string_view prefix) {
    const ui::markdown::LinePrefix p = ui::markdown::ParseLinePrefix(prefix);
    std::string out(prefix.substr(0, p.quoteEnd));
    if (!p.list) {
        for (const char c : prefix.substr(p.quoteEnd)) {
            if (!Blank(c)) break;
            out += c;
        }
        return out;
    }
    out.append(p.indent, ' ');
    // As far in as the text after the marker, a task's box left out.
    size_t at = p.quoteEnd + p.indent;
    while (at < prefix.size() && !Blank(prefix[at])) {
        out += ' ';
        at++;
    }
    out += ' ';
    return out;
}

std::string TrimmedEnd(std::string text) {
    while (!text.empty() && Blank(text.back())) text.pop_back();
    return text;
}

const char* Delimiter(PageEditor::Style style, bool close) {
    switch (style) {
    case PageEditor::Style::Bold: return "**";
    case PageEditor::Style::Italic: return "*";
    case PageEditor::Style::Underline: return close ? "</u>" : "<u>";
    case PageEditor::Style::Strike: return "~~";
    case PageEditor::Style::Code: return "`";
    }
    return "";
}

bool& Flag(doc::InlineSpan& span, PageEditor::Style style) {
    switch (style) {
    case PageEditor::Style::Bold: return span.bold;
    case PageEditor::Style::Italic: return span.italic;
    case PageEditor::Style::Underline: return span.underline;
    case PageEditor::Style::Strike: return span.strike;
    case PageEditor::Style::Code: break;
    }
    return span.code;
}

} // namespace

// ---- the page and the editor ------------------------------------------------------------------------------

void PageEditor::SetMap(std::shared_ptr<const doc::PageMap> map, uint64_t revision) {
    map_ = std::move(map);
    revision_ = revision;
}

doc::Ghost PageEditor::GhostOf() const {
    doc::Ghost ghost;
    if (inCodeBlock_ || editor_.HasSelection()) return ghost;
    const size_t at = editor_.Caret();
    const size_t start = LineStart(at), end = LineEnd(at);
    const ui::TextBuffer& buffer = editor_.Buffer();
    const auto here = [&] {
        ghost.at = at;
        ghost.bytes = kGhost.size();
        return ghost;
    };
    const auto blankAt = [&](size_t from) {
        const std::string other = Copy(from, LineEnd(from));
        return AllBlank(std::string_view(other).substr(ui::markdown::ParseLinePrefix(other).quoteEnd));
    };
    if (at > start && Blank(buffer.At(at - 1))) {
        // Markdown drops the spaces a paragraph, or a cell, ends with; behind one just typed the caret is to
        // stand after it.
        size_t next = at, before = at;
        while (next < end && Blank(buffer.At(next))) next++;
        while (before > start && Blank(buffer.At(before - 1))) before--;
        const bool text = before > start && buffer.At(before - 1) != '|';
        if (inCell_) return text && next < end && buffer.At(next) == '|' ? here() : ghost;
        const std::string head = Copy(start, std::min(before, start + ui::markdown::kLinePrefixBytes));
        if (text && next == end && before - start > ui::markdown::ParseLinePrefix(head + " ").markerEnd &&
            head.find_first_not_of(" \t#") != std::string::npos && (end >= buffer.Size() || blankAt(end + 1))) {
            return here();
        }
    }
    if (inCell_ || end - start > ui::markdown::kLinePrefixBytes) return ghost;
    const std::string line = Copy(start, end);
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(line);
    size_t content = prefix.markerEnd;
    if (!prefix.list) {
        // An ATX heading's marker.
        size_t mark = content;
        while (mark < line.size() && Blank(line[mark])) mark++;
        size_t hashes = 0;
        while (mark + hashes < line.size() && line[mark + hashes] == '#') hashes++;
        if (hashes > 0 && hashes <= 6 && mark + hashes < line.size() && Blank(line[mark + hashes])) content = mark + hashes + 1;
        else if (hashes > 0 && mark + hashes == line.size()) return ghost;
    }
    if (at - start < content || !AllBlank(std::string_view(line).substr(content))) return ghost;
    if (content == 0 || (!prefix.list && prefix.quote && content == prefix.quoteEnd)) {
        // A blank line, or one with quote markers only: a paragraph of its own between blank lines, or the line
        // after a line break.
        const bool above = start == 0 || blankAt(LineStart(start - 1));
        const bool below = end >= editor_.Buffer().Size() || blankAt(end + 1);
        const bool afterBreak = start >= 3 && Copy(start - 3, start - 1) == "  ";
        if (!(above || afterBreak) || !below) return ghost;
    }
    return here();
}

bool PageEditor::Selection(Position& begin, Position& end) const {
    if (!caret_.Valid() || !anchor_.Valid() || caret_ == anchor_) return false;
    begin = std::min(caret_, anchor_);
    end = std::max(caret_, anchor_);
    return true;
}

void PageEditor::Take() {
    if (!Current()) return;
    const size_t caret = editor_.Caret(), anchor = editor_.Anchor();
    if (takenMap_ == map_.get() && takenRevision_ == revision_ && caret == caretSource_ && anchor == anchorSource_) return;
    const bool moved = takenRevision_ != revision_ ? false : caret != caretSource_ || anchor != anchorSource_;
    caret_ = map_->PositionOf(caret);
    anchor_ = anchor == caret ? caret_ : map_->PositionOf(anchor);
    caretSource_ = caret;
    anchorSource_ = anchor;
    takenRevision_ = revision_;
    takenMap_ = map_.get();
    if (moved) {
        x_ = -1;
        std::fill(std::begin(pending_), std::end(pending_), false);
        held_.clear();
    }
    // What is around the caret, for the keys pressed before the next map comes.
    plainBegin_ = plainEnd_ = caret;
    inCode_ = inCodeBlock_ = inCell_ = false;
    if (!caret_.Valid()) return;
    const doc::Chunk& chunk = map_->ChunkOf(caret_);
    const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
    const doc::Styles& styles = *map_->Of().flow->styles;
    const doc::Role role = styles.paragraphs[paragraph.style].role;
    inCodeBlock_ = role == doc::Role::Code || role == doc::Role::MathSource;
    inCell_ = role == doc::Role::Cell;
    for (uint32_t i = paragraph.runBegin; i < paragraph.runEnd; i++) {
        const doc::Run& run = chunk.runs[i];
        if (run.begin < caret_.at && caret_.at <= run.end) inCode_ = styles.chars[run.style].code;
    }
    inCode_ = inCode_ || inCodeBlock_;
    for (uint32_t i = paragraph.pieceBegin; i < paragraph.pieceEnd; i++) {
        const doc::Piece& piece = chunk.pieces[i];
        if (!piece.copied || caret_.at < piece.begin || caret_.at > piece.end) continue;
        size_t begin = 0, end = 0;
        if (!map_->SourceRange({caret_.part, caret_.paragraph, piece.begin}, piece.end, begin, end) || caret < begin || caret > end) continue;
        plainBegin_ = begin;
        plainEnd_ = end;
        break;
    }
}

void PageEditor::Sync(ui::Context* ctx) {
    Take();
    while (!queue_.empty() && Current()) {
        Event event = std::move(queue_.front());
        queue_.erase(queue_.begin());
        Do(std::move(event), ctx);
        Take();
    }
}

bool PageEditor::Waiting(Event event) {
    const bool needsMap = event.kind == Event::Kind::Text ? editor_.HasSelection()
                          : event.kind == Event::Kind::Key &&
                                (event.key == rgui::Key::Z || event.key == rgui::Key::Y || event.key == rgui::Key::B || event.key == rgui::Key::I ||
                                 event.key == rgui::Key::U)
                              ? editor_.HasSelection()
                              : true;
    if (queue_.empty() && (Current() || !needsMap)) return false;
    if (queue_.empty() && event.kind == Event::Kind::Key && event.key == rgui::Key::Backspace && event.mods == 0 && !editor_.HasSelection() &&
        plainBegin_ != kNoSource && editor_.Caret() > plainBegin_ && editor_.Caret() <= plainEnd_) {
        // Inside text that shows as it is written the character before goes without a map.
        const size_t at = editor_.Caret(), before = editor_.Buffer().Prev(at);
        if (before > plainBegin_ || inCodeBlock_) {
            editor_.HandleKey(rgui::Key::Backspace, 0, nullptr);
            plainEnd_ -= at - before;
            return true;
        }
    }
    queue_.push_back(std::move(event));
    return true;
}

void PageEditor::Apply(std::vector<Replacement> replacements, size_t anchor, size_t caret) {
    std::sort(replacements.begin(), replacements.end(), [](const Replacement& a, const Replacement& b) { return a.pos < b.pos; });
    editor_.ReplaceAll(std::move(replacements), anchor, caret);
    plainBegin_ = plainEnd_ = editor_.Caret();
    held_.clear();
}

size_t PageEditor::LineStart(size_t at) const {
    const ui::TextBuffer& buffer = editor_.Buffer();
    return buffer.LineStart(buffer.LineOf(at));
}

size_t PageEditor::LineEnd(size_t at) const {
    const ui::TextBuffer& buffer = editor_.Buffer();
    return buffer.LineEnd(buffer.LineOf(at));
}

bool PageEditor::Find(const Position& p, Paragraph& out) const {
    if (!p.Valid() || !map_->ParagraphRange(p, out.begin, out.end)) return false;
    const doc::Chunk& chunk = map_->ChunkOf(p);
    const doc::Paragraph& paragraph = map_->ParagraphOf(p);
    out.at = {p.part, p.paragraph, paragraph.textBegin};
    out.textEnd = paragraph.textEnd;
    out.lineStart = LineStart(out.begin);
    out.prefix = Copy(out.lineStart, out.begin);
    out.style = &map_->Of().flow->styles->paragraphs[paragraph.style];
    out.cell = out.style->role == doc::Role::Cell;
    out.code = out.style->role == doc::Role::Code || out.style->role == doc::Role::MathSource;
    out.item = paragraph.item || paragraph.task;
    out.empty = Plain(chunk.Text(paragraph)).empty();
    return true;
}

PageEditor::Position PageEditor::ParagraphStart(const Position& p) const {
    return {p.part, p.paragraph, map_->ParagraphOf(p).textBegin};
}

// The next paragraph with a place in the document, in reading order; its start.
bool PageEditor::NextParagraph(const Position& p, Position& next) const {
    Position at{p.part, p.paragraph, map_->ParagraphOf(p).textEnd};
    for (;;) {
        const Position to = map_->Next(at);
        if (to == at) return false;
        if (map_->Sourced(to)) {
            next = to;
            return true;
        }
        at = {to.part, to.paragraph, map_->ParagraphOf(to).textEnd};
    }
}

bool PageEditor::PreviousParagraph(const Position& p, Position& previous) const {
    Position at = ParagraphStart(p);
    for (;;) {
        const Position to = map_->Previous(at);
        if (to == at) return false;
        if (map_->Sourced(to)) {
            previous = to;
            return true;
        }
        at = ParagraphStart(to);
    }
}

// ---- moving ---------------------------------------------------------------------------------------------------

void PageEditor::MoveTo(const Position& to, bool extend, float x) {
    if (!to.Valid()) return;
    const size_t source = map_->SourceOf(to);
    if (source == kNoSource) return;
    caret_ = to;
    if (!extend) {
        anchor_ = to;
        anchorSource_ = source;
    }
    editor_.Select(anchorSource_, source);
    caretSource_ = editor_.Caret();
    anchorSource_ = editor_.Anchor();
    x_ = x;
    moves_++;
    std::fill(std::begin(pending_), std::end(pending_), false);
    held_.clear();
    // Take the surroundings again, the place kept: two places of the page may have one offset.
    const Position caret = caret_, anchor = anchor_;
    takenMap_ = nullptr;
    Take();
    caret_ = caret;
    anchor_ = anchor;
    x_ = x;
}

bool PageEditor::Key(rgui::Key key, uint8_t mods, ui::Context* ctx, float view) {
    const bool ctrl = (mods & kModCtrl) != 0, shift = (mods & kModShift) != 0;
    if (mods & (kModAlt | kModSuper)) return false;
    bool mine = false;
    switch (key) {
    case Key::Left: case Key::Right: case Key::Home: case Key::End: case Key::Backspace: case Key::Delete: mine = true; break;
    case Key::Up: case Key::Down: case Key::PageUp: case Key::PageDown: mine = !ctrl; break;
    case Key::Enter: mine = !ctrl; break;
    case Key::Tab: mine = !ctrl; break;
    case Key::Insert: mine = ctrl != shift; break;
    case Key::A: case Key::C: case Key::X: case Key::V: case Key::Y: case Key::B: case Key::I: case Key::U: mine = ctrl && !shift; break;
    case Key::Z: mine = ctrl; break;
    case Key::Digit1: case Key::Digit2: case Key::Digit3: case Key::Digit4: case Key::Digit5: case Key::Digit6: mine = ctrl && !shift; break;
    case Key::Digit7: case Key::Digit8: case Key::Digit9: mine = ctrl && shift; break;
    default: break;
    }
    if (!mine) return false;
    Event event;
    event.kind = Event::Kind::Key;
    event.key = key;
    event.mods = mods;
    event.view = view;
    if (!Waiting(event)) Do(std::move(event), ctx);
    return true;
}

void PageEditor::Do(Event event, ui::Context* ctx) {
    switch (event.kind) {
    case Event::Kind::Text: TypeNow(event.text); return;
    case Event::Kind::Paste: PasteNow(std::move(event.text)); return;
    case Event::Kind::Style: ToggleNow(event.style); return;
    case Event::Kind::Block: SetNow(event.block); return;
    case Event::Kind::Link: SetLinkNow(event.text); return;
    case Event::Kind::Key: break;
    }
    const bool ctrl = (event.mods & kModCtrl) != 0, shift = (event.mods & kModShift) != 0;
    Position begin, end;
    const bool selected = Selection(begin, end);
    // Goes on until a place that belongs to the document.
    const auto step = [&](auto&& go) {
        Position at = caret_;
        for (int tries = 0; tries < 10000; tries++) {
            const Position to = go(at);
            if (to == at) return;
            at = to;
            if (map_->Sourced(at)) {
                MoveTo(at, shift);
                return;
            }
        }
    };
    const auto vertical = [&](int lines) {
        if (!caret_.Valid()) return;
        const doc::LinePlace place = map_->Place(caret_);
        if (!place.Valid()) return;
        const float x = x_ >= 0 ? x_ : map_->X(caret_, place);
        Position at = caret_;
        for (int tries = 0; tries < 200; tries++) {
            const Position to = map_->Vertical(at, x, tries == 0 ? lines : lines < 0 ? -1 : 1);
            if (to == at) return;
            at = to;
            if (map_->Sourced(at)) {
                MoveTo(at, shift, x);
                return;
            }
        }
    };
    switch (event.key) {
    case Key::Left:
        if (selected && !shift) MoveTo(begin, false);
        else step([&](const Position& p) { return ctrl ? map_->PreviousWord(p) : map_->Previous(p); });
        break;
    case Key::Right:
        if (selected && !shift) MoveTo(end, false);
        else step([&](const Position& p) { return ctrl ? map_->NextWord(p) : map_->Next(p); });
        break;
    case Key::Up: vertical(-1); break;
    case Key::Down: vertical(1); break;
    case Key::PageUp:
    case Key::PageDown: {
        const doc::LinePlace place = map_->Place(caret_);
        if (!place.Valid()) break;
        const float line = std::max(4.0f, map_->Of().parts[caret_.part]->lines[place.line].height);
        const int lines = std::max(1, static_cast<int>(event.view / line) - 1);
        vertical(event.key == Key::PageUp ? -lines : lines);
        break;
    }
    case Key::Home:
        if (ctrl) {
            Position first = map_->First();
            if (first.Valid() && !map_->Sourced(first) && !NextParagraph(first, first)) break;
            MoveTo(first, shift);
        } else {
            MoveTo(map_->LineStart(caret_), shift);
        }
        break;
    case Key::End:
        if (ctrl) {
            Position last = map_->Last();
            if (last.Valid() && !map_->Sourced(last) && !PreviousParagraph(last, last)) break;
            MoveTo(last, shift);
        } else {
            MoveTo(map_->LineEnd(caret_), shift);
        }
        break;
    case Key::Backspace: EraseNow(false, ctrl); break;
    case Key::Delete:
        if (shift && !ctrl && selected && ctx) {
            CopySelection(*ctx);
            EraseRange(begin, end);
        } else {
            EraseNow(true, ctrl);
        }
        break;
    case Key::Enter: EnterNow(shift); break;
    case Key::Tab:
        if (inCell_) MoveCell(shift ? -1 : 1);
        else Indent(shift);
        break;
    case Key::Insert:
        if (ctrl && selected && ctx) CopySelection(*ctx);
        else if (shift && ctx) ctx->RequestClipboard(ctx->MakeId("##flowpage"));
        break;
    case Key::A: {
        Position first = map_->First(), last = map_->Last();
        if (!first.Valid() || !last.Valid()) break;
        if (!map_->Sourced(first) && !NextParagraph(first, first)) break;
        if (!map_->Sourced(last) && !PreviousParagraph(last, last)) break;
        MoveTo(first, false);
        MoveTo(last, true);
        break;
    }
    case Key::C:
        if (selected && ctx) CopySelection(*ctx);
        break;
    case Key::X:
        if (selected && ctx) {
            CopySelection(*ctx);
            EraseRange(begin, end);
        }
        break;
    case Key::V:
        if (ctx) ctx->RequestClipboard(ctx->MakeId("##flowpage"));
        break;
    case Key::Z:
        if (shift) editor_.Redo();
        else editor_.Undo();
        break;
    case Key::Y: editor_.Redo(); break;
    case Key::B: ToggleNow(Style::Bold); break;
    case Key::I: ToggleNow(Style::Italic); break;
    case Key::U: ToggleNow(Style::Underline); break;
    case Key::Digit1: case Key::Digit2: case Key::Digit3: case Key::Digit4: case Key::Digit5: case Key::Digit6:
        SetNow(static_cast<Block>(static_cast<int>(Block::Heading1) + static_cast<int>(event.key) - static_cast<int>(Key::Digit1)));
        break;
    case Key::Digit7: SetNow(Block::Numbers); break;
    case Key::Digit8: SetNow(Block::Bullets); break;
    case Key::Digit9: SetNow(Block::Tasks); break;
    default: break;
    }
}

void PageEditor::Press(const Position& p, int clicks, bool extend) {
    if (!Current() || !p.Valid()) return;
    queue_.clear();
    dragging_ = true;
    dragClicks_ = clicks;
    dragBegin_ = dragEnd_ = p;
    if (clicks == 2) {
        map_->Word(p, dragBegin_, dragEnd_);
    } else if (clicks >= 3) {
        dragBegin_ = ParagraphStart(p);
        dragEnd_ = {p.part, p.paragraph, map_->ParagraphOf(p).textEnd};
    }
    if (clicks == 1) {
        MoveTo(p, extend);
        return;
    }
    MoveTo(dragBegin_, false);
    MoveTo(dragEnd_, true);
}

void PageEditor::Drag(const Position& p) {
    if (!dragging_ || !Current() || !p.Valid() || !map_->Sourced(p)) return;
    if (dragClicks_ == 1) {
        if (p != caret_) MoveTo(p, true);
        return;
    }
    Position begin = p, end = p;
    if (dragClicks_ == 2) {
        map_->Word(p, begin, end);
    } else {
        begin = ParagraphStart(p);
        end = {p.part, p.paragraph, map_->ParagraphOf(p).textEnd};
    }
    const bool back = begin < dragBegin_;
    const Position from = back ? dragEnd_ : dragBegin_, to = back ? begin : std::max(end, dragEnd_);
    if (from == anchor_ && to == caret_) return;
    MoveTo(from, false);
    MoveTo(to, true);
}

// ---- typing ----------------------------------------------------------------------------------------------------

void PageEditor::Type(std::string_view text) {
    if (text.empty()) return;
    Event event;
    event.kind = Event::Kind::Text;
    event.text = std::string(text);
    if (!Waiting(event)) Do(std::move(event), nullptr);
}

void PageEditor::Around(size_t at, size_t& begin, size_t& end) const {
    const size_t lineStart = LineStart(at), lineEnd = LineEnd(at);
    if (inCell_) {
        const std::string line = Copy(lineStart, lineEnd);
        const size_t in = at - lineStart;
        const auto edge = [&](size_t i) { return line[i] == '|' && (i == 0 || line[i - 1] != '\\'); };
        size_t from = in, to = in;
        while (from > 0 && !edge(from - 1)) from--;
        while (to < line.size() && !edge(to)) to++;
        while (from < in && Blank(line[from])) from++;
        while (to > in && Blank(line[to - 1])) to--;
        begin = lineStart + from;
        end = lineStart + to;
        return;
    }
    const std::string head = Copy(lineStart, std::min(at, lineStart + ui::markdown::kLinePrefixBytes));
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(head);
    size_t content = prefix.markerEnd;
    while (content < head.size() && Blank(head[content])) content++;
    size_t hashes = 0;
    while (content + hashes < head.size() && head[content + hashes] == '#') hashes++;
    if (hashes > 0 && hashes <= 6 && content + hashes < head.size() && Blank(head[content + hashes])) {
        content += hashes;
        while (content < head.size() && Blank(head[content])) content++;
    }
    begin = lineStart + content;
    end = lineEnd;
}

std::string PageEditor::Written(size_t at, std::string_view text, size_t& back) const {
    back = 0;
    std::string typed(text);
    if (inCodeBlock_) return typed;
    if (inCell_) {
        // "|" ends a cell wherever it stands, in code too.
        for (size_t i = 0; i < typed.size(); i++) {
            if (typed[i] == '|') typed.insert(i++, "\\");
        }
    }
    if (inCode_) return typed;
    size_t begin = 0, end = 0;
    Around(at, begin, end);
    if (begin > at || end - begin > kMaxChecked) return typed;
    const std::string before = Copy(begin, at), after = Copy(at, end);
    // Letters among text without syntax are nothing but letters.
    const auto syntax = [](std::string_view s) { return s.find_first_of("*_~`[]<>&\\$") != std::string_view::npos; };
    const bool letters = std::all_of(text.begin(), text.end(), [](char c) { return !Punctuation(c) && !Digit(c); });
    if (letters && !syntax(before) && !syntax(after)) return typed;

    // What the line shows with a letter in place of the text says where the text is to show.
    std::string wanted = doc::InlineText(before + std::string(kStand) + after);
    const size_t stand = wanted.find(kStand);
    if (stand == std::string::npos) return typed;   // in an address or an attribute, which is not text of the page
    wanted.replace(stand, kStand.size(), text);
    const bool block = StartsBlock(before + after);
    const auto shows = [&](const std::string& head, const std::string& piece) {
        const std::string line = head + piece + after;
        return doc::InlineText(line) == wanted && (block || !StartsBlock(line));
    };
    if (obsidian_ && text.size() == 1 && !before.empty() && before.back() == text[0] && (text[0] == '=' || text[0] == '%' || text[0] == '[')) {
        return "\\" + typed;
    }
    if (shows(before, typed)) return typed;
    std::string escaped;
    for (const char c : text) escaped += Escaped(c);
    if (shows(before, escaped)) return escaped;
    if (!before.empty() && Punctuation(before.back())) {
        const std::string last = Escaped(before.back());
        for (const std::string* const piece : {&typed, &escaped}) {
            if (!shows(before.substr(0, before.size() - 1) + last, *piece)) continue;
            back = 1;
            return last + *piece;
        }
    }
    // The text ends something begun before it: that beginning is written as text.
    static constexpr struct {
        char close, open;
    } kPairs[] = {{'`', '`'}, {'>', '<'}, {';', '&'}, {'~', '~'}, {'*', '*'}, {'_', '_'}, {')', '['}, {']', '['}, {'$', '$'}};
    for (const auto& pair : kPairs) {
        if (text.back() != pair.close) continue;
        std::string head = before;
        for (size_t i = head.size(); i-- > 0;) {
            if (head[i] != pair.open || (i > 0 && head[i - 1] == '\\')) continue;
            head.replace(i, 1, Escaped(pair.open));
            const size_t replaced = before.size() - i;
            for (const std::string* const piece : {&typed, &escaped}) {
                if (!shows(head, *piece)) continue;
                back = replaced;
                return head.substr(i) + *piece;
            }
            if (replaced > 256) break;
        }
    }
    if (block != StartsBlock(before + typed + after)) return escaped;
    return typed;
}

// "# ", "- ", "1. ", "> " and "[ ] " typed at a paragraph's start make the block they mean.
bool PageEditor::AutoBlock(size_t at) {
    if (inCode_ || inCell_) return false;
    const size_t lineStart = LineStart(at);
    if (at - lineStart > ui::markdown::kLinePrefixBytes) return false;
    const std::string head = Copy(lineStart, at);
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(head);
    std::string marker;
    for (const char c : head.substr(prefix.markerEnd)) {
        if (c != '\\') marker += c;
    }
    size_t lead = 0;
    while (lead < marker.size() && Blank(marker[lead])) lead++;
    marker.erase(0, lead);
    if (marker.empty() || marker.size() > 10) return false;
    // Not on a line that goes on from the one above.
    if (!prefix.list && lineStart > 0) {
        const std::string above = Copy(LineStart(lineStart - 1), lineStart - 1);
        const size_t text = ui::markdown::ParseLinePrefix(above).quoteEnd;
        if (!AllBlank(std::string_view(above).substr(text)) && !StartsBlock(std::string_view(above).substr(text))) return false;
    }
    std::string block;
    const bool hashes = marker.size() <= 6 && marker.find_first_not_of('#') == std::string::npos;
    size_t digits = 0;
    while (digits < marker.size() && Digit(marker[digits])) digits++;
    if (marker == "[]" || marker == "[ ]" || marker == "[x]" || marker == "[X]") {
        const std::string box = marker == "[]" ? "[ ] " : marker + " ";
        if (prefix.task) return false;
        block = prefix.list ? box : "- " + box;
    } else if (prefix.list) {
        return false;
    } else if (hashes) {
        block = marker + " ";
    } else if (marker == "-" || marker == "*" || marker == "+") {
        block = "- ";
    } else if (marker == ">") {
        block = "> ";
    } else if (digits > 0 && digits <= 9 && digits + 1 == marker.size() && (marker.back() == '.' || marker.back() == ')')) {
        block = marker + " ";
    } else {
        return false;
    }
    const size_t from = lineStart + prefix.markerEnd;
    Apply({{from, at - from, block}}, from + block.size());
    return true;
}

void PageEditor::TypeNow(std::string_view text) {
    Position begin, end;
    if (Current() && Selection(begin, end)) EraseRange(begin, end);
    const size_t at = editor_.Caret();
    const bool spaces = AllBlank(text);
    if (text == " " && AutoBlock(at)) return;
    if (std::any_of(std::begin(pending_), std::end(pending_), [](bool on) { return on; }) && TypeStyled(text)) return;
    if (!held_.empty() && at > heldAt_ + held_.size() && AllBlank(Copy(heldAt_ + held_.size(), at))) {
        if (spaces) {
            editor_.HandleText(text);
            return;
        }
        // The style goes on over the space: its end moves behind the new text.
        const std::string between = Copy(heldAt_ + held_.size(), at), delimiters = held_;
        const size_t from = heldAt_, caret = from + between.size() + text.size();
        Apply({{from, at - from, between + std::string(text) + delimiters}}, caret);
        plainBegin_ = from;
        plainEnd_ = caret;
        return;
    }
    held_.clear();
    if (spaces && !inCode_) {
        // A space is no part of a style's edge: it goes outside the delimiters.
        size_t from = 0, to = 0;
        Around(at, from, to);
        if (from <= at && to - from <= kMaxChecked) {
            const std::string before = Copy(from, at), after = Copy(at, to);
            const auto delimiter = [](char c) { return c == '*' || c == '_' || c == '~'; };
            size_t closing = 0, opening = 0;
            while (closing < after.size() && delimiter(after[closing])) closing++;
            while (opening < before.size() && delimiter(before[before.size() - 1 - opening])) opening++;
            const std::string shown = doc::InlineText(before + after);
            const bool atEnd = closing > 0 && !before.empty() && !Blank(before.back()) && Plain(doc::InlineText(before + " " + after)) != Plain(shown);
            const bool atStart = opening > 0 && !after.empty() && Plain(doc::InlineText(before + " " + after)) != Plain(shown);
            if (atEnd) {
                const std::string delimiters = after.substr(0, closing);
                // Styles turned off end here; the others go on with the next word.
                bool off = false;
                for (int i = 0; i < 3 + 1; i++) {
                    if (!pending_[i] || !caret_.Valid() || !map_ || !Styled(caret_, caret_.at, static_cast<Style>(i))) continue;
                    pending_[i] = false;
                    off = true;
                }
                Apply({{at + closing, 0, std::string(text)}}, at + closing + text.size());
                if (off) return;
                held_ = delimiters;
                heldAt_ = at;
                return;
            }
            if (atStart) {
                Apply({{at - opening, 0, std::string(text)}}, at + text.size());
                return;
            }
        }
    }
    size_t back = 0;
    const std::string written = Written(at, text, back);
    const bool plain = back == 0 && written == text;
    if (back > 0) {
        Apply({{at - back, back, written}}, at - back + written.size());
    } else {
        const size_t from = plainBegin_, to = plainEnd_;
        editor_.HandleText(written);
        if (plain && from != kNoSource && at >= from && at <= to) {
            plainBegin_ = from;
            plainEnd_ = to + written.size();
        } else {
            plainBegin_ = plainEnd_ = editor_.Caret();
        }
    }
}

// Text typed after a style was turned on or off at the caret.
bool PageEditor::TypeStyled(std::string_view text) {
    if (AllBlank(text)) return false;   // the first word takes the style
    std::string open, close;
    bool turned = false;
    const size_t at = editor_.Caret();
    size_t target = at;
    const std::string after = Copy(at, std::min(LineEnd(at), at + 16));
    for (int i = 0; i < 5; i++) {
        if (!pending_[i]) continue;
        pending_[i] = false;
        const Style style = static_cast<Style>(i);
        const bool on = caret_.Valid() && map_ && Styled(caret_, caret_.at, style);
        if (!on) {
            open += Delimiter(style, false);
            close = Delimiter(style, true) + close;
            turned = true;
            continue;
        }
        // Off: the text goes behind the style's end, or between two parts of it.
        const std::string_view end = Delimiter(style, true);
        const size_t found = after.find(end);
        if (found != std::string::npos && after.substr(0, found).find_first_not_of("*_~`") == std::string::npos) {
            target = std::max(target, at + found + end.size());
        } else {
            open += Delimiter(style, true);
            close = Delimiter(style, false) + close;
        }
        turned = true;
    }
    if (!turned) return false;
    std::string escaped;
    for (const char c : text) {
        if (std::string_view("*_~`[]<>&\\$").find(c) != std::string_view::npos && !inCode_) escaped += Escaped(c);
        else escaped += c;
    }
    Apply({{target, 0, open + escaped + close}}, target + open.size() + escaped.size());
    return true;
}

// ---- what a paragraph says ------------------------------------------------------------------------------------------

bool PageEditor::Styled(const Position& p, uint32_t at, Style style) const {
    const doc::Chunk& chunk = map_->ChunkOf(p);
    const doc::Paragraph& paragraph = map_->ParagraphOf(p);
    const doc::Styles& styles = *map_->Of().flow->styles;
    const doc::CharStyle& base = styles.chars[styles.paragraphs[paragraph.style].mark];
    // The character before the place, or at a paragraph's start the first.
    for (uint32_t i = paragraph.runBegin; i < paragraph.runEnd; i++) {
        const doc::Run& run = chunk.runs[i];
        const bool here = at == paragraph.textBegin ? run.begin == at : run.begin < at && at <= run.end;
        if (!here) continue;
        const doc::CharStyle& look = styles.chars[run.style];
        switch (style) {
        case Style::Bold: return look.bold && !base.bold;
        case Style::Italic: return look.italic && !base.italic;
        case Style::Underline: return look.underline && run.link == kNone;
        case Style::Strike: return look.strike;
        case Style::Code: return look.code;
        }
    }
    return false;
}

// The text [from, to) of a paragraph in spans of one style, what is no text as it is written.
std::vector<doc::InlineSpan> PageEditor::Spans(const Paragraph& p, uint32_t from, uint32_t to) const {
    std::vector<doc::InlineSpan> spans;
    const doc::Chunk& chunk = map_->ChunkOf(p.at);
    const doc::Paragraph& paragraph = map_->ParagraphOf(p.at);
    const doc::Styles& styles = *map_->Of().flow->styles;
    const doc::CharStyle& base = styles.chars[p.style->mark];
    // The targets of links as they are written, which the page has only of those that lead somewhere: "[" and
    // "](target)" lie between the pieces of text.
    std::vector<std::string> links(paragraph.pieceEnd - paragraph.pieceBegin);
    size_t open = std::string::npos, last = p.begin;
    for (uint32_t k = 0; k <= links.size(); k++) {
        size_t begin = p.end, end = p.end;
        if (k < links.size()) {
            const doc::Piece& piece = chunk.pieces[paragraph.pieceBegin + k];
            if (!map_->SourceRange({p.at.part, p.at.paragraph, piece.begin}, piece.end, begin, end)) continue;
        }
        const std::string gap = Copy(last, std::max(last, begin));
        last = end;
        const size_t close = gap.find("](");
        if (close != std::string::npos && open != std::string::npos) {
            int depth = 1;
            size_t stop = close + 2;
            for (; stop < gap.size() && depth > 0; stop++) depth += gap[stop] == '(' ? 1 : gap[stop] == ')' ? -1 : 0;
            if (depth == 0) {
                for (size_t i = open; i < k; i++) links[i] = gap.substr(close + 2, stop - close - 3);
            }
            open = std::string::npos;
        }
        const size_t bracket = gap.find('[', close == std::string::npos ? 0 : close + 2);
        if (bracket != std::string::npos && (bracket == 0 || gap[bracket - 1] != '!')) open = k;
    }
    for (uint32_t i = paragraph.runBegin; i < paragraph.runEnd; i++) {
        const doc::Run& run = chunk.runs[i];
        const doc::CharStyle& look = styles.chars[run.style];
        doc::InlineSpan like;
        like.bold = look.bold && !base.bold;
        like.italic = look.italic && !base.italic;
        like.strike = look.strike;
        like.underline = look.underline && run.link == kNone;
        like.code = look.code;
        like.mark = look.mark;
        like.script = look.script;
        for (uint32_t k = paragraph.pieceBegin; k < paragraph.pieceEnd; k++) {
            const doc::Piece& piece = chunk.pieces[k];
            const uint32_t a = std::max({piece.begin, run.begin, from}), b = std::min({piece.end, run.end, to});
            if (a >= b) continue;
            doc::InlineSpan span = like;
            const std::string_view text = chunk.Text(a, b);
            span.link = links[k - paragraph.pieceBegin];
            if (span.link.empty() && run.link != kNone) {
                // By a reference; an address that stands for itself links itself again.
                const doc::Link& link = chunk.links[run.link];
                const std::string_view target = chunk.Text(link.begin, link.end);
                if (target != chunk.Text(run.begin, run.end) && target.find(chunk.Text(run.begin, run.end)) == std::string_view::npos) span.link = target;
            }
            size_t begin = 0, end = 0;
            const bool known = map_->SourceRange({p.at.part, p.at.paragraph, a}, b, begin, end);
            const bool line = !piece.copied && known && Copy(begin, end).find('\n') != std::string::npos;
            if (run.kind != doc::Run::Kind::Text || line) {
                span = doc::InlineSpan();
                span.raw = true;
                span.text = known ? Copy(begin, end) : std::string(" ");
            } else {
                span.text = std::string(text);
            }
            // Neighbours of one style are one span.
            const auto alike = [](const doc::InlineSpan& x, const doc::InlineSpan& y) {
                return !x.raw && !y.raw && x.bold == y.bold && x.italic == y.italic && x.strike == y.strike && x.underline == y.underline &&
                       x.code == y.code && x.mark == y.mark && x.script == y.script && x.link == y.link;
            };
            if (!spans.empty() && alike(spans.back(), span)) spans.back().text += span.text;
            else spans.push_back(std::move(span));
        }
    }
    return spans;
}

std::string PageEditor::Written(const std::vector<doc::InlineSpan>& spans, const Paragraph& p) const {
    const doc::InlinePlace place = p.cell ? doc::InlinePlace::Cell
                                   : p.style->role == doc::Role::Heading ? doc::InlinePlace::Heading : doc::InlinePlace::Line;
    return doc::InlineMarkdown(spans, place, obsidian_);
}

// ---- Enter -----------------------------------------------------------------------------------------------------------

// Splits a paragraph at the caret with `between`, styles and links ended before it and taken up again after it.
void PageEditor::SplitAt(const Paragraph& p, const std::string& between) {
    const size_t at = editor_.Caret();
    const doc::Chunk& chunk = map_->ChunkOf(caret_);
    const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
    const doc::CharStyle& base = map_->Of().flow->styles->chars[p.style->mark];
    bool inside = false;
    for (uint32_t i = paragraph.runBegin; i < paragraph.runEnd; i++) {
        const doc::Run& run = chunk.runs[i];
        if (run.begin >= caret_.at || run.end <= caret_.at) continue;
        const doc::CharStyle& look = map_->Of().flow->styles->chars[run.style];
        inside = run.link != kNone || look.bold != base.bold || look.italic != base.italic || look.strike || look.underline || look.code || look.mark ||
                 look.script != 0;
    }
    if (!inside && !p.code && at > p.begin && at < p.end) {
        // A link the page does not show as one.
        inside = Plain(doc::InlineText(OneLine(Copy(p.begin, at))) + doc::InlineText(OneLine(Copy(at, p.end)))) !=
                 Plain(doc::InlineText(OneLine(Copy(p.begin, p.end))));
    }
    if (inside && !p.code) {
        const std::string head = Written(Spans(p, p.at.at, caret_.at), p), tail = Written(Spans(p, caret_.at, p.textEnd), p);
        Apply({{p.begin, p.end - p.begin, head + between + tail}}, p.begin + head.size() + between.size());
        return;
    }
    size_t from = std::clamp(at, p.begin, p.end), to = from;
    if (!p.code) {
        // The spaces at the split end no line and start none.
        while (from > p.begin && Blank(editor_.Buffer().At(from - 1))) from--;
        while (to < p.end && Blank(editor_.Buffer().At(to))) to++;
        // At a style's end the split goes behind its delimiters, at its start before them.
        const std::string rest = Copy(to, std::min(p.end, to + 64));
        size_t closing = rest.find_first_not_of("*_~");
        if (closing == std::string::npos) closing = rest.size();
        if (closing > 0 && (to + closing == p.end || Blank(rest[closing])) && from == at) from = to = to + closing;
    }
    Apply({{from, to - from, between}}, from + between.size());
}

void PageEditor::EnterNow(bool soft) {
    Position begin, end;
    if (Selection(begin, end)) {
        EraseRange(begin, end);
        Event again;
        again.key = Key::Enter;
        again.mods = soft ? kModShift : 0;
        queue_.insert(queue_.begin(), again);
        return;
    }
    Paragraph p;
    if (!Find(caret_, p)) return;
    if (p.cell) {
        SplitAt(p, "<br>");
        return;
    }
    if (p.code) {
        // An empty last line after another one leaves the block.
        Position previous, next;
        Paragraph above, below;
        const bool hasAbove = PreviousParagraph(caret_, previous) && Find(previous, above) && above.code && above.end + p.prefix.size() + 1 == p.begin;
        const bool hasBelow = NextParagraph(caret_, next) && Find(next, below) && below.code && p.end + below.prefix.size() + 1 == below.begin;
        if (p.empty && hasAbove && !hasBelow) {
            // Behind the closing fence, when there is one, or right here for indented code.
            const size_t line = LineEnd(p.begin);
            size_t after = line;
            std::string fence = line < editor_.Buffer().Size() ? Copy(line + 1, LineEnd(line + 1)) : std::string();
            const size_t mark = fence.find_first_not_of(" \t>");
            const bool fenced = mark != std::string::npos && (fence.compare(mark, 3, "```") == 0 || fence.compare(mark, 3, "~~~") == 0);
            if (fenced) after = LineEnd(line + 1);
            const std::string container = Continuation(fenced ? fence.substr(0, mark) : std::string());
            const size_t gone = p.begin - above.end;   // the empty line
            const std::string opened = "\n" + TrimmedEnd(container) + "\n" + container;
            if (fenced) Apply({{above.end, gone, ""}, {after, 0, opened}}, after - gone + opened.size());
            else Apply({{above.end, line - above.end, opened}}, above.end + opened.size());
            return;
        }
        SplitAt(p, "\n" + (AllBlank(p.prefix) || p.prefix.find('>') != std::string::npos ? p.prefix : std::string()));
        return;
    }
    const std::string continuation = Continuation(p.prefix);
    const bool heading = p.style->role == doc::Role::Heading;
    if (soft) {
        SplitAt(p, heading ? "<br>" : "  \n" + continuation);
        return;
    }
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(p.prefix);
    if (prefix.list) {
        if (p.empty) {
            RemoveMarker(p);
            return;
        }
        std::string marker = "\n" + p.prefix.substr(0, prefix.quoteEnd + prefix.indent);
        if (prefix.ordered) marker += std::to_string(prefix.number + 1);
        marker += prefix.bullet;
        marker += ' ';
        if (prefix.task) marker += "[ ] ";
        // The numbers after it move up by one: Markdown shows them as they are written.
        std::vector<std::pair<size_t, size_t>> numbers;
        if (prefix.ordered) {
            uint64_t expected = prefix.number + 1;
            for (size_t line = LineEnd(p.end); line < editor_.Buffer().Size() && numbers.size() < 1000;) {
                const size_t start = line + 1, stop = LineEnd(start);
                line = stop;
                const std::string text = Copy(start, std::min(stop, start + ui::markdown::kLinePrefixBytes));
                const ui::markdown::LinePrefix other = ui::markdown::ParseLinePrefix(text);
                if (AllBlank(std::string_view(text).substr(other.quoteEnd))) continue;
                if (other.list && other.quoteEnd == prefix.quoteEnd && other.indent == prefix.indent) {
                    if (!other.ordered || other.number != expected) break;
                    const size_t digits = std::to_string(other.number).size();
                    if (Digit(text[other.quoteEnd + other.indent + digits - 1])) numbers.emplace_back(start + other.quoteEnd + other.indent, digits);
                    expected++;
                    continue;
                }
                if (text.find_first_not_of(" \t", other.quoteEnd) <= prefix.quoteEnd + prefix.indent) break;
            }
        }
        if (numbers.empty()) {
            SplitAt(p, marker);
            return;
        }
        // In one step with the split.
        const size_t at = std::clamp(editor_.Caret(), p.begin, p.end);
        std::vector<Replacement> edits;
        size_t to = at;
        while (to < p.end && Blank(editor_.Buffer().At(to))) to++;
        edits.push_back({at, to - at, marker});
        for (size_t i = 0; i < numbers.size(); i++) edits.push_back({numbers[i].first, numbers[i].second, std::to_string(prefix.number + 2 + i)});
        Apply(std::move(edits), at + marker.size());
        return;
    }
    if (p.empty && prefix.quote) {
        RemoveMarker(p);
        return;
    }
    // "---" on a line of its own is a rule.
    const std::string shown = Plain(map_->ChunkOf(caret_).Text(map_->ParagraphOf(caret_)));
    if (!heading && (shown == "---" || shown == "***" || shown == "___") && caret_.at == p.textEnd) {
        const std::string text = "---\n" + TrimmedEnd(continuation) + "\n" + continuation;
        Apply({{p.begin, p.end - p.begin, text}}, p.begin + text.size());
        return;
    }
    if (!heading && shown.compare(0, 3, "```") == 0 && caret_.at == p.textEnd && shown.find('`', 3) == std::string::npos) {
        const std::string text = shown + "\n" + continuation;
        Apply({{p.begin, p.end - p.begin, text + "\n" + continuation + "```"}}, p.begin + text.size());
        return;
    }
    std::string between = "\n" + TrimmedEnd(continuation) + "\n" + continuation;
    if (heading && caret_.at == p.textEnd) {
        // Behind the heading's whole line, or the line under it.
        size_t after = LineEnd(p.end);
        const bool atx = p.prefix.find('#') != std::string::npos;
        if (!atx && after < editor_.Buffer().Size()) after = LineEnd(after + 1);
        if (after < editor_.Buffer().Size() && !AllBlank(Copy(after + 1, LineEnd(after + 1)))) between += "\n";
        const size_t caret = after + between.size() - (between.back() == '\n' && between.size() > 2 + 2 * continuation.size() ? 1 : 0);
        Apply({{after, 0, between}}, caret);
        return;
    }
    if (caret_.at == p.textEnd) {
        // An empty paragraph lies between blank lines.
        const size_t line = LineEnd(p.end);
        if (line < editor_.Buffer().Size()) {
            const std::string next = Copy(line + 1, LineEnd(line + 1));
            if (!AllBlank(std::string_view(next).substr(ui::markdown::ParseLinePrefix(next).quoteEnd))) {
                const size_t at = p.end;
                Apply({{at, 0, between + "\n" + TrimmedEnd(continuation)}}, at + between.size());
                return;
            }
        }
    }
    SplitAt(p, between);
}

// ---- erasing -----------------------------------------------------------------------------------------------------------

// Takes the list marker, the heading's or a quote's off a paragraph; false when it has none.
bool PageEditor::RemoveMarker(const Paragraph& p) {
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(p.prefix);
    const auto blankAt = [&](size_t from) {
        const std::string line = Copy(from, LineEnd(from));
        return AllBlank(std::string_view(line).substr(ui::markdown::ParseLinePrefix(line).quoteEnd));
    };
    const size_t size = editor_.Buffer().Size();
    if (p.style->role == doc::Role::Heading && !prefix.list) {
        std::vector<Replacement> edits;
        const size_t hash = p.prefix.find('#');
        if (hash != std::string::npos) {
            edits.push_back({p.lineStart + hash, p.begin - p.lineStart - hash, ""});
            edits.push_back({p.end, LineEnd(p.end) - p.end, ""});   // a closing "##"
        } else {
            const size_t line = LineEnd(p.end);
            if (line < size) edits.push_back({line, LineEnd(line + 1) - line, ""});   // the line under it
        }
        const size_t caret = p.lineStart + (hash != std::string::npos ? hash : p.prefix.size());
        Apply(std::move(edits), caret);
        return true;
    }
    if (prefix.list) {
        if (prefix.indent >= 2) return Indent(true);
        // The item becomes a paragraph, set off from the items around it.
        const std::string quotes = p.prefix.substr(0, prefix.quoteEnd);
        const size_t from = p.lineStart + prefix.quoteEnd;
        std::string before;
        if (p.lineStart > 0 && !blankAt(LineStart(p.lineStart - 1))) before = "\n" + quotes;
        std::vector<Replacement> edits;
        edits.push_back({from, p.begin - from, before});
        // Its other lines lose their indentation.
        const size_t width = p.begin - from;
        for (size_t line = LineEnd(p.begin); line < p.end; line = LineEnd(line + 1)) {
            size_t blanks = 0;
            const size_t start = line + 1 + prefix.quoteEnd;
            while (blanks < width && start + blanks < p.end && Blank(editor_.Buffer().At(start + blanks))) blanks++;
            edits.push_back({start, blanks, ""});
        }
        const size_t line = LineEnd(p.end);
        if (line < size && !blankAt(line + 1)) edits.push_back({line, 0, "\n" + TrimmedEnd(quotes)});
        Apply(std::move(edits), from + before.size());
        return true;
    }
    if (prefix.quote) {
        // One level of quotation off each of its lines.
        std::vector<Replacement> edits;
        size_t caret = p.begin;
        for (size_t start = p.lineStart;; start = LineEnd(start) + 1) {
            const std::string line = Copy(start, std::min(LineEnd(start), start + ui::markdown::kLinePrefixBytes));
            const size_t mark = line.find_first_not_of(" \t");
            if (mark != std::string::npos && line[mark] == '>') {
                size_t length = mark + 1;
                if (length < line.size() && Blank(line[length])) length++;
                std::string with;
                if (start == p.lineStart && start > 0 && !blankAt(LineStart(start - 1))) with = "\n";
                if (start == p.lineStart) caret = caret - length + with.size();
                edits.push_back({start, length, with});
            }
            if (LineEnd(start) >= p.end) break;
        }
        const size_t line = LineEnd(p.end);
        if (line < size && !blankAt(line + 1)) edits.push_back({line, 0, "\n"});
        Apply(std::move(edits), caret);
        return true;
    }
    return false;
}

// Puts `second` behind `first`, the paragraph before it.
void PageEditor::Join(const Paragraph& first, const Paragraph& second) {
    const doc::Role role = first.style->role;
    const auto after = [&] { MoveTo({first.at.part, first.at.paragraph, first.textEnd}, false); };
    if (first.cell || second.cell || first.code != second.code || role == doc::Role::Figure || second.style->role == doc::Role::Figure) {
        // An empty paragraph beside them goes, else the caret only moves over.
        if (second.empty && !second.cell && !second.code) {
            size_t from = second.lineStart;
            while (from > 0 && Blank(editor_.Buffer().At(from - 1))) from--;
            if (from > 0) from--;
            Apply({{from, second.end - from, ""}}, std::min(from, map_->SourceOf({first.at.part, first.at.paragraph, first.textEnd})));
        } else {
            after();
        }
        return;
    }
    if (role == doc::Role::Rule) {
        // The rule above goes.
        size_t to = LineEnd(first.end) + 1;
        while (to < second.lineStart && AllBlank(Copy(to, LineEnd(to)))) to = LineEnd(to) + 1;
        const size_t from = first.lineStart;
        to = std::min(to, second.lineStart);
        Apply({{from, to - from, ""}}, second.begin - (to - from));
        return;
    }
    if (first.end > second.begin) return;
    // Something between them that shows no paragraph, as a page break: it goes first.
    if (!first.code) {
        for (size_t line = LineEnd(first.end); line < second.lineStart;) {
            const size_t start = line + 1, stop = LineEnd(start);
            line = stop;
            if (start >= second.lineStart) break;
            const std::string text = Copy(start, stop);
            const std::string_view content = std::string_view(text).substr(ui::markdown::ParseLinePrefix(text).quoteEnd);
            if (AllBlank(content) || content.find_first_not_of("=- \t") == std::string_view::npos) continue;
            Apply({{start, stop - start, ""}}, second.begin - (stop - start));
            return;
        }
    }
    std::vector<Replacement> edits;
    std::string tail = Copy(second.begin, second.end);
    if (role == doc::Role::Heading) {
        tail = OneLine(tail);
        const size_t hash = first.prefix.find('#');
        if (hash == std::string::npos) edits.push_back({first.begin, 0, std::string(first.style->level, '#') + " "});
    }
    const std::string head = Copy(first.begin, first.end);
    // Styles that would touch are written anew.
    if (!first.code && Plain(doc::InlineText(OneLine(head + tail))) != Plain(doc::InlineText(OneLine(head)) + doc::InlineText(OneLine(tail)))) {
        std::vector<doc::InlineSpan> spans = Spans(first, first.at.at, first.textEnd);
        const std::string start = Written(spans, first);
        for (doc::InlineSpan& span : Spans(second, second.at.at, second.textEnd)) spans.push_back(std::move(span));
        std::string text = Written(spans, first);
        if (role == doc::Role::Heading) text = OneLine(text);
        edits.push_back({first.begin, second.end - first.begin, text});
        const size_t shift = edits.size() > 1 ? edits[0].text.size() : 0;
        Apply(std::move(edits), first.begin + shift + std::min(start.size(), text.size()));
        return;
    }
    const size_t shift = edits.empty() ? 0 : edits[0].text.size();
    edits.push_back({first.end, second.end - first.end, tail});
    Apply(std::move(edits), first.end + shift);
}

void PageEditor::EraseNow(bool forward, bool word) {
    Position begin, end;
    if (Selection(begin, end)) {
        EraseRange(begin, end);
        return;
    }
    Paragraph p;
    if (!Find(caret_, p)) return;
    if (!p.empty) {
        const Position to = forward ? (word ? map_->NextWord(caret_) : map_->Next(caret_)) : (word ? map_->PreviousWord(caret_) : map_->Previous(caret_));
        if (to.part == caret_.part && to.paragraph == caret_.paragraph && to != caret_) {
            // What stands before a paragraph's own text (a task's box, a heading's number) is not to erase.
            size_t from = 0, stop = 0;
            const Position left = std::min(to, caret_), right = std::max(to, caret_);
            if (map_->SourceRange(left, right.at, from, stop)) {
                EraseRange(left, right);
                return;
            }
            if (forward) {
                MoveTo(to, false);
                EraseNow(true, word);
                return;
            }
        }
    }
    Position other;
    Paragraph q;
    if (forward) {
        if (!NextParagraph(caret_, other) || !Find(other, q)) return;
        if (p.empty && !p.cell && !p.code && !q.cell && q.lineStart > p.lineStart) {
            // The empty paragraph goes, the next one stays what it is.
            const size_t from = p.lineStart, gone = q.lineStart - from;
            Apply({{from, gone, ""}}, q.begin - gone);
            return;
        }
        Join(p, q);
        return;
    }
    if (RemoveMarker(p)) return;
    if (!PreviousParagraph(caret_, other) || !Find(other, q)) return;
    Join(q, p);
}

// Takes [from, to) of the page's text out of the document.
void PageEditor::EraseRange(const Position& from, const Position& to) {
    Paragraph a, b;
    if (!Find(from, a) || !Find(to, b)) return;
    const doc::Chunk& chunk = map_->ChunkOf(from);
    const auto textOf = [&](const Paragraph& p, uint32_t begin, uint32_t end) {
        // Only the document's own text.
        std::string out;
        const doc::Chunk& c = map_->ChunkOf(p.at);
        const doc::Paragraph& paragraph = map_->ParagraphOf(p.at);
        for (uint32_t i = paragraph.pieceBegin; i < paragraph.pieceEnd; i++) {
            const uint32_t x = std::max(c.pieces[i].begin, begin), y = std::min(c.pieces[i].end, end);
            if (x < y) out += c.Text(x, y);
        }
        return out;
    };
    const auto safe = [](std::string line) {
        // What is left must not start a block it was no part of.
        const size_t text = line.find_first_not_of(" \t");
        if (text == std::string::npos || !StartsBlock(line)) return line;
        size_t at = text;
        while (at < line.size() && Digit(line[at])) at++;
        return line.insert(at, "\\");
    };
    if (from.part == to.part && from.paragraph == to.paragraph) {
        size_t begin = 0, end = 0;
        if (!map_->SourceRange(from, to.at, begin, end)) return;
        if (a.code) {
            Apply({{begin, end - begin, ""}}, begin);
            return;
        }
        const std::string wanted = Plain(textOf(a, chunk.paragraphs[from.paragraph].textBegin, from.at) + textOf(a, to.at, a.textEnd));
        // The simplest edit that shows it: the text alone, with the delimiters that would be left without text,
        // or the paragraph written anew.
        const bool startedBlock = StartsBlock(OneLine(Copy(a.begin, a.end)));
        for (int widen = 0; widen < 8; widen++) {
            const std::string head = Copy(a.begin, begin), tail = Copy(end, a.end);
            const std::string line = OneLine(head + tail);
            // A link or an element left without text shows nothing, but is there.
            const bool hollow = !head.empty() && ((head.back() == '[' && tail.compare(0, 2, "](") == 0) || (head.back() == '>' && tail.compare(0, 2, "</") == 0));
            if (!hollow && Plain(doc::InlineText(line)) == wanted && (startedBlock || a.cell || !StartsBlock(line))) {
                // Two spaces that would meet become one, at the paragraph's edges none.
                Apply({{begin, end - begin, ""}}, begin);
                return;
            }
            if (head.empty() || tail.empty()) break;
            const char open = head.back(), close = tail.front();
            if (open == close && std::string_view("*_~`").find(open) != std::string_view::npos) {
                begin--;
                end++;
                continue;
            }
            // "<u></u>" and the like, "[](address)".
            if (open == '>' && close == '<') {
                const size_t tag = head.rfind('<'), closed = tail.find('>');
                if (tag != std::string::npos && closed != std::string::npos) {
                    begin = a.begin + tag;
                    end += closed + 1;
                    continue;
                }
            }
            if (open == '[' && tail.compare(0, 2, "](") == 0 && tail.find(')') != std::string::npos) {
                begin--;
                end += tail.find(')') + 1;
                continue;
            }
            break;
        }
        std::vector<doc::InlineSpan> spans = Spans(a, a.at.at, from.at);
        const size_t caret = Written(spans, a).size();
        for (doc::InlineSpan& span : Spans(a, to.at, a.textEnd)) spans.push_back(std::move(span));
        std::string text = Written(spans, a);
        if (!a.cell) text = safe(std::move(text));
        Apply({{a.begin, a.end - a.begin, text}}, a.begin + std::min(caret, text.size()));
        return;
    }

    // Whole paragraphs, from one's start to another's: their lines go, the last one stays as it is.
    if (!a.cell && !b.cell && !a.code && !b.code && from.at == a.at.at && to.at == b.at.at && b.lineStart >= a.lineStart) {
        Apply({{a.lineStart, b.lineStart - a.lineStart, ""}}, a.lineStart + b.prefix.size());
        return;
    }
    if (a.cell || b.cell || a.code || b.code) {
        // Tables keep their cells and code its fences: each paragraph loses its part, those wholly inside go.
        std::vector<Replacement> edits;
        size_t caret = map_->SourceOf(from);
        Position at = from;
        for (;;) {
            Paragraph p;
            if (!Find(at, p)) break;
            const bool last = at.part == to.part && at.paragraph == to.paragraph;
            const uint32_t stop = last ? to.at : p.textEnd;
            size_t begin = 0, end = 0;
            const bool any = map_->SourceRange(at, stop, begin, end);
            const bool whole = at.at == p.at.at && !last && !p.cell && !p.code && !(at == from);
            if (whole) {
                begin = p.lineStart;
                end = std::min(LineEnd(p.end) + 1, editor_.Buffer().Size());
            } else if (p.code && !last && !(at == from)) {
                begin = p.lineStart;   // a line of code with its end
                end = std::min(LineEnd(p.end) + 1, editor_.Buffer().Size());
            }
            if ((any || whole || end > begin) && end > begin && (edits.empty() || edits.back().pos + edits.back().len <= begin)) {
                edits.push_back({begin, end - begin, ""});
            }
            Position next;
            if (last || !NextParagraph(at, next) || to < next) break;
            at = next;
        }
        Apply(std::move(edits), caret);
        return;
    }
    // The first paragraph goes on with the rest of the last one.
    std::vector<doc::InlineSpan> spans = Spans(a, a.at.at, from.at);
    const std::string start = Written(spans, a);
    const std::string head = Copy(a.begin, std::max(a.begin, map_->SourceOf(from)));
    size_t tailAt = b.end, tailEnd = b.end;
    map_->SourceRange(to, b.textEnd, tailAt, tailEnd);
    std::string tail = Copy(tailAt, b.end);
    const bool flat = a.style->role == doc::Role::Heading;
    if (flat) tail = OneLine(tail);
    const std::string wanted = Plain(textOf(a, a.at.at, from.at) + textOf(b, to.at, b.textEnd));
    const std::string line = OneLine(head + tail);
    if (Plain(doc::InlineText(line)) == wanted && !StartsBlock(line)) {
        const size_t begin = a.begin + head.size();
        Apply({{begin, b.end - begin, tail}}, begin);
        return;
    }
    for (doc::InlineSpan& span : Spans(b, to.at, b.textEnd)) spans.push_back(std::move(span));
    std::string text = Written(spans, a);
    if (flat) text = OneLine(text);
    text = safe(std::move(text));
    Apply({{a.begin, b.end - a.begin, text}}, a.begin + std::min(start.size(), text.size()));
}

// ---- clipboard ---------------------------------------------------------------------------------------------------------

void PageEditor::CopySelection(ui::Context& ctx) {
    Position begin, end;
    if (!Selection(begin, end)) return;
    std::string text;
    Position at = begin;
    bool first = true, cell = false;
    for (;;) {
        const doc::Chunk& chunk = map_->ChunkOf(at);
        const doc::Paragraph& paragraph = map_->ParagraphOf(at);
        const bool last = at.part == end.part && at.paragraph == end.paragraph;
        const bool inCell = map_->Of().flow->styles->paragraphs[paragraph.style].role == doc::Role::Cell;
        if (!first) text += cell && inCell ? '\t' : '\n';
        first = false;
        cell = inCell;
        text += chunk.Text(at.at, last ? end.at : paragraph.textEnd);
        const Position next = last ? at : map_->Next({at.part, at.paragraph, paragraph.textEnd});
        if (last || end < next || next.paragraph == at.paragraph) break;
        at = next;
    }
    // Objects and ghosts are no text elsewhere.
    for (const std::string_view gone : {std::string_view(doc::kObject, doc::kObjectBytes), kGhost}) {
        for (size_t i = text.find(gone); i != std::string::npos; i = text.find(gone, i)) text.erase(i, gone.size());
    }
    const size_t from = std::min(editor_.Caret(), editor_.Anchor()), to = std::max(editor_.Caret(), editor_.Anchor());
    copiedMarkdown_ = Copy(from, to);
    copied_ = text;
    ctx.SetClipboardText(std::move(text));
}

void PageEditor::Paste(std::string text) {
    if (text.empty()) return;
    Event event;
    event.kind = Event::Kind::Paste;
    event.text = std::move(text);
    if (!Waiting(event)) Do(std::move(event), nullptr);
}

void PageEditor::PasteNow(std::string text) {
    Position begin, end;
    if (Selection(begin, end)) EraseRange(begin, end);
    text = text == copied_ && !copied_.empty() ? copiedMarkdown_ : ui::NormalizeEditorText(text);
    const size_t at = editor_.Caret();
    if (text.find('\n') != std::string::npos) {
        // Lines go on in the block the caret is in.
        std::string line = "\n";
        if (inCell_) {
            line = "<br>";
        } else {
            const std::string head = Copy(LineStart(at), std::min(at, LineStart(at) + ui::markdown::kLinePrefixBytes));
            const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(head);
            line += inCodeBlock_ ? head.substr(0, head.find_first_not_of(" \t>") == std::string::npos ? head.size() : head.find_first_not_of(" \t>"))
                                 : Continuation(head.substr(0, prefix.markerEnd));
        }
        if (line != "\n") {
            std::string lines;
            for (const char c : text) {
                if (c == '\n') lines += line;
                else lines += c;
            }
            text = std::move(lines);
        }
    }
    Apply({{at, 0, text}}, at + text.size());
}

// ---- styles --------------------------------------------------------------------------------------------------------------

void PageEditor::Toggle(Style style) {
    Event event;
    event.kind = Event::Kind::Style;
    event.style = style;
    if (!Waiting(event)) Do(std::move(event), nullptr);
}

void PageEditor::ToggleNow(Style style) {
    Position begin, end;
    if (!Selection(begin, end)) {
        if (!inCodeBlock_) pending_[static_cast<int>(style)] = !pending_[static_cast<int>(style)];
        return;
    }
    // The selected parts of the paragraphs, without the spaces at their ends.
    struct Part {
        Paragraph p;
        uint32_t from, to;
    };
    std::vector<Part> parts;
    for (Position at = begin;;) {
        Paragraph p;
        const bool last = at.part == end.part && at.paragraph == end.paragraph;
        if (Find(at, p) && !p.code) {
            const std::string& text = map_->ChunkOf(at).text;
            uint32_t from = at.at, to = last ? end.at : p.textEnd;
            while (from < to && text[from] == ' ') from++;
            while (to > from && text[to - 1] == ' ') to--;
            if (from < to) parts.push_back({p, from, to});
        }
        Position next;
        if (last || !NextParagraph(at, next) || end < next) break;
        at = next;
    }
    if (parts.empty()) return;
    // On, unless all of it has the style.
    bool all = true;
    for (const Part& part : parts) {
        const doc::Chunk& chunk = map_->ChunkOf(part.p.at);
        const doc::Paragraph& paragraph = map_->ParagraphOf(part.p.at);
        for (uint32_t i = paragraph.runBegin; i < paragraph.runEnd && all; i++) {
            const doc::Run& run = chunk.runs[i];
            const uint32_t a = std::max(run.begin, part.from), b = std::min(run.end, part.to);
            if (a < b && run.kind == doc::Run::Kind::Text && !AllBlank(chunk.Text(a, b))) all = Styled(part.p.at, b, style);
        }
    }
    const bool on = !all;
    std::vector<Replacement> edits;
    size_t anchor = 0, caret = 0;
    std::ptrdiff_t shift = 0;
    for (size_t i = 0; i < parts.size(); i++) {
        const Part& part = parts[i];
        size_t from = 0, to = 0;
        if (!map_->SourceRange({part.p.at.part, part.p.at.paragraph, part.from}, part.to, from, to)) continue;
        const std::string head = Copy(part.p.begin, from), middle = Copy(from, to), tail = Copy(to, part.p.end);
        const std::string shown = Plain(doc::InlineText(OneLine(head + middle + tail)));
        const std::string open = Delimiter(style, false), close = Delimiter(style, true);
        std::vector<Replacement> made;
        size_t first = 0, last = 0;   // the text's new place
        // Around it, when it has no styles of its own there; off again when the delimiters lie around it.
        const bool bare = middle.find_first_of("*_~`<[") == std::string::npos;
        const auto keeps = [&](const std::string& line) { return Plain(doc::InlineText(OneLine(line))) == shown; };
        if (on && bare && keeps(head + open + middle + close + tail)) {
            made = {{from, 0, open}, {to, 0, close}};
            first = from + open.size();
            last = to + open.size();
        } else if (!on && head.size() >= open.size() && head.compare(head.size() - open.size(), open.size(), open) == 0 &&
                   tail.compare(0, close.size(), close) == 0 &&
                   (style != Style::Italic || (head.size() < 2 || head[head.size() - 2] != '*' || head.compare(std::max<size_t>(head.size(), 3) - 3, 3, "***") == 0)) &&
                   keeps(head.substr(0, head.size() - open.size()) + middle + tail.substr(close.size()))) {
            made = {{from - open.size(), open.size(), ""}, {to, close.size(), ""}};
            first = from - open.size();
            last = to - open.size();
        } else {
            // The paragraph written anew.
            std::vector<doc::InlineSpan> spans = Spans(part.p, part.p.at.at, part.from);
            const std::string start = Written(spans, part.p);
            for (doc::InlineSpan& span : Spans(part.p, part.from, part.to)) {
                if (!span.raw) Flag(span, style) = on;
                spans.push_back(std::move(span));
            }
            const std::string upTo = Written(spans, part.p);
            for (doc::InlineSpan& span : Spans(part.p, part.to, part.p.textEnd)) spans.push_back(std::move(span));
            const std::string text = Written(spans, part.p);
            made = {{part.p.begin, part.p.end - part.p.begin, text}};
            first = part.p.begin + std::min(start.size(), text.size());
            last = part.p.begin + std::min(upTo.size(), text.size());
            // Inside the delimiters rather than before them.
            const std::string_view written = text;
            size_t into = first - part.p.begin, out = last - part.p.begin;
            while (into < written.size() && std::string_view("*_~`").find(written[into]) != std::string_view::npos) into++;
            while (out > into && std::string_view("*_~`").find(written[out - 1]) != std::string_view::npos) out--;
            first = part.p.begin + into;
            last = part.p.begin + out;
        }
        if (i == 0) anchor = static_cast<size_t>(static_cast<std::ptrdiff_t>(first) + shift);
        caret = static_cast<size_t>(static_cast<std::ptrdiff_t>(last) + shift);
        for (Replacement& edit : made) {
            shift += static_cast<std::ptrdiff_t>(edit.text.size()) - static_cast<std::ptrdiff_t>(edit.len);
            edits.push_back(std::move(edit));
        }
    }
    if (caret_ < anchor_) std::swap(anchor, caret);
    Apply(std::move(edits), anchor, caret);
}

std::string PageEditor::LinkTarget() const {
    if (!Current() || !caret_.Valid()) return {};
    const doc::Chunk& chunk = map_->ChunkOf(caret_);
    const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
    for (uint32_t i = paragraph.runBegin; i < paragraph.runEnd; i++) {
        const doc::Run& run = chunk.runs[i];
        if (run.link == kNone || caret_.at < run.begin || caret_.at > run.end) continue;
        Paragraph p;
        if (!Find(caret_, p)) return {};
        for (const doc::InlineSpan& span : Spans(p, run.begin, run.end)) {
            if (!span.link.empty()) return span.link;
        }
    }
    return {};
}

void PageEditor::SetLink(std::string_view target) {
    Event event;
    event.kind = Event::Kind::Link;
    event.text = std::string(target);
    if (!Waiting(event)) Do(std::move(event), nullptr);
}

void PageEditor::SetLinkNow(std::string_view target) {
    Position begin, end;
    Paragraph p;
    if (!Find(caret_, p) || p.code) return;
    if (!Selection(begin, end)) {
        // The link the caret is in, else a new one of its address.
        const doc::Chunk& chunk = map_->ChunkOf(caret_);
        const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
        uint32_t from = kNone, to = 0, link = kNone;
        for (uint32_t i = paragraph.runBegin; i < paragraph.runEnd; i++) {
            const doc::Run& run = chunk.runs[i];
            if (link == kNone && run.link != kNone && caret_.at >= run.begin && caret_.at <= run.end) link = run.link;
        }
        for (uint32_t i = paragraph.runBegin; i < paragraph.runEnd && link != kNone; i++) {
            const doc::Run& run = chunk.runs[i];
            if (run.link != link) continue;
            if (from == kNone) from = run.begin;
            to = run.end;
        }
        if (from == kNone) {
            if (target.empty()) return;
            const std::string text = "[" + std::string(target) + "](" + std::string(target) + ")";
            Apply({{editor_.Caret(), 0, text}}, editor_.Caret() + text.size());
            return;
        }
        begin = {caret_.part, caret_.paragraph, from};
        end = {caret_.part, caret_.paragraph, to};
    }
    if (begin.part != end.part || begin.paragraph != end.paragraph) end = {begin.part, begin.paragraph, map_->ParagraphOf(begin).textEnd};
    if (!Find(begin, p)) return;
    std::vector<doc::InlineSpan> spans = Spans(p, p.at.at, begin.at);
    const std::string start = Written(spans, p);
    for (doc::InlineSpan& span : Spans(p, begin.at, end.at)) {
        if (!span.raw) span.link = std::string(target);
        spans.push_back(std::move(span));
    }
    for (doc::InlineSpan& span : Spans(p, end.at, p.textEnd)) spans.push_back(std::move(span));
    const std::string text = Written(spans, p);
    size_t caret = std::min(start.size(), text.size());
    if (caret < text.size() && text[caret] == '[') caret++;
    Apply({{p.begin, p.end - p.begin, text}}, p.begin + caret);
}

PageEditor::State PageEditor::StateAt() const {
    State state;
    if (!map_ || !caret_.Valid() || takenMap_ != map_.get()) return state;
    const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
    const doc::ParagraphStyle& style = map_->Of().flow->styles->paragraphs[paragraph.style];
    state.editable = map_->Sourced(caret_);
    Position begin, end;
    const Position at = Selection(begin, end) ? end : caret_;
    for (int i = 0; i < 5; i++) state.styles[i] = Styled(at, at.at, static_cast<Style>(i)) != pending_[i];
    const doc::Chunk& chunk = map_->ChunkOf(caret_);
    for (uint32_t i = paragraph.runBegin; i < paragraph.runEnd; i++) {
        const doc::Run& run = chunk.runs[i];
        if (run.link != kNone && caret_.at > run.begin && caret_.at <= run.end) state.link = true;
    }
    if (style.role == doc::Role::Heading) state.block = static_cast<Block>(static_cast<int>(Block::Heading1) + std::clamp<int>(style.level, 1, 6) - 1);
    else if (style.role == doc::Role::Quote) state.block = Block::Quote;
    else if (style.role == doc::Role::Code || style.role == doc::Role::MathSource) state.block = Block::Code;
    else if (paragraph.task) state.block = Block::Tasks;
    else if (paragraph.list != kNone) {
        const std::vector<doc::ListDefinition>& lists = map_->Of().flow->lists;
        const bool ordered = paragraph.list < lists.size() && paragraph.listLevel < lists[paragraph.list].levels.size() &&
                             lists[paragraph.list].levels[paragraph.listLevel].ordered;
        state.block = ordered ? Block::Numbers : Block::Bullets;
    }
    return state;
}

// ---- blocks ---------------------------------------------------------------------------------------------------------------

void PageEditor::Set(Block block) {
    Event event;
    event.kind = Event::Kind::Block;
    event.block = block;
    if (!Waiting(event)) Do(std::move(event), nullptr);
}

void PageEditor::SetNow(Block block) {
    Position begin, end;
    if (!Selection(begin, end)) begin = end = caret_;
    if (!begin.Valid()) return;
    std::vector<Paragraph> paragraphs;
    for (Position at = begin;;) {
        Paragraph p;
        const bool last = at.part == end.part && at.paragraph == end.paragraph;
        if (Find(at, p) && !p.cell && p.style->role != doc::Role::Rule && p.style->role != doc::Role::Figure) paragraphs.push_back(std::move(p));
        Position next;
        if (last || !NextParagraph(at, next) || end < next) break;
        at = next;
    }
    if (paragraphs.empty()) return;
    const auto kindOf = [&](const Paragraph& p) {
        const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(p.prefix);
        if (p.code) return Block::Code;
        if (p.style->role == doc::Role::Heading) return static_cast<Block>(static_cast<int>(Block::Heading1) + std::clamp<int>(p.style->level, 1, 6) - 1);
        if (prefix.list) return prefix.task ? Block::Tasks : prefix.ordered ? Block::Numbers : Block::Bullets;
        return prefix.quote ? Block::Quote : Block::Body;
    };
    // The same block again takes it off.
    if (std::all_of(paragraphs.begin(), paragraphs.end(), [&](const Paragraph& p) { return kindOf(p) == block; })) block = Block::Body;
    if (block == Block::Body && std::all_of(paragraphs.begin(), paragraphs.end(), [&](const Paragraph& p) { return kindOf(p) == Block::Body; })) return;
    const bool code = std::all_of(paragraphs.begin(), paragraphs.end(), [](const Paragraph& p) { return p.code; });
    if (code != std::any_of(paragraphs.begin(), paragraphs.end(), [](const Paragraph& p) { return p.code; })) return;   // code and text together

    // The first container's quotes and indentation stay for all of them; the rest is written anew.
    const Paragraph& first = paragraphs.front();
    const Paragraph& final = paragraphs.back();
    const ui::markdown::LinePrefix lead = ui::markdown::ParseLinePrefix(first.prefix);
    size_t outer = lead.quoteEnd;
    if (block == Block::Body && !lead.list && lead.quote && first.style->role != doc::Role::Heading && !code) {
        outer = 0;   // out of the quote
    }
    std::string container = first.prefix.substr(0, outer);
    if (lead.list) container.append(lead.indent, ' ');
    size_t from = first.lineStart, to = std::max(LineEnd(final.end), final.end);
    if (code) {
        // With the fences around them.
        if (from > 0) {
            const std::string above = Copy(LineStart(from - 1), from - 1);
            const size_t mark = above.find_first_not_of(" \t>-*+0123456789.");
            if (mark != std::string::npos && (above.compare(mark, 3, "```") == 0 || above.compare(mark, 3, "~~~") == 0)) from = LineStart(from - 1);
        }
        if (to < editor_.Buffer().Size()) {
            const std::string below = Copy(to + 1, LineEnd(to + 1));
            const size_t mark = below.find_first_not_of(" \t>");
            if (mark != std::string::npos && (below.compare(mark, 3, "```") == 0 || below.compare(mark, 3, "~~~") == 0)) to = LineEnd(to + 1);
        }
        const std::string head = Copy(from, LineEnd(from));
        container = head.substr(0, std::min(head.find_first_not_of(" \t>"), head.size()));
    } else if (final.style->role == doc::Role::Heading && final.prefix.find('#') == std::string::npos && to < editor_.Buffer().Size()) {
        to = LineEnd(to + 1);   // the line under it
    }
    const std::string blank = TrimmedEnd(container);
    std::string text;
    size_t caret = 0;
    const size_t source = editor_.Caret();
    int number = 1;
    if (block == Block::Code) text = "```\n";
    for (size_t i = 0; i < paragraphs.size(); i++) {
        const Paragraph& p = paragraphs[i];
        const bool list = block == Block::Bullets || block == Block::Numbers || block == Block::Tasks;
        std::string marker, rest = container;
        if (list) {
            marker = block == Block::Numbers ? std::to_string(number++) + ". " : block == Block::Tasks ? "- [ ] " : "- ";
            rest += std::string(block == Block::Numbers ? marker.size() : 2, ' ');
        } else if (block == Block::Quote) {
            marker = "> ";
            rest += "> ";
        } else if (block >= Block::Heading1 && block <= Block::Heading6) {
            marker = std::string(static_cast<size_t>(block) - static_cast<size_t>(Block::Heading1) + 1, '#') + " ";
        }
        std::string content;
        if (block == Block::Code) {
            content = std::string(map_->ChunkOf(p.at).Text(p.at.at, p.textEnd));
        } else if (code) {
            std::vector<doc::InlineSpan> spans(1);
            spans[0].text = std::string(map_->ChunkOf(p.at).Text(p.at.at, p.textEnd));
            content = Written(spans, p);
        } else {
            content = Copy(p.begin, p.end);
        }
        for (size_t ghost = content.find(kGhost); ghost != std::string::npos; ghost = content.find(kGhost)) content.erase(ghost, kGhost.size());
        // Its lines go on in the new container; a heading has only one.
        if (content.find('\n') != std::string::npos) {
            if (block >= Block::Heading1 && block <= Block::Heading6) {
                content = OneLine(content);
            } else {
                std::string lines;
                const size_t old = Continuation(p.prefix).size();
                for (size_t at = 0; at < content.size(); at++) {
                    lines += content[at];
                    if (content[at] != '\n') continue;
                    lines += rest;
                    size_t skip = 0;
                    while (skip < old && at + 1 < content.size() && (Blank(content[at + 1]) || content[at + 1] == '>')) {
                        at++;
                        skip++;
                    }
                }
                content = std::move(lines);
            }
        }
        if (i > 0) {
            if (block == Block::Code || list || (code && block == Block::Body)) text += "\n";
            else if (block == Block::Quote) text += "\n" + blank + ">\n";
            else text += "\n" + blank + "\n";
        }
        if (block != Block::Code || !blank.empty()) text += container;
        text += marker;
        if (source >= p.begin && source <= p.end) caret = text.size() + std::min(source - p.begin, content.size());
        text += content;
    }
    if (block == Block::Code) text += "\n" + container + "```";
    if (block == Block::Code) text.insert(0, container);
    // Set off from what is around it.
    if (from > 0) {
        const std::string above = Copy(LineStart(from - 1), from - 1);
        const std::string_view content = std::string_view(above).substr(std::min(outer, above.size()));
        if (!AllBlank(content) && !(ui::markdown::ParseLinePrefix(above).list && lead.list && block != Block::Body)) {
            text.insert(0, blank + "\n");
            caret += blank.size() + 1;
        }
    }
    if (to < editor_.Buffer().Size()) {
        const std::string below = Copy(to + 1, LineEnd(to + 1));
        if (!AllBlank(std::string_view(below).substr(std::min(outer, below.size()))) &&
            !(ui::markdown::ParseLinePrefix(below).list && lead.list && block != Block::Body)) {
            text += "\n" + blank;
        }
    }
    if (block == Block::Code) caret += container.size();
    Apply({{from, to - from, text}}, from + std::min(caret, text.size()));
}

// Moves the list items of the selection, with what is in them, one level in or out.
bool PageEditor::Indent(bool outdent) {
    Position begin, end;
    if (!Selection(begin, end)) begin = end = caret_;
    Paragraph first;
    if (!Find(begin, first)) return false;
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(first.prefix);
    if (!prefix.list || (outdent && prefix.indent == 0)) return false;
    // To the text of the item above, or of the item it is in.
    size_t step = 0;
    bool found = false;
    for (size_t line = first.lineStart; line > 0 && !found;) {
        line = LineStart(line - 1);
        const std::string above = Copy(line, std::min(LineEnd(line), line + ui::markdown::kLinePrefixBytes));
        const ui::markdown::LinePrefix other = ui::markdown::ParseLinePrefix(above);
        if (!other.list) {
            if (AllBlank(above) || Blank(above[0])) continue;
            break;
        }
        const size_t text = Continuation(above.substr(0, other.markerEnd)).size() - other.quoteEnd;
        if (!outdent && other.indent <= prefix.indent) {
            if (text <= prefix.indent) break;   // already as deep as the item above allows
            step = text - prefix.indent;
            found = true;
        } else if (outdent && other.indent < prefix.indent) {
            step = prefix.indent - other.indent;
            found = true;
        }
    }
    if (!found) {
        if (!outdent) return false;
        step = prefix.indent;
    }
    size_t last = first.end;
    Paragraph final;
    if (Find(end, final)) last = std::max(last, final.end);
    std::vector<Replacement> edits;
    const size_t caret = editor_.Caret(), anchor = editor_.Anchor();
    std::ptrdiff_t caretShift = 0, anchorShift = 0;
    for (size_t line = first.lineStart; line <= editor_.Buffer().Size();) {
        const size_t stop = LineEnd(line);
        const std::string text = Copy(line, std::min(stop, line + ui::markdown::kLinePrefixBytes));
        const ui::markdown::LinePrefix other = ui::markdown::ParseLinePrefix(text);
        const size_t lead = std::min(text.find_first_not_of(" \t", other.quoteEnd), text.size());
        const bool blank = lead == text.size();
        // Past the selection only what the last item holds goes with it.
        if (line > last && !blank && lead - std::min(lead, other.quoteEnd) <= prefix.indent) break;
        if (line > last && blank && stop >= editor_.Buffer().Size()) break;
        if (!blank) {
            const size_t at = line + other.quoteEnd;
            const size_t have = lead - other.quoteEnd;
            const size_t gone = outdent ? std::min(step, have) : 0;
            edits.push_back({at, gone, outdent ? std::string() : std::string(step, ' ')});
            const std::ptrdiff_t change = outdent ? -static_cast<std::ptrdiff_t>(gone) : static_cast<std::ptrdiff_t>(step);
            if (at <= caret) caretShift += change;
            if (at <= anchor) anchorShift += change;
        }
        if (stop >= editor_.Buffer().Size()) break;
        line = stop + 1;
    }
    Apply(std::move(edits), static_cast<size_t>(static_cast<std::ptrdiff_t>(anchor) + anchorShift),
          static_cast<size_t>(static_cast<std::ptrdiff_t>(caret) + caretShift));
    return true;
}

bool PageEditor::ToggleTask(const Position& p) {
    if (!Current() || !p.Valid() || !map_->ParagraphOf(p).task) return false;
    Paragraph task;
    if (!Find(p, task)) return false;
    const size_t box = task.prefix.rfind('[');
    if (box == std::string::npos || box + 2 >= task.prefix.size() || task.prefix[box + 2] != ']') return false;
    const size_t caret = editor_.Caret(), anchor = editor_.Anchor();
    Apply({{task.lineStart + box + 1, 1, task.prefix[box + 1] == ' ' ? "x" : " "}}, anchor, caret);
    return true;
}

bool PageEditor::MoveCell(int by) {
    if (!Current() || !caret_.Valid() || !inCell_) return false;
    Position at = caret_;
    Paragraph here;
    if (!Find(at, here)) return false;
    for (;;) {
        Position next;
        if (!(by > 0 ? NextParagraph(at, next) : PreviousParagraph(at, next))) break;
        Paragraph p;
        if (!Find(next, p) || !p.cell || p.lineStart == kNoSource) break;
        // Another table starts after a blank line.
        if (by > 0 && Copy(LineEnd(here.end), p.lineStart).find("\n\n") != std::string::npos) break;
        MoveTo(ParagraphStart(next), false);
        return true;
    }
    if (by < 0) return false;
    // Behind the last cell: another row like this one, empty.
    const size_t line = LineEnd(here.end);
    const std::string row = Copy(here.lineStart, line);
    size_t cells = 0;
    for (size_t i = 0; i < row.size(); i++) cells += row[i] == '|' && (i == 0 || row[i - 1] != '\\');
    const size_t mark = row.find_first_not_of(" \t>");
    const bool edged = mark != std::string::npos && row[mark] == '|';
    if (edged && cells > 0) cells--;
    else cells++;
    std::string text = "\n" + row.substr(0, std::min(mark, row.size()));
    text += "|";
    for (size_t i = 0; i < std::max<size_t>(cells, 1); i++) text += "  |";
    Apply({{line, 0, text}}, line + text.find('|') + 2);
    return true;
}

} // namespace rgui
