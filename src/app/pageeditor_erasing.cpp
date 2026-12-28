// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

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
        if (heading && (ClosesHeading(text) || NameOf(text) != std::string::npos)) return false;
        return Plain(Shown(item ? OneLine(text) : AsRead(text), place)) == wanted;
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

// Makes a heading a paragraph.
void PageEditor::NoHeading(const Paragraph& p) {
    std::vector<Replacement> edits;
    const size_t hash = p.prefix.find('#');
    if (hash != std::string::npos) {
        edits.push_back({p.lineStart + hash, p.begin - p.lineStart - hash, ""});
        edits.push_back({p.end, LineEnd(p.end) - p.end, ""});   // a closing "##"
    } else {
        const size_t line = LineEnd(p.end);
        if (line < editor_.Buffer().Size()) edits.push_back({line, LineEnd(line + 1) - line, ""});   // the line under it
    }
    const size_t caret = p.lineStart + (hash != std::string::npos ? hash : p.prefix.size());
    bool anew = false;
    std::string content;
    if (!ContentIn(p, doc::InlinePlace::Line, false, content, anew)) return;
    if (anew) edits.push_back({p.begin, p.end - p.begin, std::move(content)});
    Apply(std::move(edits), caret);
}

// Makes an item a paragraph, set off from the items around it.
void PageEditor::NoItem(const Paragraph& p, const ui::markdown::LinePrefix& prefix) {
    const size_t size = editor_.Buffer().Size();
    const std::string quotes = p.prefix.substr(0, prefix.quoteEnd);
    const size_t from = p.lineStart + prefix.quoteEnd;
    std::string before;
    if (p.lineStart > 0 && !BlankAt(LineStart(p.lineStart - 1))) before = "\n" + quotes;
    std::vector<Replacement> edits;
    edits.push_back({from, p.begin - from, before});
    const std::string content = Copy(p.begin, std::min(p.end, LineEnd(p.begin)));
    const bool heading = p.prefix.find('#') != std::string::npos;
    if (heading) edits[0].len = p.lineStart + p.prefix.find('#') - from;   // it stays one
    std::string text = NoCaption(NoMark(AsText(content, false)), p);
    if (text != content && !heading && !p.whole) edits.push_back({p.begin, content.size(), std::move(text)});
    // Its other lines lose their indentation.
    const size_t width = edits[0].len, end = std::max(p.end, EndOf(p));   // with the line under a heading
    for (size_t line = LineEnd(p.begin); line < end; line = LineEnd(line + 1)) {
        size_t blanks = 0;
        const size_t start = line + 1 + prefix.quoteEnd;
        while (blanks < width && start + blanks < end && Blank(editor_.Buffer().At(start + blanks))) blanks++;
        edits.push_back({start, blanks, ""});
    }
    const size_t line = LineEnd(end);
    if (line < size && !BlankAt(line + 1)) edits.push_back({line, 0, "\n" + TrimmedEnd(quotes)});
    KeepDash(line, true, edits);
    if (line < size) MoveInside(line + 1, p, quotes, edits);
    const size_t kept = p.begin - from - width;
    Apply(std::move(edits), from + before.size() + kept);
}

// Takes one level of quotation off each of a paragraph's lines.
void PageEditor::NoQuote(const Paragraph& p) {
    std::vector<Replacement> edits;
    size_t caret = p.begin;
    for (size_t start = p.lineStart;; start = LineEnd(start) + 1) {
        const std::string line = Copy(start, std::min(LineEnd(start), start + ui::markdown::kLinePrefixBytes));
        const size_t mark = line.find_first_not_of(" \t");
        if (mark != std::string::npos && line[mark] == '>') {
            size_t length = mark + 1;
            if (length < line.size() && Blank(line[length])) length++;
            std::string with;
            if (start == p.lineStart && start > 0 && !BlankAt(LineStart(start - 1))) with = "\n";
            if (start == p.lineStart) caret = caret - length + with.size();
            edits.push_back({start, length, with});
        }
        if (LineEnd(start) >= p.end) break;
    }
    const size_t line = LineEnd(p.end);
    if (line < editor_.Buffer().Size() && !BlankAt(line + 1)) edits.push_back({line, 0, "\n"});
    Apply(std::move(edits), caret);
}

// Takes the list marker, the heading's or a quote's off a paragraph; false when it has none.
bool PageEditor::RemoveMarker(const Paragraph& p) {
    if (p.led) return false;
    if (IsTitle(p)) return true;   // which makes the quote an alert
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(p.prefix);
    if (p.style->role == doc::Role::Heading && !prefix.list) {
        NoHeading(p);
        return true;
    }
    if (prefix.list) {
        if (prefix.indent >= 2) return Indent(true);
        NoItem(p, prefix);
        return true;
    }
    if (!prefix.quote) return false;
    NoQuote(p);
    return true;
}

// Whether a paragraph is a task without text, whose box shows as text.
bool PageEditor::LoneBox(const Paragraph& p) const {
    const std::string content = p.item ? Copy(p.begin, std::min(p.end, p.begin + 4)) : std::string();
    return content == "[ ]" || content == "[x]" || content == "[X]";
}

// The start of the first line behind a paragraph that is not blank.
size_t PageEditor::BehindBlanks(const Paragraph& p) const {
    const size_t size = editor_.Buffer().Size();
    size_t line = LineEnd(EndOf(p)) + 1;
    while (line < size && AllBlank(OneLine("\n" + Copy(line, LineEnd(line))))) line = LineEnd(line) + 1;
    return std::min(line, size);
}

// The marks of a heading.
std::string PageEditor::Hashes(const Paragraph& p) { return std::string(p.style->level, '#') + " "; }

// What goes, or stays, in place of a join: a task without text, a rule, a page break or what else is between them; false when
// they can be one.
bool PageEditor::JoinPast(const Paragraph& first, const Paragraph& second) {
    const doc::Role role = first.style->role;
    if (LoneBox(second)) {
        // A task without text goes.
        const bool apart = AllBlank(OneLine("\n" + Copy(LineEnd(first.end), second.lineStart)));   // but for comments
        const size_t end = apart ? LineEnd(first.end) : second.lineStart - 1, next = LineEnd(second.end);
        Apply({{end, next - end, ""}}, first.end);
        return true;
    }
    if (role == doc::Role::Rule) {
        // The rule above goes.
        const size_t from = first.lineStart, to = std::min(BehindBlanks(first), second.lineStart);
        const std::string apart = GoesOn(from) ? "\n" : "";   // what was no paragraph with it
        Apply({{from, to - from, apart}}, second.begin - (to - from) + apart.size());
        return true;
    }
    if (second.style->role == doc::Role::Rule) {
        const size_t from = second.lineStart, to = std::min(LineEnd(second.end) + 1, editor_.Buffer().Size());
        Apply({{from, to - from, GoesOn(from) && !AllBlank(Copy(to, LineEnd(to))) ? "\n" : ""}}, first.end);
        return true;
    }
    if (first.end > second.begin) return true;
    // A page break between them goes first; the caret only moves over what else there shows no paragraph.
    if (!first.code) {
        for (size_t line = LineEnd(first.end); line < second.lineStart;) {
            const size_t start = line + 1, stop = LineEnd(start);
            line = stop;
            if (start >= second.lineStart) break;
            const std::string text = Copy(start, stop);
            const std::string_view content = std::string_view(text).substr(ui::markdown::ParseLinePrefix(text).quoteEnd);
            if (AllBlank(content) || content.find_first_not_of("=- \t") == std::string_view::npos) continue;
            const bool breaks = Begins(content, "\\pagebreak") || Begins(content, "\\newpage");
            if (breaks) Apply({{start, stop - start, ""}}, second.begin - (stop - start));
            else MoveTo(first.End(), false);
            return true;
        }
    }
    return false;
}

// Whether two paragraphs are of kinds that can be one: names, captions and notes stay for themselves, so do cells and pictures
// that are a block, code beside text, two blocks of code, and a picture where none shows.
bool PageEditor::Joinable(const Paragraph& first, const Paragraph& second) const {
    const auto stays = [](const Paragraph& p) {
        return p.cell || p.named || p.caption != Caption::None || p.style->role == doc::Role::Note || p.style->role == doc::Role::Figure;
    };
    if (stays(first) || stays(second) || first.code != second.code) return false;
    return !(first.code && LineEnd(first.end) + 1 != second.lineStart) && (TakesPictures(first) || !HasPicture(second));
}

// Puts `second` behind `first`, the paragraph before it; where they cannot be one the caret only moves over.
void PageEditor::Join(const Paragraph& first, const Paragraph& second) {
    // An alert's title is no text of it, what is embedded a block; a heading names no formula.
    const bool embed = obsidian_ && Copy(second.begin, std::min(second.end, second.begin + 3)) == "![[";
    if (IsTitle(first) || embed || (first.style->role == doc::Role::Heading && second.followed)) {
        MoveTo(first.End(), false);
        return;
    }
    if (!Joinable(first, second)) {
        const bool text = !second.cell && !second.code && !second.led && second.caption == Caption::None;
        const bool nothing = text && second.empty && AllBlank(Copy(second.begin, second.end));
        if (!nothing) {
            MoveTo(first.End(), false);
            return;
        }
        // An empty paragraph goes.
        size_t from = second.lineStart;
        while (from > 0 && Blank(editor_.Buffer().At(from - 1))) from--;
        if (from > 0) from--;
        Apply({{from, second.end - from, ""}}, std::min(from, map_->SourceOf(first.End())));
        return;
    }
    if (JoinPast(first, second)) return;
    if (first.code) PutCode(first, first.end, second.begin, {});
    else JoinText(first, second);
}

// Puts the text of `second` behind that of `first`: as it is written where that says the same, else both written anew.
void PageEditor::JoinText(const Paragraph& first, const Paragraph& second) {
    const bool heading = first.style->role == doc::Role::Heading;
    // A comment before a picture.
    const std::string kept = second.prefix.substr(std::min(second.prefix.find("<!--"), second.prefix.size()));
    std::string tail = kept + Relined(Copy(second.begin, second.end), Continuation(second.prefix), Continuation(first.prefix));
    if (heading) tail = OneLine(tail);
    const std::string head = Copy(first.begin, first.end);
    // Behind a backslash, which would not show, a reference would be none; and the engine reads a link over a formula.
    const bool group = Begins(tail, "[") && tail.find('@') < tail.find(']');
    const bool refers = group || Begins(tail, "@") || Begins(TextOf(second, second.at.at, second.textEnd), "@");
    std::string lead, rest, none;   // of the sentences they are pieces of
    if (first.led) Beside(first, lead, none);
    if (second.followed) Beside(second, none, rest);
    if ((!head.empty() && head.back() == '\\' && refers) || (lead.find('[') != std::string::npos && tail.find("](") != std::string::npos)) {
        MoveTo(first.End(), false);
        return;
    }
    // Styles that would touch are written anew. Nor may the first begin a link that a picture's brackets end, or both be the
    // words of a listing beside them.
    const std::string line = head + tail;
    const bool touch = !head.empty() && !tail.empty() && (head.back() == '\\' || (head.back() == tail[0] && Punctuation(tail[0])));
    const bool words = first.caption == Caption::None && IsCaption(line);
    const bool captioned = words && (BesideCode(second) || (!IsCaption(TrimmedEnd(head)) && BesideCode(first)));
    const bool links = Has(head, '[') && Has(tail, "![");
    const bool turns = (heading && ClosesHeading(line)) || (Blocks(first, line) && !Blocks(first, head));
    const auto says = [&] {
        const std::string both = Shown(lead + AsRead(head), first.Place()) + Shown(AsRead(tail) + rest, second.Place());
        return Reading(first, lead + line + rest) == Plain(both);
    };
    const bool anew = touch || captioned || links || turns || !says();
    const std::string apart = Apart(second, tail);
    std::string text;
    size_t from = first.end, caret = 0;
    if (anew) {
        if (!JoinedAnew(first, second, kept, captioned, text, caret)) {
            MoveTo(first.End(), false);
            return;
        }
        from = first.begin;
    } else {
        text = std::move(tail);
    }
    std::vector<Replacement> edits;
    if (heading && first.prefix.find('#') == std::string::npos) edits.push_back({first.begin, 0, Hashes(first)});   // for the line under it
    caret = from + (edits.empty() ? 0 : edits[0].text.size()) + std::min(caret, text.size());
    edits.push_back({from, EndOf(second) - from, text + first.label + apart});
    if (InItem(second) != InItem(first)) KeepDash(EndOf(second), InItem(second), edits);
    Apply(std::move(edits), caret);
}

// The texts of two paragraphs as one of the first's kind, `kept` between them, and where in it the second begins. `captioned`:
// it is not to be a caption. False when there is no way to write it.
bool PageEditor::JoinedAnew(const Paragraph& first, const Paragraph& second, const std::string& kept, bool captioned, std::string& text,
                            size_t& caret) const {
    const bool heading = first.style->role == doc::Role::Heading;
    Paragraph both = first;
    both.followed = second.followed;
    std::vector<doc::InlineSpan> spans = Spans(first, first.at.at, first.textEnd), behind = Spans(second, second.at.at, second.textEnd);
    if (!kept.empty()) spans.push_back(RawSpan(kept));
    spans.insert(spans.end(), std::make_move_iterator(behind.begin()), std::make_move_iterator(behind.end()));
    const std::string head = Copy(first.begin, first.end);
    const auto written = [&] {
        std::string all = Written(spans, both);
        if (heading) return OneLine(all);
        if (!StartsBlock(head)) all = NoFirstMark(std::move(all));
        return LineEnd(second.end) > second.end ? NoLastMark(std::move(all)) : all;
    };
    text = written();
    if (captioned && IsCaption(text)) text.replace(text.find(':'), 1, Backslashed(':'));
    if (Blocks(first, text) && !Blocks(first, head)) return false;
    const std::string shown = TextOf(first, first.at.at, first.textEnd);
    const std::string joined = Letters(shown + TextOf(second, second.at.at, second.textEnd));
    caret = Behind(shown, text, both);
    if (Letters(Reading(first, text)) == joined) return true;
    both.led = true;   // each sign that may be read otherwise as text
    text = written();
    // Pictures side by side count as two there, which are one of the page.
    caret = Behind(Shown(Spans(first, first.at.at, first.textEnd), first.Place()), text, both);
    // Where not all of it is known here it is written as well as it can be.
    const auto known = [&](const Paragraph& p) { return Reading(p, Copy(p.begin, p.end)) == Plain(TextOf(p, p.at.at, p.textEnd)); };
    return Letters(Reading(first, text)) == joined || !known(first) || !known(second);
}

// What sets off the line below a paragraph whose text, `tail`, goes elsewhere: one that was not in it, or would be the line
// under a heading.
std::string PageEditor::Apart(const Paragraph& p, const std::string& tail) const {
    const size_t line = LineEnd(p.end);
    if (line >= editor_.Buffer().Size() || p.style->role == doc::Role::Heading) return {};
    const bool thing = IsPicture(tail) || tail.compare(0, 4, "<!--") == 0;
    if (p.end != line && !(thing && AllBlank(Copy(p.end, line)))) return {};
    const std::string next = Copy(line + 1, LineEnd(line + 1));
    if (AllBlank(next)) return {};
    const bool marks = next.find_first_not_of("-= \t", ui::markdown::ParseLinePrefix(next).quoteEnd) == std::string::npos;
    if (!thing && !marks && (!StartsBlock(next, true) || StartsBlock(next))) return {};
    return "\n" + TrimmedEnd(Continuation(p.prefix));
}

void PageEditor::EraseNow(bool forward, bool word) {
    Position begin, end;
    if (Selection(begin, end)) {
        EraseRange(begin, end);
        return;
    }
    Paragraph p, other;
    if (!Find(caret_, p)) return;
    if (!forward && EraseSpace(p, word)) return;
    if (!p.empty && EraseStep(forward, word)) return;
    Position beside;
    if (forward) {
        if (!NextParagraph(caret_, beside) || !Find(beside, other)) return;
        if (p.empty && !p.cell && !p.code && !other.cell && other.lineStart > p.lineStart) EraseEmpty(p, other);
        else Join(p, other);
        return;
    }
    // The markers before a cell are its table's, those before code its block's.
    if (p.caption == Caption::None && !p.cell && !p.code && RemoveMarker(p)) return;
    if (PreviousParagraph(caret_, beside) && Find(beside, other)) Join(other, p);
}

// Takes the space before the caret where the page does not show it as a character of its own: the one typed in an empty
// paragraph, or one of those side by side, a line's end among them, of which the page has one. False when there is none.
bool PageEditor::EraseSpace(const Paragraph& p, bool word) {
    const size_t at = editor_.Caret(), line = LineStart(at);
    const auto blank = [&](size_t i) { return i < editor_.Buffer().Size() && Blank(editor_.Buffer().At(i)); };
    bool goes = false;
    if (p.empty && !p.code) {
        const std::string head = Copy(line, std::min(at, line + ui::markdown::kLinePrefixBytes));
        const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(head);
        const size_t from = p.style->role == doc::Role::Heading ? p.begin : line + (prefix.list || prefix.quote ? prefix.markerEnd : 0);
        goes = at > from && blank(at - 1) && (!p.cell || (at > 1 && blank(at - 2)));
    } else if (!p.empty && !word) {
        goes = at > p.begin + 1 && at <= LineEnd(p.end) && blank(at - 1) && !OnlyOf(Copy(line, at), " \t>") &&
               (blank(at - 2) || blank(at) || at == LineEnd(at) || HidesBlank(Copy(at, LineEnd(at))));
    }
    if (goes) Apply({{at - 1, 1, ""}}, at - 1);
    return goes;
}

// Takes the letter or the word next to the caret in its paragraph; false when there is none.
bool PageEditor::EraseStep(bool forward, bool word) {
    const Position to = Beyond(caret_, forward, word);
    if (!OneParagraph(to, caret_) || to == caret_) return false;
    // What stands before a paragraph's own text (a task's box, a heading's number) is not to erase.
    size_t begin = 0, end = 0;
    const Position left = std::min(to, caret_), right = std::max(to, caret_);
    if (map_->SourceRange(left, right.at, begin, end)) {
        EraseRange(left, right);
        return true;
    }
    if (!forward) return false;
    MoveTo(to, false);
    EraseNow(true, word);
    return true;
}

// Takes the empty paragraph `p` with the blank lines behind it; `next` stays what it is, as a caption may stand behind what it
// is the caption of.
void PageEditor::EraseEmpty(const Paragraph& p, const Paragraph& next) {
    // A rule would begin the front matter; and the rest of a sentence or of an item, or what does not show, stays.
    const bool front = p.lineStart == 0 && Copy(next.lineStart, std::min(next.lineStart + 3, editor_.Buffer().Size())) == "---";
    if (front || p.led || (p.item && !next.item) || !AllBlank(Copy(p.begin, p.end))) {
        MoveTo(next.at, false);
        return;
    }
    const size_t from = p.lineStart, gone = std::min(BehindBlanks(p), next.lineStart) - from;
    const std::string apart = GoesOn(from) ? "\n" : "";
    Apply({{from, gone, apart}}, next.begin - gone + apart.size());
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

// The edits that keep what stands on a line from `at` on, which is its beginning now, from starting a block.
std::vector<ui::TextEditor::Replacement> PageEditor::NoBlock(const Paragraph& p, size_t at) const {
    while (at < editor_.Buffer().Size() && Blank(editor_.Buffer().At(at))) at++;
    const std::string rest = Copy(at, LineEnd(at)), text = AsText(rest, false);
    if (const size_t comment = rest.compare(0, 4, "<!--") == 0 ? rest.find("-->") : std::string::npos; comment != std::string::npos) {
        // On a line of its own, or the text would be HTML; what is behind it begins a line too then.
        if (AllBlank(std::string_view(rest).substr(comment + 3))) return {};
        const std::string container = Continuation(p.prefix);
        std::vector<Replacement> edits = NoBlock(p, at + comment + 3);
        edits.insert(edits.begin(), {at + comment + 3, 0, "\n" + TrimmedEnd(container) + "\n" + container});
        return edits;
    }
    if (text == rest) return {};
    const size_t mark = static_cast<size_t>(std::mismatch(rest.begin(), rest.end(), text.begin(), text.end()).first - rest.begin());
    return {{at + mark, 1, text.substr(mark, text.size() - rest.size() + 1)}};
}

// Whether `p` may begin with so many blanks: they are not to make code of it, nor to move an item's text in when the next text is
// in it too.
bool PageEditor::MayLead(const Paragraph& p, size_t blanks) const {
    if (!p.item) return !Indented(p.prefix.substr(ui::markdown::ParseLinePrefix(p.prefix).quoteEnd) + std::string(blanks, ' '));
    const size_t size = editor_.Buffer().Size();
    size_t line = LineEnd(p.end) + 1;
    while (line < size && BlankAt(line)) line = LineEnd(line) + 1;
    const std::string text = Copy(std::min(line, size), std::min(LineEnd(std::min(line, size)), line + ui::markdown::kLinePrefixBytes));
    return !Blank(text[ui::markdown::ParseLinePrefix(text).quoteEnd]);
}

// The caret is at its paragraph's start, or behind a line break, before blanks, which are there or not.
void PageEditor::Lead(bool kept) {
    leads_ = editor_.Caret();
    kept_ = kept;
}

// Puts the blank back that would not stand there without text before it, which comes now.
void PageEditor::KeepLead() {
    const size_t at = editor_.Caret();
    if (at != leads_ || kept_) return;
    Apply({{at, 0, " "}}, at);
    Lead(true);
}

// Takes [begin, end) out of a paragraph's content, with what would mean something else without it.
void PageEditor::EraseText(const Paragraph& p, size_t begin, size_t end, uint32_t upTo, bool more) {
    const size_t size = editor_.Buffer().Size();
    const bool emptied = AllBlank(Copy(p.begin, begin) + Copy(end, p.end)), heading = p.style->role == doc::Role::Heading;
    size_t leads = 0;   // how many blanks it begins with then
    bool kept = true;
    // An emptied heading's closing marks, or the line under it, would be text.
    if (emptied && heading && p.label.empty()) end = std::max(end, EndOf(p));
    size_t caret = begin;
    size_t next = end;   // the line below
    while (next < size && Blank(editor_.Buffer().At(next))) next++;
    const std::string below = next < size && editor_.Buffer().At(next) == '\n' ? Copy(next + 1, LineEnd(next + 1)) : std::string();
    const ui::markdown::LinePrefix marks = ui::markdown::ParseLinePrefix(below);
    const std::string_view under = std::string_view(below).substr(marks.quoteEnd);
    const bool text = emptied && !marks.list && !AllBlank(under) && !StartsBlock(under);
    if (text && p.whole && !p.led) {
        // A picture on a line above text, which comes up.
        end = next + 1 + below.find_first_not_of(" \t>");
    } else if (!emptied && (begin == p.begin || BehindBreak(begin))) {
        // Blanks at the start, and behind a line break, stay for the text typed there.
        leads = std::min(PastBlanks(end), p.end) - end;
        kept = begin > p.begin || MayLead(p, leads);
        if (!kept) end += leads;
    }
    // Two bars side by side are no cell.
    const auto at = [&](size_t i) { return i < size ? editor_.Buffer().At(i) : '\0'; };
    const bool bars = p.cell && emptied && begin > 0 && at(begin - 1) == '|' && at(end) == '|';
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
    const bool same = Has("*_~`", mark) && !shown.empty() && shown.back() == mark;   // text, or the one beside it is
    const bool twice = end < p.end && mark == at(end) && Punctuation(mark);
    if (begin > p.begin && (more || same || twice)) {
        caret = p.begin + Behind(shown, Copy(p.begin, begin) + Copy(end, p.end), p);
    }
    Apply(std::move(edits), caret);
    if (leads > 0) Lead(kept);
}

// Two pictures side by side are one thing of the page: takes the one beside the caret; false for anything else.
bool PageEditor::EraseBeside(const Position& from, const Position& to, size_t begin, size_t end) {
    const std::string source = Copy(begin, end);
    if (!IsPicture(source) || source[0] == '[' || (caret_ != from && caret_ != to)) return false;
    if (map_->ChunkOf(from).Text(from.at, to.at) != std::string_view(doc::kObject, doc::kObjectBytes)) return false;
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

// Takes [begin, end) out of a paragraph's content, with the delimiters that would be left without text, where that says
// `wanted`; false when it does not.
bool PageEditor::EraseSimply(const Paragraph& a, size_t begin, size_t end, uint32_t upTo, const std::string& wanted) {
    for (int widen = 0; widen < 8; widen++) {
        const std::string head = Copy(a.begin, begin), tail = Copy(end, a.end);
        const std::string line = head + tail;
        // A link or an element left without text shows nothing, but is there.
        const bool hollow = (Ends(head, "[") && Begins(tail, "](")) || (Ends(head, ">") && Begins(tail, "</"));
        // Nor do delimiters without text, as in a heading.
        const auto same = std::mismatch(tail.begin(), tail.end(), head.rbegin(), head.rend());
        const size_t marks = std::min<size_t>(static_cast<size_t>(same.first - tail.begin()), tail.find_first_not_of("*_~"));
        const bool bare = marks > 0 && Says(a, head.substr(0, head.size() - marks) + tail.substr(marks), wanted);
        const bool escapes = !head.empty() && head.back() == '\\' && !tail.empty() && Punctuation(tail[0]);   // what is a backslash itself
        if (!hollow && !bare && !escapes && Balanced(Copy(begin, end)) && Says(a, line, wanted)) {
            EraseText(a, begin, end, upTo, widen > 0);
            return true;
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
    return false;
}

// Takes [from, to) out of one paragraph.
void PageEditor::EraseWithin(const Position& from, const Position& to, const Paragraph& a) {
    size_t begin = 0, end = 0;
    if (!map_->SourceRange(from, to.at, begin, end)) return;
    if (a.code) {
        PutCode(a, begin, end, {});
        return;
    }
    const std::string wanted = Plain(TextOf(a, a.at.at, from.at) + TextOf(a, to.at, a.textEnd));
    if (EraseBeside(from, to, begin, end)) return;
    // Comments before the text or behind it stay.
    for (size_t comment = CommentEnd(Copy(begin, end)); comment > 0; comment = CommentEnd(Copy(begin, end))) {
        begin += comment;
        while (begin < end && Blank(editor_.Buffer().At(begin)) && editor_.Buffer().At(begin + 1) == '<') begin++;
    }
    // A line left with tags alone would begin a block of HTML.
    const size_t left = std::max(a.begin, LineStart(begin)), stop = LineEnd(end);
    const std::string tags = Copy(left, begin);
    const bool tagged = stop < a.end && begin > left && tags[0] == '<' && tags.back() == '>' && Shown(tags, a.Place()).empty();
    if (tagged && AllBlank(Copy(end, stop))) {
        end = std::min(stop + 1 + Copy(stop + 1, a.end).find_first_not_of(" \t>"), a.end);
    }
    // The line behind a line break stays without text, as one just begun.
    const size_t line = LineStart(begin);
    if (end == a.end && !a.followed && line > a.begin + 2 && Copy(line - 3, line - 1) == "  " && OnlyOf(Copy(line, begin), " \t>")) {
        EraseText(a, begin, end, from.at, false);
        return;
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
    // The blank behind the first word of a link would be at the link's start, where none shows. Code shows its own, but in a heading.
    const bool first = from.at <= FirstAt(from) && begin > a.begin && end < a.end && Has(" \t\n", editor_.Buffer().At(end));
    const bool own = first && editor_.Buffer().At(begin - 1) == '`' && a.style->role != doc::Role::Heading;
    if ((!first || own) && EraseSimply(a, begin, end, from.at, wanted)) return;
    // What shows nothing before the text stays.
    std::vector<doc::InlineSpan> hidden = Spans(a, from.at, to.at);
    const auto shows = [&](const doc::InlineSpan& span) { return !span.raw || !Shown(span.text, doc::InlinePlace::Line).empty(); };
    hidden.erase(std::find_if(hidden.begin(), hidden.end(), shows), hidden.end());
    Rewrite anew;
    if (!Rewritten(a, from.at, to.at, hidden, anew)) return;
    // As in EraseText, the blank behind it stays, or the line break.
    const char next = to.at < a.textEnd ? map_->ChunkOf(to).text[to.at] : '\0';
    const bool begins = anew.begin == a.begin && anew.last == a.begin, stays = begins && (next == ' ' || next == '\n');
    const bool kept = !begins || next == '\n' || MayLead(a, 1);
    if (begins) anew.text.erase(0, std::min(anew.text.find_first_not_of(' '), anew.text.size()));
    if (stays && Begins(anew.text, "[ ")) anew.text.erase(1, 1);   // a link's own
    if (stays && kept) anew.text.insert(0, next == '\n' ? "<br>" : " ");
    Put(anew, anew.last);
    if (stays || (next == ' ' && BehindBreak(editor_.Caret()))) Lead(kept);
}

// Takes what is before `to` in `b` with the lines from the first one of `a` on; `b` stays what it is.
void PageEditor::EraseLines(const Position& to, const Paragraph& a, const Paragraph& b) {
    const ui::markdown::LinePrefix over = ui::markdown::ParseLinePrefix(a.prefix), under = ui::markdown::ParseLinePrefix(b.prefix);
    // Text above it that went for itself still does.
    const auto apart = [&](size_t below) {
        if (!GoesOn(a.lineStart) || AllBlank(Copy(below, LineEnd(below)))) return std::string();
        return TrimmedEnd(a.prefix.substr(0, over.quoteEnd)) + "\n";
    };
    // One deeper than the first is as deep then.
    std::string prefix = b.prefix;
    const bool deeper = under.list && under.quoteEnd == over.quoteEnd && under.indent > over.indent;
    if (deeper) prefix.erase(under.quoteEnd, under.indent - over.indent);
    if (to.at <= FirstAt(to)) {
        prefix.insert(0, apart(b.lineStart));
        Apply({{a.lineStart, b.begin - a.lineStart, prefix}}, a.lineStart + prefix.size());
        return;
    }
    const std::string wanted = Plain(TextOf(b, to.at, b.textEnd));
    if (wanted.empty()) {
        // What is typed next would go on in the text right above: an item stays, without text.
        const std::string container = a.prefix.substr(0, over.quoteEnd);
        const std::string left = !GoesOn(a.lineStart) ? std::string() : over.list ? a.prefix : TrimmedEnd(container) + "\n" + container;
        std::vector<Replacement> edits(1, {a.lineStart, EndOf(b) - a.lineStart, left + TextBelow(b)});
        if (b.item && LineEnd(b.end) < editor_.Buffer().Size()) MoveInside(LineEnd(b.end) + 1, b, container, edits);
        Apply(std::move(edits), a.lineStart + left.size());
        return;
    }
    size_t tailAt = b.end, tailEnd = b.end;
    map_->SourceRange(to, b.textEnd, tailAt, tailEnd);
    std::string tail = Copy(tailAt, b.end);
    if (!Balanced(tail) || Reading(b, tail) != wanted || StartsBlock(tail)) tail = Written(Paired(Spans(b, to.at, b.textEnd)), b);
    prefix.insert(0, apart(b.lineStart));
    const bool leads = Begins(tail, " "), kept = !leads || MayLead(b, 1);
    if (!kept) tail.erase(0, tail.find_first_not_of(' '));
    Apply({{a.lineStart, b.end - a.lineStart, prefix + tail}}, a.lineStart + prefix.size());
    if (leads) Lead(kept);
}

// What EraseSeveral takes of several paragraphs. The caret comes `into` what is written at `caret`.
struct PageEditor::Erasure {
    Position from;
    Position to;
    std::vector<Replacement> edits;
    size_t caret = 0;
    size_t into = 0;
    size_t whole = 0;           // how many of `edits` there are up to the last one that takes whole paragraphs,
    size_t below = 0;           // and where the first line with text below those begins
};

// Makes the edits of EraseSeveral, some of which lie in others.
void PageEditor::ApplyErasure(Erasure all) {
    // In the order of the Markdown, where a caption lies in its picture's or behind its table.
    const auto order = [](const Replacement& x, const Replacement& y) { return x.pos != y.pos ? x.pos < y.pos : x.len > y.len; };
    std::stable_sort(all.edits.begin(), all.edits.end(), order);
    std::vector<Replacement> made;
    size_t caret = all.caret;
    std::ptrdiff_t shift = 0;
    for (Replacement& edit : all.edits) {
        if (!made.empty() && made.back().pos + made.back().len > edit.pos) continue;
        if (edit.pos < caret) {
            if (edit.pos + edit.len > caret) caret = edit.pos;
            else shift += static_cast<std::ptrdiff_t>(edit.text.size()) - static_cast<std::ptrdiff_t>(edit.len);
        }
        // Two that leave only blanks before them on a line and between them are one.
        const Replacement* const last = made.empty() ? nullptr : &made.back();
        const size_t behind = last ? last->pos + last->len : 0;
        const bool one = last && behind >= caret && last->text.empty() && edit.text.empty() && LineStart(behind) == LineStart(edit.pos) &&
                         AllBlank(Copy(LineStart(last->pos), last->pos)) && AllBlank(Copy(behind, edit.pos));
        if (one) made.back().len = edit.pos + edit.len - last->pos;
        else made.push_back(std::move(edit));
    }
    for (Replacement& edit : made) {
        // Blanks behind what began a line are not to make code of the rest.
        const size_t end = edit.pos + edit.len, blanks = std::min(Copy(end, LineEnd(end)).find_first_not_of(' '), LineEnd(end) - end);
        const std::string before = Copy(LineStart(edit.pos), edit.pos);
        const bool begins = edit.text.empty() && LineStart(end) <= edit.pos && AllBlank(before);
        if (edit.pos >= caret && begins && before.size() + blanks >= 4) edit.len += blanks;
    }
    Apply(std::move(made), static_cast<size_t>(static_cast<std::ptrdiff_t>(caret + all.into) + shift));
}

// Takes the lines of the paragraph `p`, in one edit with the paragraphs above that go and the blank lines between them.
void PageEditor::EraseWhole(const Paragraph& p, Erasure& all) const {
    if (all.whole == 0 || all.below != p.lineStart) {
        all.edits.push_back({p.lineStart, 0, ""});
        all.whole = all.edits.size();
    }
    all.below = BehindBlanks(p);
    Replacement& edit = all.edits[all.whole - 1];
    const size_t size = editor_.Buffer().Size(), end = std::min(LineEnd(EndOf(p)) + 1, size);
    edit.len = end - edit.pos;
    const bool joins = all.below == end && end < size && GoesOn(edit.pos);   // what is above and below them
    edit.text = joins ? TrimmedEnd(Continuation(p.prefix)) + "\n" : std::string();
}

// Takes the line of code `p` with its end, unless the selection begins or ends in it.
void PageEditor::EraseCodeLine(const Position& at, const Paragraph& p, Erasure& all) const {
    const bool edge = at == all.from || OneParagraph(at, all.to);
    size_t begin = 0, end = 0, mark = 0;
    const bool any = map_->SourceRange(at, OneParagraph(at, all.to) ? all.to.at : p.textEnd, begin, end);
    if (!edge && !AtFence(p, mark)) {
        begin = p.lineStart;
        end = std::min(LineEnd(p.end) + 1, editor_.Buffer().Size());
    }
    if (any && edge) (void)WidenFence(p, Copy(p.lineStart, begin) + Copy(end, LineEnd(end)), all.edits);
    if (end > begin) all.edits.push_back({begin, end - begin, ""});
}

// Takes the text [at, stop) of the paragraph `p`, where `wanted` is what stays of it; false when it cannot be written without.
bool PageEditor::EraseSome(const Position& at, uint32_t stop, const Paragraph& p, const std::string& wanted, Erasure& all) const {
    const bool first = at == all.from, last = OneParagraph(at, all.to);
    size_t begin = 0, end = 0;
    // Whether what stays of a sentence behind its formula begins a line now.
    const auto lineBefore = [&](size_t of) { return Copy(LineStart(of), of); };
    const size_t start = map_->SourceOf(all.from);
    const bool own = last && p.led && (LineStart(p.begin) > start || AllBlank(lineBefore(start)));
    std::string left;
    if (!SplitsCaption(at, all.to) && map_->SourceRange(at, stop, begin, end)) {
        const auto rest = [&] { return Copy(p.begin, begin) + Copy(end, p.end); };
        if (wanted.empty()) {
            begin = p.begin;
            end = p.label.empty() ? EndOf(p) : p.end;
            if (first) all.caret = begin;
        } else if (!Balanced(Copy(begin, end)) || (own && StartsBlock(rest())) || !Says(p, rest(), wanted)) {
            Rewrite anew;
            if (!Rewritten(p, at.at, stop, {}, anew)) return false;
            begin = anew.begin;
            end = anew.end;
            left = std::move(anew.text);
            if (first) {
                all.caret = begin;
                all.into = anew.last - begin;
            }
        }
    }
    const bool leads = own && all.to.at <= p.at.at, follows = last && !first && wanted.empty() && p.followed;
    if (leads || follows) {
        for (Replacement& edit : NoBlock(p, leads ? p.begin : p.end)) all.edits.push_back(std::move(edit));
    }
    if (end > begin) all.edits.push_back({begin, end - begin, std::move(left)});
    return true;
}

// Takes from the paragraph `p` what is behind `at` in it and before `all.to`, or all of it when nothing stays to show; false
// when it cannot be written without.
bool PageEditor::EraseOne(const Position& at, const Paragraph& p, Erasure& all) const {
    if (p.code) {
        EraseCodeLine(at, p, all);
        return true;
    }
    const uint32_t stop = OneParagraph(at, all.to) ? all.to.at : p.textEnd;
    const std::string wanted = Plain(TextOf(p, p.at.at, at.at) + TextOf(p, stop, p.textEnd));
    const bool alone = !p.cell && !p.led && !p.followed && (p.caption == Caption::None || p.caption == Caption::Line);
    const bool noted = p.style->role == doc::Role::Note && all.from != map_->First();   // by a reference that may stay
    const bool goes = wanted.empty() && (!p.empty || p.whole) && at != all.from && !SplitsCaption(at, all.to);
    if (!goes || !alone || noted) return EraseSome(at, stop, p, wanted, all);
    EraseWhole(p, all);
    return true;
}

// Takes from each paragraph of [from, to) its part: tables keep their cells, code its fences, pictures their captions and
// formulas their names; those wholly inside go.
void PageEditor::EraseSeveral(const Position& from, const Position& to, const Paragraph& a) {
    Erasure all;
    all.from = from;
    all.to = to;
    all.caret = map_->SourceOf(from);
    Position at = from;
    do {
        Paragraph p;
        if (!Find(at, p)) break;
        if (!EraseOne(at, p, all)) return;
    } while (NextUpTo(at, to));
    ApplyErasure(std::move(all));
    // The caret is in the first one, for its place before the page tells (GhostOf).
    inCode_ = inCodeBlock_ = a.code;
    inIndented_ = a.code && Indented(a.prefix);
    inCell_ = a.cell;
    inHeading_ = a.style->role == doc::Role::Heading;
    inCaption_ = a.caption;
}

// Takes [from, to) of the page's text out of the document.
void PageEditor::EraseRange(const Position& from, const Position& to) {
    Paragraph a, b;
    if (!Find(from, a)) return;
    if (OneParagraph(from, to)) {
        EraseWithin(from, to, a);
        return;
    }
    if (!Find(to, b)) return;
    if (OneListing(a, b)) {
        PutCode(a, map_->SourceOf(from), map_->SourceOf(to), {});
        return;
    }

    // From a paragraph's start on: the lines before the last one go, and that stays what it is.
    const auto stays = [](const Paragraph& p) {
        const bool words = p.caption != Caption::None || p.style->role == doc::Role::Note || IsTitle(p);
        return words || p.cell || p.code || p.led || p.followed;
    };
    // What has a name goes as a whole with its caption.
    const bool named = b.named || (a.named && (from.at > FirstAt(from) || SplitsCaption(from, to)));
    const bool apart = named || stays(a) || stays(b) || (!TakesPictures(a) && HasPicture(b));
    if (!apart && from.at <= FirstAt(from) && b.lineStart >= a.lineStart) {
        EraseLines(to, a, b);
        return;
    }
    if (apart) EraseSeveral(from, to, a);
    else EraseAcross(from, to, a, b);
}

// Whether two lines of code are of one block.
bool PageEditor::OneListing(const Paragraph& a, const Paragraph& b) const {
    Paragraph p = a;
    Position at = a.at;
    while (p.code && !OneParagraph(at, b.at)) {
        const size_t next = LineEnd(p.end) + 1;
        if (!NextParagraph(at, at) || !Find(at, p) || p.lineStart != next) return false;
    }
    return p.code;
}

// What keeps the text right below the heading `p` a paragraph of its own when that goes: a blank line.
std::string PageEditor::TextBelow(const Paragraph& p) const {
    const size_t line = LineEnd(EndOf(p)) + 1;
    if (p.style->role != doc::Role::Heading || line >= editor_.Buffer().Size() || BlankAt(line)) return {};
    const std::string below = Copy(line, LineEnd(line));
    const bool text = !StartsBlock(std::string_view(below).substr(ui::markdown::ParseLinePrefix(below).quoteEnd));
    return text ? "\n" + TrimmedEnd(Continuation(p.prefix)) : std::string();
}

// Takes [from, to) out, from within `a` to within `b`: the first goes on with the rest of the last.
void PageEditor::EraseAcross(const Position& from, const Position& to, const Paragraph& a, const Paragraph& b) {
    std::string head = Copy(a.begin, std::max(a.begin, map_->SourceOf(from)));
    size_t tailAt = b.end, tailEnd = b.end;
    map_->SourceRange(to, b.textEnd, tailAt, tailEnd);
    std::string tail = Relined(Copy(tailAt, b.end), Continuation(b.prefix), Continuation(a.prefix));
    if (AllBlank(tail)) tail.clear();
    // Behind the last line's end there would be no place: a blank stands for it, but for a line break.
    const size_t end = tail.empty() ? head.rfind('\n') : std::string::npos;
    size_t blank = 0;
    if (end != std::string::npos && end > 0 && !Blank(head[end - 1]) && OnlyOf(std::string_view(head).substr(end + 1), " >")) {
        head.resize(end);
        tail = " ";
        blank = 1;
    }
    const bool flat = a.style->role == doc::Role::Heading;
    const std::string below = flat ? std::string() : TextBelow(b);
    if (flat) tail = OneLine(tail);
    const std::string wanted = Plain(TextOf(a, a.at.at, from.at) + TextOf(b, to.at, b.textEnd));
    const std::string line = OneLine(head + tail), blanks = Copy(EndOf(b), LineEnd(EndOf(b)));   // behind which a mark alone is an item's
    const bool ruled = flat && !Has(a.prefix, '#');   // by the line under it
    if (!ruled && Balanced(line) && Plain(Shown(line, a.Place())) == wanted && !StartsBlock(line + blanks)) {
        const size_t begin = a.begin + head.size();
        std::vector<Replacement> edits(1, {begin, EndOf(b) - begin, tail + a.label + below});
        if (InItem(a) != InItem(b)) KeepDash(EndOf(b), InItem(b), edits);
        Apply(std::move(edits), begin + blank);
        return;
    }
    size_t caret = 0;
    std::vector<doc::InlineSpan> front = Spans(a, a.at.at, from.at, false), rest = Spans(b, to.at, b.textEnd);
    front.insert(front.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end()));
    std::string text = Written(Paired(std::move(front)), a);
    if (!flat && StartsBlock(text + blanks) && !StartsBlock(Copy(a.begin, a.end))) text = NoFirstMark(std::move(text));
    caret = Behind(TextOf(a, a.at.at, from.at), text, a);
    if (flat) text = OneLine(text);
    const std::string marks = flat && a.prefix.find('#') == std::string::npos ? Hashes(a) : std::string();   // for the line under it
    std::vector<Replacement> edits(1, {a.begin, EndOf(b) - a.begin, marks + text + a.label + below});
    if (InItem(a) != InItem(b)) KeepDash(EndOf(b), InItem(b), edits);
    Apply(std::move(edits), a.begin + marks.size() + std::min(caret, text.size()));
}

// Whether taking what is selected up to `to` would take the words of a caption with its picture, the paragraph
// before it, though some of them are not selected.
bool PageEditor::SplitsCaption(const Position& picture, const Position& to) const {
    Position next;
    Paragraph caption;
    return NextParagraph(picture, next) && OneParagraph(next, to) && Find(next, caption) &&
           caption.caption == Caption::Figure && to.at < caption.textEnd;
}

} // namespace rgui
