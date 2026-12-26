// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include "ui/markdownedit.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace rgui {

using doc::kNone;
using doc::kNoSource;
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

// Splits a paragraph at the caret with `between`, styles and links ended before it and taken up again after it;
// `edits` are made with it. `first` and `last`, Markdown, stand before and behind that, one with the text there.
void PageEditor::SplitAt(const Paragraph& p, const std::string& between, std::vector<Replacement> edits, const std::string& first, const std::string& last) {
    const size_t at = std::clamp(editor_.Caret(), p.begin, p.end);
    const doc::Chunk& chunk = map_->ChunkOf(caret_);
    const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
    const doc::CharStyle base = Base(p);
    // Whether a style or a link goes on over the caret.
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
    const bool inside = (left & right) != 0;
    // What is left of the first part's last line may read as something else there: the line under a heading, or
    // with its marker a rule.
    const std::string markers = Marker(p), marker = between.substr(std::min(between.find_last_of("\n>") + 1, between.size()));   // of the item that begins
    const auto turns = [&](const std::string& head) {
        if (p.whole) return false;   // a formula's own lines
        const size_t line = head.rfind('\n');
        if (line == std::string::npos) return !p.cell && p.item && IsRule(markers + head);
        const size_t text = head.find_first_not_of(" \t>", line + 1);
        return text != std::string::npos && StartsBlock(head.substr(text) + (between[0] == ' ' ? " " : ""), true);
    };
    // What is behind a heading's split is a paragraph.
    const bool heading = p.style->role == doc::Role::Heading;
    const doc::InlinePlace tailPlace = heading && between != "<br>" ? doc::InlinePlace::Line : p.Place();
    const std::string wantedHead = Plain(TextOf(p, p.at.at, caret_.at) + Shown(first, p.Place())), wantedTail = Plain(Shown(last, tailPlace) + TextOf(p, caret_.at, p.textEnd));
    const bool block = p.empty || StartsBlock(OneLine(Copy(p.begin, p.end)));
    // With the space of a line break behind it a mark alone would begin an item; behind one, "=" makes a heading.
    const bool soft = between.compare(0, 3, "  \n") == 0;
    const bool own = p.led && AllBlank(Copy(LineStart(p.begin), p.begin));   // on a line below the sentence's others
    const auto starts = [&](const std::string& head) {
        return StartsBlock(head, own) || (soft && (NoMark(head) != head || (IsCaption(head + " ") && BesideCode(p)))) || (LoneDash(head) && BelowItem(p));
    };
    if (!inside) {
        // Here, or behind the delimiters that end a style here.
        const std::string rest = Copy(at, std::min(p.end, at + 64));
        size_t behind = 0;
        for (;;) {
            const size_t marks = rest.find_first_not_of("*_~", behind);
            if (marks == std::string::npos) {
                behind = rest.size();
                break;
            }
            behind = marks;
            if (rest.compare(behind, 2, "</") != 0) break;
            const size_t close = rest.find('>', behind);
            if (close == std::string::npos) break;
            behind = close + 1;
        }
        // At the edges of what shows, the delimiters stay with it.
        const size_t here = wantedTail.empty() ? p.end : wantedHead.empty() ? p.begin : at;
        for (const size_t from : {here, at + behind, at}) {
            // The spaces at the split end no line and start none.
            size_t stop = from, start = from;
            while (stop > p.begin && Blank(editor_.Buffer().At(stop - 1))) stop--;
            while (start < p.end && Blank(editor_.Buffer().At(start))) start++;
            // A line that ends there ends with the split: the next one is what the new paragraph begins with.
            if (start < p.end && editor_.Buffer().At(start) == '\n') {
                const std::string next = Copy(start + 1, LineEnd(start + 1));
                start += 1 + std::min(next.find_first_not_of(" \t", ui::markdown::ParseLinePrefix(next).quoteEnd), next.size());
            }
            while (p.followed && edits.empty() && start >= p.end && start < editor_.Buffer().Size() && Blank(editor_.Buffer().At(start))) start++;   // up to the formula
            if (!first.empty()) stop = from;
            if (!last.empty()) start = from;
            const std::string head = OneLine(Copy(p.begin, stop)) + first, tail = last + OneLine(Copy(start, p.end));
            if (heading && p.prefix.find('#') != std::string::npos && ClosesHeading(head)) continue;
            if (between == "<br>" && Plain(Shown(head + between + tail, p.Place())) != Plain(wantedHead + " " + wantedTail)) continue;
            if (!Balanced(head) || Plain(Shown(head, p.Place())) != wantedHead || Plain(Shown(tail, tailPlace)) != wantedTail) continue;
            if (soft && p.item && Reading(p, Copy(p.begin, stop) + between + Copy(start, p.end)) != Plain(wantedHead + " " + wantedTail)) break;   // whose lines are one
            if (!p.cell && ((!last.empty() && HasDash(Copy(start, p.end))) || IsRule(marker + tail) || (!block && starts(head)) || (soft && StartsBlock(tail, true)) || (LineEnd(p.end) > p.end && NoLastMark(Copy(start, p.end)) != Copy(start, p.end)) || ((p.led || !head.empty()) && last.empty() && (StartsBlock(tail) || Blocks(p, Copy(start, p.end)))) || (first.empty() && turns(Copy(p.begin, stop))))) break;
            const std::string text = first + between + last;
            const std::string apart = tail.empty() ? Below(p, between) : std::string();
            edits.insert(edits.begin(), {stop, start - stop, text + apart});
            const size_t caret = stop + text.size();
            Apply(std::move(edits), caret);
            return;
        }
    }
    if (heading && !first.empty() && Reading(p, Copy(p.begin, at) + first) != wantedHead) return;   // no brackets set off a reference there
    if (between == "<br>" || (soft && first.empty() && last.empty() && !p.led)) {
        std::vector<doc::InlineSpan> line(1);
        line[0].text = between;
        line[0].raw = true;
        Rewrite anew;
        if (!Rewritten(p, caret_.at, caret_.at, line, anew)) return;
        const size_t behind = anew.text.find(between, anew.first - anew.begin);
        Put(anew, behind != std::string::npos ? anew.begin + behind + between.size() : anew.last);
        return;
    }
    const auto with = [](std::vector<doc::InlineSpan> spans, const std::string& markdown, bool front) {
        if (markdown.empty()) return spans;
        doc::InlineSpan span;
        span.text = markdown;
        span.raw = true;
        spans.insert(front ? spans.begin() : spans.end(), std::move(span));
        return spans;
    };
    std::vector<doc::InlineSpan> front = Spans(p, p.at.at, caret_.at, false), rest = Spans(p, caret_.at, p.textEnd);
    // What shows nothing stays with what does.
    if (wantedTail.empty() && last.empty()) front.insert(front.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end())), rest.clear();
    else if (wantedHead.empty() && first.empty()) rest.insert(rest.begin(), std::make_move_iterator(front.begin()), std::make_move_iterator(front.end())), front.clear();
    rest = with(std::move(rest), last, true);
    const bool atx = p.prefix.find('#') != std::string::npos;
    std::string head = Written(with(std::move(front), first, false), p), tail = Written(tailPlace == doc::InlinePlace::Line ? Begun(rest, p) : rest, p.caption, tailPlace, p.led || p.followed);
    if (!p.cell && tail.find('\n') != std::string::npos && (Blocks(p, tail) || (!last.empty() && HasDash(tail)))) tail = Written(OnOneLine(rest), p.caption, tailPlace);
    if (!p.cell && heading && !atx) head = AsText(std::move(head), false);
    if (!p.cell) {
        head = TrimmedEnd(std::move(head));
        if (!atx && !block && starts(head)) head = TrimmedEnd(NoCaption(NoMark(AsText(std::move(head), own)) + " ", p));
        if (turns(head)) {
            const size_t line = head.rfind('\n'), text = line == std::string::npos ? 0 : head.find_first_not_of(" \t>", line + 1);
            const std::string was = head.substr(text), plain = NoMark(AsText(was, true));
            head = head.substr(0, text) + (plain == was ? Backslashed(was[0]) + was.substr(1) : plain);
        }
        tail = NoCaption(tail.substr(std::min(tail.find_first_not_of(' '), tail.size())), p);
        if (p.led || p.followed || soft) tail = AsText(std::move(tail), soft);
        if (LineEnd(p.end) > p.end) tail = NoLastMark(std::move(tail));
        if (IsRule(marker + tail)) tail.insert(0, 1, '\\');
    }
    const size_t caret = p.begin + head.size() + between.size() + last.size();
    size_t end = p.end;
    if (tail.empty()) {
        while (p.followed && edits.empty() && end < editor_.Buffer().Size() && Blank(editor_.Buffer().At(end))) end++;   // up to the formula
        tail = Below(p, between);
    }
    edits.insert(edits.begin(), {p.begin, end - p.begin, head + between + tail});
    Apply(std::move(edits), caret);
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
    if (p.cell) {
        if (caret_.at > FirstAt(caret_)) SplitAt(p, "<br>");   // a line has text before its end
        return;
    }
    const bool note = p.style->role == doc::Role::Note;
    if (p.caption != Caption::None || note) {
        // One paragraph; below a figure's and a note the text goes on.
        if ((p.caption != Caption::Figure && !note) || caret_.at != p.textEnd) return;
        TypeBeside(p, {});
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
            // Its caption may stand below it.
            std::vector<Paragraph> lines(1, p);
            Paragraph caption;
            if (WholeCode(lines), PreviousParagraph(lines.front().at, previous) && Find(previous, caption) && caption.caption == Caption::Line && caption.begin > line) after = LineEnd(caption.end);
            const std::string container = Continuation(fenced ? fence.substr(0, mark) : std::string());
            const size_t gone = p.begin - above.end;   // the empty line
            const std::string opened = "\n" + TrimmedEnd(container) + "\n" + container;
            if (fenced) Apply({{above.end, gone, ""}, {after, 0, opened}}, after - gone + opened.size());
            else Apply({{above.end, line - above.end, opened}}, above.end + opened.size());
            inCode_ = inCodeBlock_ = false;   // keys that wait are for the empty paragraph (GhostOf)
            return;
        }
        if (OpenCode()) return;
        const size_t at = std::clamp(editor_.Caret(), p.begin, p.end);
        PutCode(p, at, at, "\n" + CodeInside(p));
        return;
    }
    const std::string continuation = Continuation(p.prefix);
    const bool heading = p.style->role == doc::Role::Heading;
    if (soft && !p.named && !p.whole) {   // a figure or formula that is a block stays alone
        if (caret_.at > FirstAt(caret_)) SplitAt(p, heading ? "<br>" : "  \n" + continuation);   // a line has text before its end
        return;
    }
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(p.prefix);
    if (prefix.list) {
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
        std::vector<Replacement> edits;
        for (size_t i = 0; i < numbers.size(); i++) edits.push_back({numbers[i].first, numbers[i].second, std::to_string(prefix.number + 2 + i)});
        if (!above) {
            if (heading) marker.insert(0, HeadingEnd(p, edits));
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
    if (p.followed && caret_.at == p.textEnd) {
        TypeBeside(p, {});
        return;
    }
    if (!heading && shown.compare(0, 3, "```") == 0 && caret_.at == p.textEnd && shown.find('`', 3) == std::string::npos && AllText(p)) {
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
    if (heading && caret_.at <= FirstAt(caret_)) {
        // Above it.
        Apply({{p.lineStart, 0, continuation + "\n" + TrimmedEnd(continuation) + "\n"}}, p.begin + 2 * continuation.size() + 2 - (continuation.size() - TrimmedEnd(continuation).size()));
        return;
    }
    if (heading) {
        // What is behind the caret becomes a paragraph.
        std::vector<Replacement> edits;
        between.insert(0, HeadingEnd(p, edits));
        SplitAt(p, between, std::move(edits));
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

} // namespace rgui
