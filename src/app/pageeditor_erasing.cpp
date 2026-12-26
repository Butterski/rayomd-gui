// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include "ui/markdownedit.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace rgui {

using namespace pagemarkdown;

// A paragraph's content as it is written in another kind of place: what is text in a heading may be an item elsewhere, and
// references are read otherwise. `anew`: whether it is not what stands there. False when it cannot be written there.
bool PageEditor::ContentIn(const Paragraph& p, doc::InlinePlace place, bool item, std::string& content, bool& anew) const {
    const bool heading = place == doc::InlinePlace::Heading;
    const std::string wanted = Plain(TextOf(p, p.at.at, p.textEnd)), had = heading ? OneLine(Copy(p.begin, p.end)) : Copy(p.begin, p.end);
    const auto says = [&](const std::string& text) {
        return Plain(Shown(item ? OneLine(text) : AsRead(text), place)) == wanted && !(heading && (ClosesHeading(text) || NameOf(text) != std::string::npos));
    };
    content = had;
    if ((p.Place() != place || (item != p.item && content.find('\n') != std::string::npos)) && !says(content)) {
        const std::vector<doc::InlineSpan> spans = Spans(p, p.at.at, p.textEnd);
        content = Written(spans, Caption::None, place);
        if (!says(content)) content = Written(spans, Caption::None, place, true);
        if (!says(content) && Reading(p, had) == wanted) return false;
    }
    if (!heading) content = NoCaption(NoFirstMark(std::move(content)), p);
    anew = content != Copy(p.begin, p.end);
    return true;
}

// A '-' alone in the next line below `line` that is not blank is an item or text by what is above it: it stays an `item` with
// a space behind it, or text with a backslash.
void PageEditor::KeepDash(size_t line, bool item, std::vector<Replacement>& edits) const {
    const size_t size = editor_.Buffer().Size();
    size_t end = line;
    std::string text = Copy(LineStart(line), line);
    const bool quote = ui::markdown::ParseLinePrefix(text).quoteEnd > 0;
    text.clear();
    while (end < size && AllBlank(text)) {
        const size_t start = end + 1;
        end = LineEnd(start);
        text = Copy(start, end);
        const size_t quotes = ui::markdown::ParseLinePrefix(text).quoteEnd;
        text.erase(0, quotes);
        if ((quotes > 0) != quote && !AllBlank(text)) return;
    }
    if (!LoneDash(text) || text.back() != '-') return;
    if (item) edits.push_back({end, 0, " "});
    else edits.push_back({end - 1, 0, "\\"});
}

// Takes the list marker, the heading's or a quote's off a paragraph; false when it has none.
bool PageEditor::RemoveMarker(const Paragraph& p) {
    if (p.led) return false;
    if (IsTitle(p)) return true;   // which makes the quote an alert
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
        bool anew = false;
        std::string content;
        if (!ContentIn(p, doc::InlinePlace::Line, false, content, anew)) return true;
        if (anew) edits.push_back({p.begin, p.end - p.begin, std::move(content)});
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
        const std::string content = Copy(p.begin, std::min(p.end, LineEnd(p.begin)));
        const bool heading = p.prefix.find('#') != std::string::npos;
        if (heading) edits[0].len = p.lineStart + p.prefix.find('#') - from;   // it stays one
        if (std::string text = NoCaption(NoMark(AsText(content, false)), p); text != content && !heading && !p.whole) edits.push_back({p.begin, content.size(), std::move(text)});
        // Its other lines lose their indentation.
        const size_t width = edits[0].len, end = std::max(p.end, EndOf(p));   // with the line under a heading
        for (size_t line = LineEnd(p.begin); line < end; line = LineEnd(line + 1)) {
            size_t blanks = 0;
            const size_t start = line + 1 + prefix.quoteEnd;
            while (blanks < width && start + blanks < end && Blank(editor_.Buffer().At(start + blanks))) blanks++;
            edits.push_back({start, blanks, ""});
        }
        const size_t line = LineEnd(end);
        if (line < size && !blankAt(line + 1)) edits.push_back({line, 0, "\n" + TrimmedEnd(quotes)});
        KeepDash(line, true, edits);
        if (line < size) MoveInside(line + 1, p, quotes, edits);
        const size_t kept = p.begin - from - width;
        std::sort(edits.begin(), edits.end(), [](const Replacement& x, const Replacement& y) { return x.pos < y.pos; });
        Apply(std::move(edits), from + before.size() + kept);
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

// Whether a paragraph is a task without text, whose box shows as text.
bool PageEditor::LoneBox(const Paragraph& p) const {
    const std::string content = p.item ? Copy(p.begin, std::min(p.end, p.begin + 4)) : std::string();
    return content == "[ ]" || content == "[x]" || content == "[X]";
}

// The start of the first line behind a paragraph that is not blank.
size_t PageEditor::BehindBlanks(const Paragraph& p) const {
    const size_t size = editor_.Buffer().Size();
    size_t line = LineEnd(p.end) + 1;
    while (line < size && AllBlank(OneLine("\n" + Copy(line, LineEnd(line))))) line = LineEnd(line) + 1;
    return std::min(line, size);
}

// The marks of a heading.
std::string PageEditor::Hashes(const Paragraph& p) { return std::string(p.style->level, '#') + " "; }

// Puts `second` behind `first`, the paragraph before it.
void PageEditor::Join(const Paragraph& first, const Paragraph& second) {
    const doc::Role role = first.style->role;
    const auto after = [&] { MoveTo({first.at.part, first.at.paragraph, first.textEnd}, false); };
    const bool embed = obsidian_ && Copy(second.begin, std::min(second.end, second.begin + 3)) == "![[";
    if (IsTitle(first) || embed || (role == doc::Role::Heading && second.followed)) {   // an alert's title is no text of it, what is embedded a block; a heading names no formula
        after();
        return;
    }
    const bool names = first.named || second.named || first.caption != Caption::None || second.caption != Caption::None || role == doc::Role::Note || second.style->role == doc::Role::Note;
    // Two of code; a picture where none shows.
    const bool blocks = (first.code && second.code && LineEnd(first.end) + 1 != second.lineStart) || (!TakesPictures(first) && HasPicture(second));
    if (first.cell || second.cell || first.code != second.code || blocks || role == doc::Role::Figure || second.style->role == doc::Role::Figure || names) {
        // An empty paragraph beside them goes, else the caret only moves over.
        if (second.empty && !second.led && AllBlank(Copy(second.begin, second.end)) && !second.cell && !second.code && second.caption == Caption::None) {
            size_t from = second.lineStart;
            while (from > 0 && Blank(editor_.Buffer().At(from - 1))) from--;
            if (from > 0) from--;
            Apply({{from, second.end - from, ""}}, std::min(from, map_->SourceOf({first.at.part, first.at.paragraph, first.textEnd})));
        } else {
            after();
        }
        return;
    }
    if (LoneBox(second)) {
        // A task without text goes.
        const bool apart = AllBlank(OneLine("\n" + Copy(LineEnd(first.end), second.lineStart)));   // but for comments
        const size_t end = apart ? LineEnd(first.end) : second.lineStart - 1, next = LineEnd(second.end);
        Apply({{end, next - end, ""}}, first.end);
        return;
    }
    if (role == doc::Role::Rule) {
        // The rule above goes.
        const size_t from = first.lineStart, to = std::min(BehindBlanks(first), second.lineStart);
        const std::string apart = GoesOn(from) ? "\n" : "";   // what was no paragraph with it
        Apply({{from, to - from, apart}}, second.begin - (to - from) + apart.size());
        return;
    }
    if (second.style->role == doc::Role::Rule) {
        const size_t from = second.lineStart, to = std::min(LineEnd(second.end) + 1, editor_.Buffer().Size());
        Apply({{from, to - from, GoesOn(from) && !AllBlank(Copy(to, LineEnd(to))) ? "\n" : ""}}, first.end);
        return;
    }
    if (first.end > second.begin) return;
    // A page break between them goes first; the caret only moves over what else there shows no paragraph.
    if (!first.code) {
        for (size_t line = LineEnd(first.end); line < second.lineStart;) {
            const size_t start = line + 1, stop = LineEnd(start);
            line = stop;
            if (start >= second.lineStart) break;
            const std::string text = Copy(start, stop);
            const std::string_view content = std::string_view(text).substr(ui::markdown::ParseLinePrefix(text).quoteEnd);
            if (AllBlank(content) || content.find_first_not_of("=- \t") == std::string_view::npos) continue;
            if (content.compare(0, 10, "\\pagebreak") == 0 || content.compare(0, 8, "\\newpage") == 0) Apply({{start, stop - start, ""}}, second.begin - (stop - start));
            else after();
            return;
        }
    }
    if (first.code && second.code && LineEnd(first.end) + 1 == second.lineStart) {
        PutCode(first, first.end, second.begin, {});
        return;
    }
    std::vector<Replacement> edits;
    const size_t comment = std::min(second.prefix.find("<!--"), second.prefix.size());   // before a picture
    std::string tail = second.prefix.substr(comment) + Relined(Copy(second.begin, second.end), Continuation(second.prefix), Continuation(first.prefix));
    if (role == doc::Role::Heading) {
        tail = OneLine(tail);
        const size_t hash = first.prefix.find('#');
        if (hash == std::string::npos) edits.push_back({first.begin, 0, Hashes(first)});
    }
    const std::string head = Copy(first.begin, first.end);
    const bool refers = tail.compare(0, 1, "@") == 0 || (tail.compare(0, 1, "[") == 0 && tail.find('@') < tail.find(']')) || TextOf(second, second.at.at, second.textEnd).compare(0, 1, "@") == 0;
    if (!first.code && !head.empty() && head.back() == '\\' && refers) {   // the backslash would not show
        after();
        return;
    }
    // What is below was not in its paragraph, or would be the line under a heading.
    const size_t line = LineEnd(second.end);
    const std::string next = (second.end == line || ((tail.compare(0, 4, "<!--") == 0 || IsPicture(tail)) && AllBlank(Copy(second.end, line)))) && line < editor_.Buffer().Size() && second.style->role != doc::Role::Heading ? Copy(line + 1, LineEnd(line + 1)) : std::string();
    const std::string below = !AllBlank(next) && (IsPicture(tail) || tail.compare(0, 4, "<!--") == 0 || next.find_first_not_of("-= \t", ui::markdown::ParseLinePrefix(next).quoteEnd) == std::string::npos || (StartsBlock(next, true) && !StartsBlock(next))) ? "\n" + TrimmedEnd(Continuation(second.prefix)) : std::string();
    // Styles that would touch are written anew.
    const bool marks = !head.empty() && !tail.empty() && (head.back() == '\\' || (head.back() == tail[0] && Punctuation(tail[0])));
    std::string lead, rest, none;   // of the sentences they are pieces of
    if (first.led) Beside(first, lead, none);
    if (second.followed) Beside(second, none, rest);
    if (lead.find('[') != std::string::npos && tail.find("](") != std::string::npos) {   // the engine reads a link over the formula
        after();
        return;
    }
    // Nor may the first begin a link that a picture's brackets end, or both be the words of a listing beside them.
    const bool captioned = first.caption == Caption::None && IsCaption(head + tail) && (BesideCode(second) || (!IsCaption(TrimmedEnd(head)) && BesideCode(first)));
    if (!first.code && (marks || captioned || (role == doc::Role::Heading && ClosesHeading(head + tail)) || (head.find('[') != std::string::npos && tail.find("![") != std::string::npos) || (Blocks(first, head + tail) && !Blocks(first, head)) || Reading(first, lead + head + tail + rest) != Plain(Shown(lead + AsRead(head), first.Place()) + Shown(AsRead(tail) + rest, second.Place())))) {
        size_t caret = 0;
        Paragraph both = first;
        both.followed = second.followed;
        std::vector<doc::InlineSpan> behind = Spans(second, second.at.at, second.textEnd);
        if (comment < second.prefix.size()) {
            doc::InlineSpan kept;
            kept.raw = true;
            kept.text = second.prefix.substr(comment);
            behind.insert(behind.begin(), std::move(kept));
        }
        std::string text = Written(Spans(first, first.at.at, first.textEnd), behind, both, caret);
        if (role == doc::Role::Heading) text = OneLine(text);
        // Where all of it is known here and there is no way to write it, the caret only moves over.
        const auto known = [&](const Paragraph& p) { return Reading(p, Copy(p.begin, p.end)) == Plain(TextOf(p, p.at.at, p.textEnd)); };
        if (role != doc::Role::Heading && !StartsBlock(head)) text = NoFirstMark(std::move(text));
        if (captioned && IsCaption(text)) text.replace(text.find(':'), 1, Backslashed(':'));
        if (Blocks(first, text) && !Blocks(first, head)) {
            after();
            return;
        }
        caret = Behind(TextOf(first, first.at.at, first.textEnd), text, both);
        const std::string joined = Plain(TextOf(first, first.at.at, first.textEnd)) + Plain(TextOf(second, second.at.at, second.textEnd));
        if (Letters(Reading(first, text)) != Letters(joined)) {
            both.led = true;   // each sign that may be read otherwise as text
            text = Written(Spans(first, first.at.at, first.textEnd), behind, both, caret);
            if (role == doc::Role::Heading) text = OneLine(text);
            if (known(first) && known(second) && Letters(Reading(first, text)) != Letters(joined)) {
                after();
                return;
            }
        }
        const size_t shift = edits.empty() ? 0 : edits[0].text.size();
        edits.push_back({first.begin, EndOf(second) - first.begin, text + first.label + below});
        if (InItem(second) != InItem(first)) KeepDash(EndOf(second), InItem(second), edits);
        Apply(std::move(edits), first.begin + shift + std::min(caret, text.size()));
        return;
    }
    const size_t shift = edits.empty() ? 0 : edits[0].text.size();
    edits.push_back({first.end, EndOf(second) - first.end, tail + first.label + below});
    if (InItem(second) != InItem(first)) KeepDash(EndOf(second), InItem(second), edits);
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
    if (p.empty && !forward && !p.code) {
        // A space typed there is all it has.
        const size_t at = editor_.Caret(), line = LineStart(at);
        const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(Copy(line, std::min(at, line + ui::markdown::kLinePrefixBytes)));
        const size_t from = p.style->role == doc::Role::Heading ? p.begin : line + (prefix.list || prefix.quote ? prefix.markerEnd : 0);
        if (at > from && Blank(editor_.Buffer().At(at - 1)) && (!p.cell || (at > 1 && Blank(editor_.Buffer().At(at - 2))))) {
            Apply({{at - 1, 1, ""}}, at - 1);
            return;
        }
    }
    if (!p.empty && !forward && !word) {
        // The page has one of the spaces side by side: the one before the caret goes.
        const size_t at = editor_.Caret(), size = editor_.Buffer().Size();
        const auto blank = [&](size_t i) { return i < size && Blank(editor_.Buffer().At(i)); };
        if (at > p.begin + 1 && at <= LineEnd(p.end) && blank(at - 1) && (blank(at - 2) || blank(at)) && Copy(LineStart(at), at).find_first_not_of(" \t>") != std::string::npos) {
            Apply({{at - 1, 1, ""}}, at - 1);
            return;
        }
    }
    if (!p.empty) {
        const auto next = [&](const Position& at) { return forward ? (word ? map_->NextWord(at) : map_->Next(at)) : (word ? map_->PreviousWord(at) : map_->Previous(at)); };
        Position to = next(caret_);
        if (to.part == caret_.part && to.paragraph == caret_.paragraph && map_->ChunkOf(caret_).Text(std::min(to.at, caret_.at), std::max(to.at, caret_.at)) == kGhost) to = next(to);   // which is not there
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
            // The empty paragraph goes with the blank lines behind it, the next one stays what it is; a caption may stand behind
            // what it is the caption of.
            const bool front = p.lineStart == 0 && Copy(q.lineStart, std::min(q.lineStart + 3, editor_.Buffer().Size())) == "---";   // a rule would begin the front matter
            if (front || p.led || (p.item && !q.item) || !AllBlank(Copy(p.begin, p.end))) {   // the rest of a sentence, or of the item, or what does not show
                MoveTo(q.at, false);
                return;
            }
            const size_t from = p.lineStart, gone = std::min(BehindBlanks(p), q.lineStart) - from;
            const std::string apart = GoesOn(from) ? "\n" : "";
            Apply({{from, gone, apart}}, q.begin - gone + apart.size());
            return;
        }
        Join(p, q);
        return;
    }
    // The markers before a cell are its table's, those before code its block's.
    if (p.caption == Caption::None && !p.cell && !p.code && RemoveMarker(p)) return;
    if (!PreviousParagraph(caret_, other) || !Find(other, q)) return;
    Join(q, p);
}

// Takes the selected text out before something takes its place; false when nothing was to take, and the
// selection ends at the caret. `refused`: it stays, and so nothing takes its place.
bool PageEditor::EraseSelection(bool& refused) {
    Position begin, end;
    if (Selection(begin, end)) {
        EraseRange(begin, end);
        refused = Current();   // it cannot be written without
        if (!refused) return true;
    }
    editor_.Select(editor_.Caret(), editor_.Caret());
    Take();
    return false;
}

// The edit that keeps what stands on a line from `at` on, which is its beginning now, from starting a block.
std::vector<ui::TextEditor::Replacement> PageEditor::NoBlock(const Paragraph& p, size_t at) const {
    while (at < editor_.Buffer().Size() && Blank(editor_.Buffer().At(at))) at++;
    const std::string rest = Copy(at, LineEnd(at)), text = AsText(rest, false);
    if (const size_t comment = rest.compare(0, 4, "<!--") == 0 ? rest.find("-->") : std::string::npos; comment != std::string::npos) {
        // On a line of its own, or the text would be HTML.
        const std::string container = Continuation(p.prefix);
        return {{at + comment + 3, 0, AllBlank(std::string_view(rest).substr(comment + 3)) ? std::string() : "\n" + TrimmedEnd(container) + "\n" + container}};
    }
    if (text == rest) return {};
    const size_t mark = static_cast<size_t>(std::mismatch(rest.begin(), rest.end(), text.begin(), text.end()).first - rest.begin());
    return {{at + mark, 1, text.substr(mark, text.size() - rest.size() + 1)}};
}

// Takes [begin, end) out of a paragraph's content, with what would mean something else without it.
void PageEditor::EraseText(const Paragraph& p, size_t begin, size_t end, uint32_t upTo, bool more) {
    const size_t size = editor_.Buffer().Size();
    const bool emptied = AllBlank(Copy(p.begin, begin) + Copy(end, p.end)), heading = p.style->role == doc::Role::Heading;
    // An emptied heading's closing marks, or the line under it, would be text.
    if (emptied && heading && p.label.empty()) end = std::max(end, EndOf(p));
    size_t caret = begin;
    size_t next = end;   // the line below
    while (next < size && Blank(editor_.Buffer().At(next))) next++;
    const std::string below = next < size && editor_.Buffer().At(next) == '\n' ? Copy(next + 1, LineEnd(next + 1)) : std::string();
    const ui::markdown::LinePrefix marks = ui::markdown::ParseLinePrefix(below);
    if (emptied && p.whole && !p.led && !marks.list && !AllBlank(below.substr(marks.quoteEnd)) && !StartsBlock(below.substr(marks.quoteEnd))) {
        // A picture on a line above text, which comes up.
        end = next + 1 + below.find_first_not_of(" \t>");
    } else if (begin == p.begin) {
        // Blanks at the start show nothing.
        const std::string tail = Copy(end, p.end);
        const size_t blanks = tail.find_first_not_of(' ');
        // Nor are they to move an item's text in, or to make code of it.
        if (blanks != std::string::npos && (p.item || begin - p.lineStart + blanks >= 4)) end += blanks;
        else if (blanks != std::string::npos) caret += blanks;
    }
    // Two bars side by side are no cell.
    const bool bars = p.cell && emptied && begin > 0 && editor_.Buffer().At(begin - 1) == '|' && end < size && editor_.Buffer().At(end) == '|';
    std::vector<Replacement> edits(1, {begin, end - begin, bars ? " " : ""});
    if (emptied && p.followed && !p.led) {
        // Blanks behind it are not to make code of the rest.
        const size_t blanks = Copy(end, LineEnd(end)).find_first_not_of(' ');
        if (blanks != std::string::npos && begin - LineStart(begin) + blanks >= 4) edits[0].len += blanks;
        for (Replacement& edit : NoBlock(p, end)) edits.push_back(std::move(edit));
    }
    // Between two marks that are the same, or where more went than its text, it is behind as many letters as on the page.
    const char mark = begin > p.begin ? editor_.Buffer().At(begin - 1) : ' ';
    const std::string shown = TextOf(p, p.at.at, upTo);
    const bool same = std::string_view("*_~`").find(mark) != std::string_view::npos && !shown.empty() && shown.back() == mark;   // text, or the one beside it is
    if (begin > p.begin && (more || same || (end < p.end && editor_.Buffer().At(begin - 1) == editor_.Buffer().At(end) && Punctuation(editor_.Buffer().At(end))))) {
        caret = p.begin + Behind(shown, Copy(p.begin, begin) + Copy(end, p.end), p);
    }
    Apply(std::move(edits), caret);
}

// Two pictures side by side are one thing of the page: takes the one beside the caret; false for anything else.
bool PageEditor::EraseBeside(const Position& from, const Position& to, size_t begin, size_t end) {
    const std::string source = Copy(begin, end);
    if (!IsPicture(source) || source[0] == '[' || (caret_ != from && caret_ != to) || map_->ChunkOf(from).Text(from.at, to.at) != std::string_view(doc::kObject, doc::kObjectBytes)) return false;
    size_t last = 0;
    for (size_t at = 0, next = 0; at < source.size(); at = std::min(source.find_first_not_of(' ', next), source.size())) {
        const size_t close = source.compare(at, 2, "![") == 0 ? ClosingBracket(source, at + 2) : std::string::npos;
        if (close == std::string::npos || source.compare(close, 2, "](") != 0 || source.find(')', close) == std::string::npos) break;
        next = source.find(')', close) + 1;
        if (at == 0 && caret_ == from && source.compare(std::min(source.find_first_not_of(' ', next), source.size()), 2, "![") == 0) {
            Apply({{begin, next, ""}}, begin);
            return true;
        }
        last = at;
    }
    if (last == 0) return false;
    Apply({{begin + last, end - begin - last, ""}}, begin + last);
    return true;
}

// Takes [from, to) of the page's text out of the document.
void PageEditor::EraseRange(const Position& from, const Position& to) {
    Paragraph a, b;
    if (!Find(from, a) || !Find(to, b)) return;
    if (from.part == to.part && from.paragraph == to.paragraph) {
        size_t begin = 0, end = 0;
        if (!map_->SourceRange(from, to.at, begin, end)) return;
        if (a.code) {
            PutCode(a, begin, end, {});
            return;
        }
        const std::string wanted = Plain(TextOf(a, a.at.at, from.at) + TextOf(a, to.at, a.textEnd));
        if (EraseBeside(from, to, begin, end)) return;
        // Comments before the text or behind it stay.
        for (std::string gone = Copy(begin, end); gone.compare(0, 4, "<!--") == 0 && gone.find("-->") != std::string::npos; gone = Copy(begin, end)) {
            begin += gone.find("-->") + 3;
            while (begin < end && Blank(editor_.Buffer().At(begin)) && editor_.Buffer().At(begin + 1) == '<') begin++;
        }
        // A line left with tags alone would begin a block of HTML.
        const size_t left = std::max(a.begin, LineStart(begin)), stop = LineEnd(end);
        if (const std::string tags = Copy(left, begin); stop < a.end && begin > left && tags[0] == '<' && tags.back() == '>' && Shown(tags, a.Place()).empty() && AllBlank(Copy(end, stop))) {
            end = std::min(stop + 1 + Copy(stop + 1, a.end).find_first_not_of(" \t>"), a.end);
        }
        // The simplest edit that shows it: the text alone, with the delimiters that would be left without text,
        // or a stretch of the paragraph written anew.
        if (wanted.empty()) {
            // Nothing is left to show: no delimiters stay either.
            const std::string rest = Copy(a.begin, begin) + Copy(end, a.end);
            if (rest.find('$') == std::string::npos && rest.find("![") == std::string::npos && rest.find("<!--") == std::string::npos) {
                begin = a.begin;
                end = a.end;
            }
        }
        for (int widen = 0; widen < 8; widen++) {
            const std::string head = Copy(a.begin, begin), tail = Copy(end, a.end);
            const std::string line = head + tail;
            // A link or an element left without text shows nothing, but is there.
            const bool hollow = !head.empty() && ((head.back() == '[' && tail.compare(0, 2, "](") == 0) || (head.back() == '>' && tail.compare(0, 2, "</") == 0));
            const bool escapes = !head.empty() && head.back() == '\\' && !tail.empty() && Punctuation(tail[0]);   // what is a backslash itself
            if (!hollow && !escapes && Balanced(Copy(begin, end)) && Says(a, line, wanted)) {
                EraseText(a, begin, end, from.at, widen > 0);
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
        // What shows nothing before the text stays.
        std::vector<doc::InlineSpan> hidden = Spans(a, from.at, to.at);
        hidden.erase(std::find_if(hidden.begin(), hidden.end(), [&](const doc::InlineSpan& span) { return !span.raw || !Shown(span.text, doc::InlinePlace::Line).empty(); }), hidden.end());
        Rewrite anew;
        if (!Rewritten(a, from.at, to.at, hidden, anew)) return;
        const size_t text = anew.text.find_first_not_of(' ');
        Put(anew, anew.last == a.begin && anew.begin == a.begin && text != std::string::npos ? a.begin + text : anew.last);
        return;
    }

    // From a paragraph's start on: the lines before the last one go, and that stays what it is.
    const auto stays = [](const Paragraph& p) { return p.cell || p.code || p.named || p.led || p.followed || p.caption != Caption::None || p.style->role == doc::Role::Note || IsTitle(p); };
    const bool apart = stays(a) || stays(b) || (!TakesPictures(a) && HasPicture(b));
    if (!apart && from.at <= FirstAt(from) && b.lineStart >= a.lineStart) {
        // Text above it that went for itself still does.
        const auto parts = [&](size_t below) { return GoesOn(a.lineStart) && !AllBlank(Copy(below, LineEnd(below))) ? TrimmedEnd(a.prefix.substr(0, ui::markdown::ParseLinePrefix(a.prefix).quoteEnd)) + "\n" : std::string(); };
        // One deeper than the first is as deep then.
        const ui::markdown::LinePrefix over = ui::markdown::ParseLinePrefix(a.prefix), under = ui::markdown::ParseLinePrefix(b.prefix);
        std::string prefix = b.prefix;
        if (under.list && under.quoteEnd == over.quoteEnd && under.indent > over.indent) prefix.erase(under.quoteEnd, under.indent - over.indent);
        if (to.at <= FirstAt(to)) {
            prefix.insert(0, parts(b.lineStart));
            Apply({{a.lineStart, b.begin - a.lineStart, prefix}}, a.lineStart + prefix.size());
            return;
        }
        const std::string wanted = Plain(TextOf(b, to.at, b.textEnd));
        if (wanted.empty()) {
            std::vector<Replacement> edits(1, {a.lineStart, EndOf(b) - a.lineStart, ""});
            if (b.item && LineEnd(b.end) < editor_.Buffer().Size()) MoveInside(LineEnd(b.end) + 1, b, a.prefix.substr(0, over.quoteEnd), edits);
            Apply(std::move(edits), a.lineStart);
            return;
        }
        size_t tailAt = b.end, tailEnd = b.end;
        map_->SourceRange(to, b.textEnd, tailAt, tailEnd);
        std::string tail = Copy(tailAt, b.end);
        if (!Balanced(tail) || Reading(b, tail) != wanted || StartsBlock(tail)) tail = Written(Paired(Spans(b, to.at, b.textEnd)), b);
        prefix.insert(0, parts(b.lineStart));
        Apply({{a.lineStart, b.end - a.lineStart, prefix + tail}}, a.lineStart + prefix.size());
        return;
    }
    if (apart) {
        // Tables keep their cells, code its fences, pictures their captions and formulas their names: each paragraph
        // loses its part, those wholly inside go.
        std::vector<Replacement> edits;
        size_t caret = map_->SourceOf(from), into = 0;   // and how far into what is written there
        Position at = from;
        for (;;) {
            Paragraph p;
            if (!Find(at, p)) break;
            const bool last = at.part == to.part && at.paragraph == to.paragraph;
            const uint32_t stop = last ? to.at : p.textEnd;
            size_t begin = 0, end = 0;
            const bool kept = TakesPicture(at, to), any = !kept && map_->SourceRange(at, stop, begin, end);
            const std::string wanted = Plain(TextOf(p, p.at.at, at.at) + TextOf(p, stop, p.textEnd));   // what stays of it
            const size_t start = map_->SourceOf(from);
            const bool own = last && p.led && (LineStart(p.begin) > start || AllBlank(Copy(LineStart(start), start))), leads = own && to.at <= p.at.at;   // its line now
            const bool whole = wanted.empty() && (!p.empty || p.whole) && !kept && !p.cell && !p.code && !p.led && !p.followed && !(at == from) && p.style->role != doc::Role::Note &&
                               (p.caption == Caption::None || p.caption == Caption::Line);
            if (whole) {
                begin = p.lineStart;
                end = std::min(LineEnd(EndOf(p)) + 1, editor_.Buffer().Size());
            } else if (size_t mark = 0; p.code && !last && !(at == from) && !AtFence(p, mark)) {
                begin = p.lineStart;   // a line of code with its end
                end = std::min(LineEnd(p.end) + 1, editor_.Buffer().Size());
            }
            const bool joins = whole && GoesOn(begin) && end < editor_.Buffer().Size() && !AllBlank(Copy(end, LineEnd(end)));   // what is above and below it
            if (any && p.code && (last || at == from)) (void)WidenFence(p, Copy(p.lineStart, begin) + Copy(end, LineEnd(end)), edits);
            std::string left = joins ? TrimmedEnd(Continuation(p.prefix)) + "\n" : std::string();
            if (any && !whole && !p.code) {
                Rewrite anew;
                if (wanted.empty()) {
                    begin = p.begin;
                    end = p.label.empty() ? EndOf(p) : p.end;
                    if (at == from) caret = begin;
                } else if (!Balanced(Copy(begin, end)) || (own && StartsBlock(Copy(p.begin, begin) + Copy(end, p.end))) || !Says(p, Copy(p.begin, begin) + Copy(end, p.end), wanted)) {
                    if (!Rewritten(p, at.at, stop, {}, anew)) return;
                    begin = anew.begin;
                    end = anew.end;
                    left = std::move(anew.text);
                    if (at == from) {
                        caret = begin;
                        into = anew.last - begin;
                    }
                }
            }
            if (leads || (last && !(at == from) && wanted.empty() && p.followed)) {
                for (Replacement& edit : NoBlock(p, leads ? p.begin : p.end)) edits.push_back(std::move(edit));
            }
            if (end > begin) edits.push_back({begin, end - begin, std::move(left)});
            Position next;
            if (last || !NextParagraph(at, next) || to < next) break;
            at = next;
        }
        // In the order of the Markdown, where a caption lies in its picture's or behind its table.
        std::stable_sort(edits.begin(), edits.end(), [](const Replacement& x, const Replacement& y) { return x.pos != y.pos ? x.pos < y.pos : x.len > y.len; });
        std::vector<Replacement> made;
        std::ptrdiff_t shift = 0;
        for (Replacement& edit : edits) {
            if (!made.empty() && made.back().pos + made.back().len > edit.pos) continue;
            if (edit.pos < caret) {
                if (edit.pos + edit.len > caret) caret = edit.pos;
                else shift += static_cast<std::ptrdiff_t>(edit.text.size()) - static_cast<std::ptrdiff_t>(edit.len);
            }
            const size_t behind = made.empty() ? 0 : made.back().pos + made.back().len;
            if (!made.empty() && behind >= caret && AllBlank(Copy(LineStart(made.back().pos), made.back().pos)) && made.back().text.empty() && edit.text.empty() && LineStart(behind) == LineStart(edit.pos) && AllBlank(Copy(behind, edit.pos))) made.back().len = edit.pos + edit.len - made.back().pos;
            else made.push_back(std::move(edit));
        }
        for (Replacement& edit : made) {
            // Blanks behind what began a line are not to make code of the rest.
            const size_t end = edit.pos + edit.len, blanks = std::min(Copy(end, LineEnd(end)).find_first_not_of(' '), LineEnd(end) - end);
            if (edit.pos >= caret && edit.text.empty() && LineStart(end) <= edit.pos && AllBlank(Copy(LineStart(edit.pos), edit.pos)) && edit.pos - LineStart(edit.pos) + blanks >= 4) edit.len += blanks;
        }
        Apply(std::move(made), static_cast<size_t>(static_cast<std::ptrdiff_t>(caret + into) + shift));
        // The caret is in the first one, for its place before the page tells (GhostOf).
        inCode_ = inCodeBlock_ = a.code;
        inCell_ = a.cell;
        inHeading_ = a.style->role == doc::Role::Heading;
        inCaption_ = a.caption;
        return;
    }
    // The first paragraph goes on with the rest of the last one.
    const std::string head = Copy(a.begin, std::max(a.begin, map_->SourceOf(from)));
    size_t tailAt = b.end, tailEnd = b.end;
    map_->SourceRange(to, b.textEnd, tailAt, tailEnd);
    std::string tail = Relined(Copy(tailAt, b.end), Continuation(b.prefix), Continuation(a.prefix));
    if (AllBlank(tail)) tail.clear();
    const bool flat = a.style->role == doc::Role::Heading;
    if (flat) tail = OneLine(tail);
    const std::string wanted = Plain(TextOf(a, a.at.at, from.at) + TextOf(b, to.at, b.textEnd));
    const std::string line = OneLine(head + tail);
    if (Balanced(line) && Plain(Shown(line, a.Place())) == wanted && !StartsBlock(line) && !(flat && a.prefix.find('#') == std::string::npos)) {
        const size_t begin = a.begin + head.size();
        std::vector<Replacement> edits(1, {begin, EndOf(b) - begin, tail + a.label});
        if (InItem(a) != InItem(b)) KeepDash(EndOf(b), InItem(b), edits);
        Apply(std::move(edits), begin);
        return;
    }
    size_t caret = 0;
    std::vector<doc::InlineSpan> front = Spans(a, a.at.at, from.at, false), rest = Spans(b, to.at, b.textEnd);
    front.insert(front.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end()));
    std::string text = Written(Paired(std::move(front)), a);
    caret = Behind(TextOf(a, a.at.at, from.at), text, a);
    if (flat) text = OneLine(text);
    const std::string marks = flat && a.prefix.find('#') == std::string::npos ? Hashes(a) : std::string();   // for the line under it
    std::vector<Replacement> edits(1, {a.begin, EndOf(b) - a.begin, marks + text + a.label});
    if (InItem(a) != InItem(b)) KeepDash(EndOf(b), InItem(b), edits);
    Apply(std::move(edits), a.begin + marks.size() + std::min(caret, text.size()));
}

// Whether taking what is selected up to `to` would take the words of a caption with its picture, the paragraph
// before it, though some of them are not selected.
bool PageEditor::TakesPicture(const Position& picture, const Position& to) const {
    Position next;
    Paragraph caption;
    return NextParagraph(picture, next) && next.part == to.part && next.paragraph == to.paragraph && Find(next, caption) &&
           caption.caption == Caption::Figure && to.at < caption.textEnd;
}

} // namespace rgui
