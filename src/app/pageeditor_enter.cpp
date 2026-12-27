// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace rgui {

using doc::kNone;
using namespace pagemarkdown;

// Where a paragraph ends with the marks that end a heading's line, or the line under it.
size_t PageEditor::EndOf(const Paragraph& p) const {
    if (p.style->role != doc::Role::Heading) return p.end;
    const size_t line = LineEnd(p.end);
    if (p.prefix.find('#') != std::string::npos || line >= editor_.Buffer().Size()) return line;
    return LineEnd(line + 1);
}

// The page's own text [from, to) of a paragraph, without what the document does not have; a missing picture as one
// that is there.
std::string PageEditor::TextOf(const Paragraph& p, uint32_t from, uint32_t to) const {
    std::string out;
    const doc::Chunk& chunk = map_->ChunkOf(p.at);
    const doc::Paragraph& paragraph = map_->ParagraphOf(p.at);
    for (uint32_t i = paragraph.pieceBegin; i < paragraph.pieceEnd; i++) {
        const doc::Piece& piece = chunk.pieces[i];
        const uint32_t begin = std::max(piece.begin, from), end = std::min(piece.end, to);
        if (begin >= end) continue;
        const bool same = i > paragraph.pieceBegin && !piece.copied && !chunk.pieces[i - 1].copied && chunk.pieces[i - 1].source == piece.source;
        if (const std::string source = PieceSource(p, piece); IsPicture(source) || IsFormula(source)) out.append(doc::kObject, same ? 0 : doc::kObjectBytes);
        else out += chunk.Text(begin, end);
    }
    return out;
}

// Whether `text` in place of a paragraph's content would start another block, with what stands behind it on its line, or
// be a caption; or a line in it would.
bool PageEditor::Blocks(const Paragraph& p, std::string_view text) const {
    if (text.empty()) return false;
    if ((!p.led && StartsBlock(p.followed ? std::string(text) + Copy(p.end, LineEnd(p.end)) : std::string(text))) || (IsCaption(text) && BesideCode(p)) || NamesCaption(text)) return true;
    const std::string container = text.find('\n') != std::string_view::npos ? Continuation(p.prefix) : std::string();
    for (size_t at = text.find('\n'); at != std::string_view::npos; at = text.find('\n', at + 1)) {
        std::string_view line = text.substr(at + 1, text.find('\n', at + 1) - at - 1);
        line.remove_prefix(static_cast<size_t>(std::mismatch(line.begin(), line.end(), container.begin(), container.end()).first - line.begin()));
        if (StartsBlock(line, true)) return true;
    }
    return false;
}

// What sets an empty paragraph behind `between` off from a line right below `p` that is none of it.
std::string PageEditor::Below(const Paragraph& p, const std::string& between) const {
    const size_t line = LineEnd(p.end);
    if (p.cell || p.followed || p.style->role == doc::Role::Heading || between[0] != '\n' || !AllBlank(between.substr(between.find_last_of("\n>") + 1)) || line >= editor_.Buffer().Size() || !AllBlank(Copy(p.end, line))) return {};
    return AllBlank(Copy(line + 1, LineEnd(line + 1))) ? std::string() : "\n" + TrimmedEnd(Continuation(p.prefix));
}

// A paragraph split at the caret, as SplitAt was asked to, and what its two parts are to be.
struct PageEditor::Split {
    const Paragraph& p;
    const std::string& between;
    const std::string& first;
    const std::string& last;
    std::vector<Replacement> edits;
    std::string head{}, tail{};   // what they show
    doc::InlinePlace tailPlace = doc::InlinePlace::Line;   // what is behind a heading's split is a paragraph
    std::string marker{};       // of the item that begins with the second
    bool heading = false;
    bool atx = false;           // one behind "#"
    bool soft = false;          // `between` is a line break, the parts stay one paragraph
    bool own = false;           // the first is on a line below the others of its sentence
    bool block = false;         // what stands there begins a block as it is
};

// Splits a paragraph at the caret with `between`, styles and links ended before it and taken up again after it;
// `edits` are made with it. `first` and `last`, Markdown, stand before and behind that, one with the text there.
void PageEditor::SplitAt(const Paragraph& p, const std::string& between, std::vector<Replacement> edits, const std::string& first, const std::string& last) {
    Split split{p, between, first, last, std::move(edits)};
    split.heading = p.style->role == doc::Role::Heading;
    split.atx = p.prefix.find('#') != std::string::npos;
    split.soft = between.compare(0, 3, "  \n") == 0;
    split.own = p.led && AllBlank(Copy(LineStart(p.begin), p.begin));
    split.block = p.empty || StartsBlock(OneLine(Copy(p.begin, p.end)));
    split.marker = between.substr(std::min(between.find_last_of("\n>") + 1, between.size()));
    split.tailPlace = split.heading && between != "<br>" ? doc::InlinePlace::Line : p.Place();
    split.head = Plain(TextOf(p, p.at.at, caret_.at) + Shown(first, p.Place()));
    split.tail = Plain(Shown(last, split.tailPlace) + TextOf(p, caret_.at, p.textEnd));
    if (!StyledAcross(p) && SplitPlainly(split)) return;
    if (split.heading && !first.empty() && Reading(p, Copy(p.begin, std::clamp(editor_.Caret(), p.begin, p.end)) + first) != split.head) return;   // no brackets set off a reference there
    if (between == "<br>" || (split.soft && first.empty() && last.empty() && !p.led)) BreakLine(p, between);
    else SplitAnew(split);
}

// Whether a style or a link goes on over the caret, which is in `p`.
bool PageEditor::StyledAcross(const Paragraph& p) const {
    const doc::Chunk& chunk = map_->ChunkOf(caret_);
    const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
    const doc::CharStyle base = Base(p);
    const auto traits = [&](const doc::Run& run) {
        const doc::CharStyle& look = map_->Of().flow->styles->chars[run.style];
        return (run.link != kNone ? 1 : 0) | (look.bold != base.bold ? 2 : 0) | (look.italic != base.italic ? 4 : 0) | (look.strike ? 8 : 0) |
               (look.underline ? 16 : 0) | (look.code ? 32 : 0) | (look.mark ? 64 : 0) | (look.script != 0 ? 128 : 0);
    };
    int left = 0, right = 0;
    for (uint32_t i = paragraph.runBegin; i < paragraph.runEnd; i++) {
        const doc::Run& run = chunk.runs[i];
        if (run.begin < caret_.at && caret_.at <= run.end) left = traits(run);
        if (run.begin <= caret_.at && caret_.at < run.end) right = traits(run);
    }
    return (left & right) != 0;
}

// Whether the last line of `head`, the first part as it is written, reads as something else where it ends now: as the line
// under a heading, or with its marker as a rule.
bool PageEditor::LastLineTurns(const Split& split, const std::string& head) {
    const Paragraph& p = split.p;
    if (p.whole) return false;   // a formula's own lines
    const size_t line = head.rfind('\n');
    if (line == std::string::npos) return !p.cell && p.item && IsRule(Marker(p) + head);
    const size_t text = head.find_first_not_of(" \t>", line + 1);
    return text != std::string::npos && StartsBlock(head.substr(text) + (split.between[0] == ' ' ? " " : ""), true);
}

// Whether `head` begins a block, by itself or with what stands behind it now: with the space of a line break a mark alone
// would begin an item, and a colon a caption.
bool PageEditor::BeginsBlock(const Split& split, const std::string& head) const {
    return StartsBlock(head, split.own) || (split.soft && (NoMark(head) != head || (IsCaption(head + " ") && BesideCode(split.p)))) || (LoneDash(head) && BelowItem(split.p));
}

// Behind the delimiters at `at` that end styles there.
size_t PageEditor::BehindEnds(size_t at, size_t end) const {
    const std::string rest = Copy(at, std::min(end, at + 64));
    size_t behind = 0;
    for (;;) {
        behind = rest.find_first_not_of("*_~", behind);
        if (behind == std::string::npos) return at + rest.size();
        const size_t close = rest.compare(behind, 2, "</") == 0 ? rest.find('>', behind) : std::string::npos;
        if (close == std::string::npos) return at + behind;
        behind = close + 1;
    }
}

// Splits with the text on both sides left as it is written; false when that does not say it.
bool PageEditor::SplitPlainly(Split& split) {
    const Paragraph& p = split.p;
    const ui::TextBuffer& buffer = editor_.Buffer();
    const size_t at = std::clamp(editor_.Caret(), p.begin, p.end);
    // At the edges of what shows, the delimiters stay with it; else here, or behind those that end a style here.
    const size_t here = split.tail.empty() ? p.end : split.head.empty() ? p.begin : at;
    for (const size_t from : {here, BehindEnds(at, p.end), at}) {
        // The spaces at the split end no line and start none.
        size_t stop = from, start = from;
        while (stop > p.begin && Blank(buffer.At(stop - 1))) stop--;
        while (start < p.end && Blank(buffer.At(start))) start++;
        // A line that ends there ends with the split: the next one is what the new paragraph begins with.
        if (start < p.end && buffer.At(start) == '\n') {
            const std::string next = Copy(start + 1, LineEnd(start + 1));
            start += 1 + std::min(next.find_first_not_of(" \t", ui::markdown::ParseLinePrefix(next).quoteEnd), next.size());
        }
        while (p.followed && split.edits.empty() && start >= p.end && start < buffer.Size() && Blank(buffer.At(start))) start++;   // up to the formula
        if (!split.first.empty()) stop = from;
        if (!split.last.empty()) start = from;
        const std::string before = Copy(p.begin, stop), behind = Copy(start, p.end);
        const std::string head = OneLine(before) + split.first, tail = split.last + OneLine(behind);
        if (split.heading && split.atx && ClosesHeading(head)) continue;
        if (split.between == "<br>" && Plain(Shown(head + split.between + tail, p.Place())) != Plain(split.head + " " + split.tail)) continue;
        if (!Balanced(head) || Plain(Shown(head, p.Place())) != split.head || Plain(Shown(tail, split.tailPlace)) != split.tail) continue;
        if (split.soft && p.item && Reading(p, before + split.between + behind) != Plain(split.head + " " + split.tail)) return false;   // whose lines are one
        if (!p.cell && PartsTurn(split, before, behind, head, tail)) return false;
        const std::string text = split.first + split.between + split.last;
        split.edits.insert(split.edits.begin(), {stop, start - stop, text + (tail.empty() ? Below(p, split.between) : std::string())});
        Apply(std::move(split.edits), stop + text.size());
        return true;
    }
    return false;
}

// Whether one of the parts, `before` and `behind` as they are written, `head` and `tail` on a line each with what stands
// beside them, would be another block than it is to be.
bool PageEditor::PartsTurn(const Split& split, const std::string& before, const std::string& behind, const std::string& head, const std::string& tail) const {
    const Paragraph& p = split.p;
    if ((!split.block && BeginsBlock(split, head)) || (split.first.empty() && LastLineTurns(split, before))) return true;
    if (IsRule(split.marker + tail) || (split.soft && StartsBlock(tail, true)) || (LineEnd(p.end) > p.end && NoLastMark(behind) != behind)) return true;
    return split.last.empty() ? (p.led || !head.empty()) && (StartsBlock(tail) || Blocks(p, behind)) : HasDash(behind);
}

// Breaks the line at the caret where styles go on over it, or what is there cannot stay as it is written.
void PageEditor::BreakLine(const Paragraph& p, const std::string& between) {
    Rewrite anew;
    if (!Rewritten(p, caret_.at, caret_.at, OneSpan(RawSpan(between)), anew)) return;
    const size_t behind = anew.text.find(between, anew.first - anew.begin);
    Put(anew, behind != std::string::npos ? anew.begin + behind + between.size() : anew.last);
}

// Splits with both parts written anew.
void PageEditor::SplitAnew(Split& split) {
    const Paragraph& p = split.p;
    std::vector<doc::InlineSpan> front = Spans(p, p.at.at, caret_.at, false), rest = Spans(p, caret_.at, p.textEnd);
    // What shows nothing stays with what does.
    if (split.tail.empty() && split.last.empty()) {
        front.insert(front.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end()));
        rest.clear();
    } else if (split.head.empty() && split.first.empty()) {
        rest.insert(rest.begin(), std::make_move_iterator(front.begin()), std::make_move_iterator(front.end()));
        front.clear();
    }
    if (!split.first.empty()) front.push_back(RawSpan(split.first));
    if (!split.last.empty()) rest.insert(rest.begin(), RawSpan(split.last));
    std::string head = Written(front, p);
    std::string tail = Written(split.tailPlace == doc::InlinePlace::Line ? Begun(rest, p) : rest, p.caption, split.tailPlace, p.led || p.followed);
    if (!p.cell) {
        if (tail.find('\n') != std::string::npos && (Blocks(p, tail) || (!split.last.empty() && HasDash(tail)))) tail = Written(OnOneLine(std::move(rest)), p.caption, split.tailPlace);
        if (split.heading && !split.atx) head = AsText(std::move(head), false);
        head = HeadAsText(split, TrimmedEnd(std::move(head)));
        tail = NoCaption(tail.substr(std::min(tail.find_first_not_of(' '), tail.size())), p);
        if (p.led || p.followed || split.soft) tail = AsText(std::move(tail), split.soft);
        if (LineEnd(p.end) > p.end) tail = NoLastMark(std::move(tail));
        if (IsRule(split.marker + tail)) tail.insert(0, 1, '\\');
    }
    const size_t caret = p.begin + head.size() + split.between.size() + split.last.size();
    size_t end = p.end;
    if (tail.empty()) {
        while (p.followed && split.edits.empty() && end < editor_.Buffer().Size() && Blank(editor_.Buffer().At(end))) end++;   // up to the formula
        tail = Below(p, split.between);
    }
    split.edits.insert(split.edits.begin(), {p.begin, end - p.begin, head + split.between + tail});
    Apply(std::move(split.edits), caret);
}

// `head` with what would begin a block, or make another of its last line, as text.
std::string PageEditor::HeadAsText(const Split& split, std::string head) const {
    if (!split.atx && !split.block && BeginsBlock(split, head)) head = TrimmedEnd(NoCaption(NoMark(AsText(std::move(head), split.own)) + " ", split.p));
    if (!LastLineTurns(split, head)) return head;
    const size_t line = head.rfind('\n'), text = line == std::string::npos ? 0 : head.find_first_not_of(" \t>", line + 1);
    const std::string last = head.substr(text), plain = NoMark(AsText(last, true));
    return head.substr(0, text) + (plain == last ? Backslashed(last[0]) + last.substr(1) : plain);
}

// What ends a heading behind its text, its name and the marks on its line or the line under it, to go with what stays the
// heading when it is split; `edits` take it from behind the rest.
std::string PageEditor::HeadingEnd(const Paragraph& p, std::vector<Replacement>& edits) const {
    const size_t line = LineEnd(p.end), size = editor_.Buffer().Size();
    if (p.prefix.find('#') != std::string::npos) {
        // Set off from a line right below, which went for itself under a heading.
        const bool below = line < size && !AllBlank(Copy(line + 1, LineEnd(line + 1)));
        if (line > p.end || below) edits.push_back({p.end, line - p.end, below ? "\n" + TrimmedEnd(Continuation(p.prefix)) : std::string()});
        return p.label;
    }
    if (line >= size) return p.label;
    const size_t under = LineEnd(line + 1);
    edits.push_back({p.end, under - p.end, ""});
    return p.label + Copy(line, under);
}

// Whether a paragraph is nothing but text.
bool PageEditor::AllText(const Paragraph& p) const {
    const std::vector<doc::InlineSpan> spans = Spans(p, p.at.at, p.textEnd);
    return std::none_of(spans.begin(), spans.end(), [](const doc::InlineSpan& span) { return span.raw || !span.link.empty(); });
}

// Takes the empty last line `p` of a block of code, below `above`, and begins a paragraph behind the block.
void PageEditor::LeaveCode(const Paragraph& p, const Paragraph& above) {
    // Behind the closing fence, when there is one, or right here for indented code.
    const size_t line = LineEnd(p.begin);
    size_t after = line;
    std::string fence = line < editor_.Buffer().Size() ? Copy(line + 1, LineEnd(line + 1)) : std::string();
    const size_t mark = fence.find_first_not_of(" \t>");
    const bool fenced = mark != std::string::npos && IsFence(std::string_view(fence).substr(mark));
    if (fenced) after = LineEnd(line + 1);
    // Its caption may stand below it.
    std::vector<Paragraph> lines(1, p);
    Paragraph caption;
    Position previous;
    if (WholeCode(lines), PreviousParagraph(lines.front().at, previous) && Find(previous, caption) && caption.caption == Caption::Line && caption.begin > line) after = LineEnd(caption.end);
    const std::string container = Continuation(fenced ? fence.substr(0, mark) : std::string());
    const size_t gone = p.begin - above.end;   // the empty line
    const std::string opened = "\n" + TrimmedEnd(container) + "\n" + container;
    if (fenced) Apply({{above.end, gone, ""}, {after, 0, opened}}, after - gone + opened.size());
    else Apply({{above.end, line - above.end, opened}}, above.end + opened.size());
    inCode_ = inCodeBlock_ = false;   // keys that wait are for the empty paragraph (GhostOf)
}

// A new line of code; an empty last line after another one leaves the block.
void PageEditor::EnterInCode(const Paragraph& p) {
    Position previous, next;
    Paragraph above, below;
    const bool hasAbove = PreviousParagraph(caret_, previous) && Find(previous, above) && above.code && above.end + p.prefix.size() + 1 == p.begin;
    const bool hasBelow = NextParagraph(caret_, next) && Find(next, below) && below.code && p.end + below.prefix.size() + 1 == below.begin;
    if (p.empty && hasAbove && !hasBelow) {
        LeaveCode(p, above);
        return;
    }
    if (OpenCode()) return;
    const size_t at = std::clamp(editor_.Caret(), p.begin, p.end);
    PutCode(p, at, at, "\n" + CodeInside(p));
}

// The edits that move the numbers behind an item up by one: Markdown shows them as they are written.
std::vector<ui::TextEditor::Replacement> PageEditor::NumbersBehind(const Paragraph& p, const ui::markdown::LinePrefix& prefix) const {
    std::vector<std::pair<size_t, size_t>> numbers;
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
    std::vector<Replacement> edits;
    for (size_t i = 0; i < numbers.size(); i++) edits.push_back({numbers[i].first, numbers[i].second, std::to_string(prefix.number + 2 + i)});
    return edits;
}

// The next item of a list, or no item any more where the one there is has no text.
void PageEditor::EnterInItem(const Paragraph& p, const ui::markdown::LinePrefix& prefix) {
    if (p.empty) {
        RemoveMarker(p);
        return;
    }
    if (LoneBox(p)) {
        const size_t from = p.lineStart + prefix.quoteEnd;
        Apply({{from, p.end - from, ""}}, from);
        return;
    }
    // At the start of its text the new item comes above it, set off from text it would make a heading of.
    const bool above = !p.led && caret_.at <= FirstAt(caret_);
    const std::string lead = p.prefix.substr(0, prefix.quoteEnd + prefix.indent);
    std::string marker = lead;
    if (prefix.ordered) marker += std::to_string(prefix.number + (above ? 0 : 1));
    marker += prefix.bullet;
    marker += ' ';
    if (prefix.task) marker += "[ ] ";
    marker = above ? (GoesOn(p.lineStart) ? TrimmedEnd(p.prefix.substr(0, prefix.quoteEnd)) + "\n" : std::string()) + marker + "\n" : "\n" + marker;
    std::vector<Replacement> edits;
    if (prefix.ordered) edits = NumbersBehind(p, prefix);
    if (!above) {
        if (p.style->role == doc::Role::Heading) marker.insert(0, HeadingEnd(p, edits));
        SplitAt(p, marker, std::move(edits));
        return;
    }
    edits.push_back({p.lineStart, 0, marker});
    size_t shift = marker.size();
    if (prefix.ordered) {
        const size_t digits = std::to_string(prefix.number).size();
        const std::string number = std::to_string(prefix.number + 1);
        edits.push_back({p.lineStart + lead.size(), digits, number});
        shift += number.size() - digits;
    }
    Apply(std::move(edits), p.begin + shift);
}

// A paragraph above a heading or below it, or of what is behind the caret in it.
void PageEditor::EnterInHeading(const Paragraph& p, const std::string& continuation, std::string between) {
    if (caret_.at == p.textEnd) {
        const size_t after = EndOf(p);
        if (after < editor_.Buffer().Size() && !AllBlank(Copy(after + 1, LineEnd(after + 1)))) between += "\n";
        const size_t caret = after + between.size() - (between.back() == '\n' && between.size() > 2 + 2 * continuation.size() ? 1 : 0);
        Apply({{after, 0, between}}, caret);
        return;
    }
    if (caret_.at <= FirstAt(caret_)) {
        // Above it.
        Apply({{p.lineStart, 0, continuation + "\n" + TrimmedEnd(continuation) + "\n"}}, p.begin + 2 * continuation.size() + 2 - (continuation.size() - TrimmedEnd(continuation).size()));
        return;
    }
    // What is behind the caret becomes a paragraph.
    std::vector<Replacement> edits;
    between.insert(0, HeadingEnd(p, edits));
    SplitAt(p, between, std::move(edits));
}

// A paragraph of what is behind the caret in a paragraph of text, or an empty one between blank lines.
void PageEditor::EnterInText(const Paragraph& p, const std::string& continuation, const std::string& between) {
    if (caret_.at == p.textEnd) {
        const size_t line = LineEnd(p.end);
        if (line < editor_.Buffer().Size() && !BlankAt(line + 1)) {
            const size_t at = p.end;
            Apply({{at, 0, between + "\n" + TrimmedEnd(continuation)}}, at + between.size());
            return;
        }
    }
    SplitAt(p, between);
}

// Behind "---" on a line of its own, which is a rule then, or behind marks that open a block of code; false for any other text.
bool PageEditor::EnterBlock(const Paragraph& p, const std::string& continuation) {
    if (p.style->role == doc::Role::Heading || caret_.at != p.textEnd) return false;
    const std::string shown = Plain(map_->ChunkOf(caret_).Text(map_->ParagraphOf(caret_)));
    if (shown == "---" || shown == "***" || shown == "___") {
        const std::string text = "---\n" + TrimmedEnd(continuation) + "\n" + continuation;
        Apply({{p.begin, p.end - p.begin, text}}, p.begin + text.size());
        return true;
    }
    if (p.followed || shown.compare(0, 3, "```") != 0 || shown.find('`', 3) != std::string::npos || !AllText(p)) return false;
    const std::string text = shown + "\n" + continuation;
    Apply({{p.begin, p.end - p.begin, text + "\n" + continuation + "```"}}, p.begin + text.size());
    return true;
}

void PageEditor::EnterNow(bool soft) {
    bool refused = false;
    if (editor_.HasSelection() && EraseSelection(refused)) {
        Event again;
        again.key = Key::Enter;
        again.mods = soft ? kModShift : 0;
        queue_.insert(queue_.begin(), again);
        return;
    }
    Paragraph p;
    if (refused || !Find(caret_, p)) return;
    const bool behindText = caret_.at > FirstAt(caret_);   // a line has text before its end
    if (p.cell) {
        if (behindText) SplitAt(p, "<br>");
        return;
    }
    const bool note = p.style->role == doc::Role::Note;
    if (p.caption != Caption::None || note) {
        // One paragraph; below a figure's and a note the text goes on.
        if ((p.caption == Caption::Figure || note) && caret_.at == p.textEnd) TypeBeside(p, {});
        return;
    }
    if (p.code) {
        EnterInCode(p);
        return;
    }
    const std::string continuation = Continuation(p.prefix);
    const bool heading = p.style->role == doc::Role::Heading;
    if (soft && !p.named && !p.whole) {   // a figure or formula that is a block stays alone
        if (behindText) SplitAt(p, heading ? "<br>" : "  \n" + continuation);
        return;
    }
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(p.prefix);
    if (prefix.list) {
        EnterInItem(p, prefix);
        return;
    }
    if (p.empty && prefix.quote) {
        RemoveMarker(p);
        return;
    }
    if (EnterBlock(p, continuation)) return;
    if (p.followed && caret_.at == p.textEnd) {
        TypeBeside(p, {});
        return;
    }
    const std::string between = "\n" + TrimmedEnd(continuation) + "\n" + continuation;
    if (heading) EnterInHeading(p, continuation, between);
    else EnterInText(p, continuation, between);
}

} // namespace rgui
