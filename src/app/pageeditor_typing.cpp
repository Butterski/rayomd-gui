// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include "core/label.h"
#include "core/markdown_parser.h"
#include "doc/references.h"
#include "ui/markdownedit.h"

#include <algorithm>
#include <utility>

namespace rgui {

using doc::kNone;
using doc::kNoSource;
using namespace pagemarkdown;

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
    if (inCaption_ != Caption::None) {
        // Between what opens it and what closes it, spaces included.
        const std::string line = Copy(lineStart, lineEnd);
        const size_t in = at - lineStart;
        const std::string_view open = inCaption_ == Caption::Figure ? "![" : inCaption_ == Caption::Fence ? "caption=\"" : ":";
        const size_t found = line.find(open);
        size_t from = found == std::string::npos || found + open.size() > in ? 0 : found + open.size(), to = std::string::npos;
        if (inCaption_ == Caption::Figure) to = ClosingBracket(line, from);
        else if (inCaption_ == Caption::Fence) to = line.find('"', in);
        else to = line.rfind("{#");
        if (inCaption_ == Caption::Line && from < in && Blank(line[from])) from++;
        begin = lineStart + from;
        end = to == std::string::npos || to < in ? lineEnd : lineStart + to;
        return;
    }
    const std::string head = Copy(lineStart, std::min(at, lineStart + ui::markdown::kLinePrefixBytes));
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(head);
    size_t content = prefix.markerEnd;
    while (content < head.size() && Blank(head[content])) content++;
    if (head.compare(content, 2, "[^") == 0) {
        // Behind a note's mark.
        const size_t mark = head.find("]:", content);
        content = mark == std::string::npos ? content : mark + 2;
        while (content < head.size() && Blank(head[content])) content++;
    }
    size_t hashes = 0;
    while (content + hashes < head.size() && head[content + hashes] == '#') hashes++;
    if (hashes > 0 && hashes <= 6 && content + hashes < head.size() && Blank(head[content + hashes])) {
        content += hashes;
        while (content < head.size() && Blank(head[content])) content++;
    }
    begin = lineStart + content;
    end = lineEnd;
}

namespace {

// Whether `text` between `before` and `after` on a line of text is certain to show as it is and to leave the
// rest as it was, without reading the line as Markdown.
static bool Certain(std::string_view text, std::string_view before, std::string_view after) {
    const auto syntax = [](std::string_view s) { return s.find_first_of("*_~`[]<>&\\$|") != std::string_view::npos; };
    if (std::none_of(text.begin(), text.end(), Punctuation)) {
        // Letters are, but for those that belong to a tag, a reference or an address, or stand at a delimiter,
        // whose sides decide what it does.
        if ((!before.empty() && syntax(before.substr(before.size() - 1))) || syntax(after.substr(0, 1))) return false;
        // A space behind a mark, or a digit before one, may make a block of the line.
        if ((AllBlank(text) || Digit(text[0])) && before.find_first_not_of("-+*#>0123456789.) \t") == std::string_view::npos) return false;
        if (AllBlank(text) && !before.empty() && before.back() == ':' && before.find_first_of(" \t") == std::string_view::npos) return false;   // or a caption
        const size_t space = before.find_last_of(" \t");
        return before.substr(space == std::string_view::npos ? 0 : space).find_first_of("<&[") == std::string_view::npos &&
               before.find("](") == std::string_view::npos;
    }
    // A sign after a word starts no block, and most mean nothing alone.
    return text.find_first_not_of(".,;:!?'\"()/-%@=+") == std::string_view::npos && !syntax(before) && !syntax(after) && !before.empty() &&
           !Blank(before.back()) && std::any_of(before.begin(), before.end(), [](char c) { return !Blank(c) && !Punctuation(c) && !Digit(c); });
}

// The same in inline code: nothing in it is syntax but its own marks, the space beside them, of which one at both
// ends is none of the code's, and a cell's bar behind a backslash. In a <code> element all is syntax.
static bool CertainCode(std::string_view text, std::string_view before, std::string_view after) {
    const size_t mark = before.rfind('`'), element = before.rfind("<code");
    if (element != std::string_view::npos && (mark == std::string_view::npos || mark < element)) return !AllBlank(text) && std::none_of(text.begin(), text.end(), Punctuation);
    if (text.find('`') != std::string_view::npos || before.empty() || after.empty()) return false;
    size_t open = 0;   // how many marks began the code
    for (size_t at = 0; at < before.size();) {
        if (before[at] == '\\' && open == 0) {
            at += 2;
            continue;
        }
        const size_t end = before[at] == '`' ? std::min(before.find_first_not_of('`', at), before.size()) : at + 1;
        if (before[at] == '`') open = open == 0 ? end - at : open == end - at ? 0 : open;
        at = end;
    }
    if (open == 0) return false;   // behind its end
    const bool first = before.back() == '`', last = after[0] == '`';
    if (((first || last) && AllBlank(text)) || (first && after[0] == ' ') || (last && before.back() == ' ')) return false;
    return text[0] != '|' || before.back() != '\\';
}

} // namespace

// The Markdown that shows `text` at `at`, in place of the `back` bytes before it. False when the page has to
// show the text as it is now first.
bool PageEditor::Written(size_t at, std::string_view text, std::string& written, size_t& back, size_t& behind) {
    back = 0;
    behind = 0;
    written = text;
    if (inCodeBlock_) return true;
    if (inCell_) {
        // "|" ends a cell wherever it stands, in code too.
        for (size_t i = 0; i < written.size(); i++) {
            if (written[i] == '|') written.insert(i++, "\\");
        }
    } else if ((inCaption_ == Caption::Figure && !inCode_) || inCaption_ == Caption::Fence) {
        // Brackets end a figure's, quotation marks a listing's.
        const auto byte = [&](size_t i) { return i < editor_.Buffer().Size() ? editor_.Buffer().At(i) : '\0'; };
        written.clear();
        for (size_t i = 0; i < text.size(); i++) {
            const char last = i > 0 ? text[i - 1] : at > 0 ? byte(at - 1) : '\0', next = i + 1 < text.size() ? text[i + 1] : byte(at);
            const bool figure = inCaption_ == Caption::Figure;
            if (figure && text[i] == ']' && (next == '(' || (obsidian_ && next == ']'))) written += kBracket;   // nor "![[words]]"
            else if (figure && text[i] == '(' && last == ']') written += "&#40;";
            else if (std::string_view(figure ? "[]" : "\"`").find(text[i]) != std::string_view::npos) written += Escaped(text[i]);
            else written += text[i];
        }
    }
    const std::string typed = written;
    size_t lineBegin = 0, lineEnd = 0;
    Around(at, lineBegin, lineEnd);
    if (lineBegin > at || lineEnd - lineBegin > kMaxChecked) return true;
    Paragraph p;
    const bool found = Current() && Find(caret_, p);
    if (found && p.item && p.begin > lineBegin && p.begin <= at) lineBegin = p.begin;   // an item in an item
    const std::string lineBefore = Copy(lineBegin, at), lineAfter = Copy(at, lineEnd);
    if (inCode_ && inCaption_ != Caption::Figure && CertainCode(text, lineBefore, lineAfter)) return true;
    const auto doubles = [&](std::string_view beside) { return !beside.empty() && beside[0] == text[0] && std::string_view("=%[").find(text[0]) != std::string_view::npos; };
    const std::string_view letter = std::string_view(lineBefore).substr(lineBefore.empty() ? 0 : lineBefore.size() - 1);
    // The page does not say it of a cell whose table has a formula.
    const bool code = inCode_ || (inCell_ && std::count(lineBefore.begin(), lineBefore.end(), '`') % 2 != 0 && lineAfter.find('`') != std::string::npos);
    if (obsidian_ && !code && text.size() == 1 && (doubles(letter) || doubles(lineAfter) || (text[0] == '^' && AllBlank(letter) && std::all_of(lineAfter.begin(), lineAfter.end(), [](char c) { return Blank(c) || c == '-' || !Punctuation(c); })))) {   // "^" begins a block's name
        written = Escaped(text[0]);
        return true;
    }
    if (obsidian_ && !code && letter == "=" && lineAfter.compare(0, 2, "==") == 0 && lineBefore.size() > 1 && lineBefore[lineBefore.size() - 2] == '=') {
        back = 1;   // between two marks that would have a text
        written = Escaped('=') + Escaped(text);
        return true;
    }
    if (obsidian_ && text.size() == 1 && (!Punctuation(text[0]) || text[0] == '-') && text[0] != ' ' && (lineAfter.empty() || !Punctuation(lineAfter[0]))) {
        // A letter behind such a "^" already there.
        const size_t word = lineBefore.find_last_of(" \t") + 1;
        if (word < lineBefore.size() && lineBefore[word] == '^' && lineBefore.find_first_of("*_~`[]<>&\\$|", word) == std::string::npos) {
            back = lineBefore.size() - word;
            written = Escaped('^') + lineBefore.substr(word + 1) + std::string(text);
            return true;
        }
    }
    if (inCell_ && text == "@" && caret_.Valid() && Current() && caret_.at > 0 && map_->ChunkOf(caret_).text[caret_.at - 1] == '\\') {
        written.clear();   // the backslash would not show
        return true;
    }
    const bool part = found && (p.led || p.followed) && Punctuation(text[0]);   // of a sentence that is one for its marks
    const bool named = inHeading_ && (lineBefore + lineAfter).find("{#") != std::string::npos;   // or nearly
    if (!inCode_ && !part && !named && typed == text && Certain(text, lineBefore, lineAfter) && !Refers(lineBefore, text, lineAfter)) return true;
    if (!Current()) return false;

    // What the paragraph shows with the text is known from the page.
    const bool known = found && at >= p.begin && at <= p.end && p.end - p.begin <= kMaxChecked;
    const std::string before = known ? Copy(p.begin, at) : lineBefore, after = known ? OneLine(Copy(at, p.end)) : lineAfter;
    const std::string wanted = Plain(known ? TextOf(p, p.at.at, caret_.at) + std::string(text) + TextOf(p, caret_.at, p.textEnd)
                                           : Shown(before, Here()) + std::string(text) + Shown(after, Here()));
    const bool atx = known && p.style->role == doc::Role::Heading && p.prefix.find('#') != std::string::npos;
    const bool content = inCell_ || atx || inCaption_ != Caption::None;   // no blocks in it
    // An empty paragraph's line may lie right under another's.
    const bool below = known && (!p.empty || p.item) ? lineBegin > p.begin : GoesOn(LineStart(at)), block = content || StartsBlock(lineBefore + lineAfter, below);
    const size_t line = before.size() - std::min(before.size(), lineBefore.size());   // where the line starts in it
    // A '-' alone is text, but below an item another one.
    const bool item = !block && (!known || BelowItem(p));
    const auto starts = [&](std::string_view all) { return StartsBlock(all, below) || (item && LoneDash(all)); };
    const std::string markers = Copy(LineStart(at), lineBegin);
    const bool label = text.find('}') != std::string_view::npos && TinyPdf::Internal::LabelEnds(before + typed).kind != TinyPdf::Internal::Label::None;
    const bool beside = known && BesideCode(p);
    const auto shows = [&](const std::string& head, const std::string& piece) {
        if (label && piece == typed) return false;   // a name
        if (part && (piece == "[" || piece == "`" || piece.back() == '$' || (piece == "(" && !head.empty() && head.back() == ']'))) return false;   // what ends it may be behind a formula
        if (known && Linked(p) && (head + piece + after).find("](") != std::string::npos) return false;
        if (atx && NameOf(head + piece + after) != std::string::npos && NameOf(before + after) == std::string::npos) return false;
        if (atx && NameOf(head + piece + lineAfter) == std::string::npos && NameOf(before + lineAfter) != std::string::npos) return false;
        if (piece == "[" && after.find("![") != std::string::npos) return false;   // the engine looks for links before pictures
        if (piece.back() == '!' && (piece.size() == 1 || obsidian_) && after.substr(0, 1) == "[") return false;   // it would be a picture, or what is embedded
        if (text.back() == '\\' && after.substr(0, 1) == "@") return false;   // which keeps a reference from being one, and does not show
        if (!content && NamesCaption(head.substr(std::min(line, head.size())) + piece + lineAfter)) return false;
        if (beside && !IsCaption(lineBefore + lineAfter) && IsCaption(head.substr(std::min(line, head.size())) + piece + lineAfter)) return false;
        if (!block && IsRule(markers.substr(std::min(markers.find_first_not_of(" \t>"), markers.size())) + head.substr(std::min(line, head.size())) + piece + lineAfter)) return false;
        if (inCell_ && after.empty() && !piece.empty() && piece.back() == '\\') return false;
        if (atx && ClosesHeading(head + piece + after)) return false;
        if (!Holds(inCaption_, head + piece + after) || (MadePicture(head + piece + after, wanted) && !MadePicture(before + after, wanted))) return false;
        if (known && inCell_ && Ambiguous(head + piece + after) && !Ambiguous(Copy(p.begin, p.end))) return false;
        if (known && (p.led || p.followed) && !InSentence(p, head + piece + after)) return false;
        return (known ? Reading(p, head + piece + Copy(at, p.end)) : Plain(Shown(head + piece + after, Here()))) == wanted &&
               ((block && (content || (lineBefore + lineAfter)[0] == (head.substr(std::min(line, head.size())) + piece + lineAfter)[0])) || !starts(head.substr(std::min(line, head.size())) + piece + lineAfter));
    };
    // Behind the text: the engine may take what follows it for a part of it, or it for a part of that.
    const auto place = [&](const std::string& head, const std::string& piece) {
        const std::string all = head + piece + (known ? Copy(at, p.end) : lineAfter);
        const size_t letters = Letters(known ? TextOf(p, p.at.at, caret_.at) : Shown(before, Here())).size() + Letters(text).size();
        const size_t shown = BehindLetters(all, letters, Here(), known && p.item);
        if (shown > head.size() + piece.size()) behind = shown - head.size() - piece.size();
    };
    std::string escaped;
    for (const char c : text) escaped += label && c == '}' ? std::string(kBrace) : Escaped(c);
    if (shows(before, typed)) {
        place(before, typed);
        // A bracket before a reference would be of its text.
        if (behind == 0 || !Refers({}, {}, after) || !shows(before, escaped)) return true;
        behind = 0;
        written = escaped;
        return true;
    }
    const std::string* const pieces[] = {&typed, &escaped};
    if (!inCode_ && shows(before, escaped)) {
        written = escaped;
        place(before, escaped);
        return true;
    }
    std::string numbers;   // by their numbers, where a backslash is no help: a digit behind a formula
    for (const char c : text) numbers += Punctuation(c) || Digit(c) ? "&#" + std::to_string(static_cast<int>(c)) + ";" : std::string(1, c);
    if (!inCode_ && !(inCell_ && Refers(before, {}, after)) && shows(before, numbers)) {
        written = numbers;
        return true;
    }
    if (!inCode_ && before.size() > line && Punctuation(before.back())) {
        const std::string last = Escaped(before.back());
        for (const std::string* const piece : pieces) {
            if (!shows(before.substr(0, before.size() - 1) + last, *piece)) continue;
            back = 1;
            written = last + *piece;
            return true;
        }
    }
    if (known && !inCode_ && map_->References()) {
        // A name typed is text, as all that is typed.
        const size_t sign = before.rfind('@');
        if (sign != std::string::npos && sign >= line && (sign == 0 || before[sign - 1] != '\\')) {
            const std::string head = before.substr(0, sign) + std::string(inHeading_ ? kHeadingSign : kSign) + before.substr(sign + 1);
            if (shows(head, typed)) {
                back = before.size() - sign;
                written = head.substr(sign) + typed;
                return true;
            }
        }
        // A reference right before or behind the text is set off from it by brackets.
        size_t from = 0, to = 0;
        const Position previous = map_->Previous(caret_), next = map_->Next(caret_);
        if (previous.part == caret_.part && previous.paragraph == caret_.paragraph && map_->SourceRange(previous, caret_.at, from, to) && from < to && to == at &&
            editor_.Buffer().At(from) == '@') {
            const std::string set = "[" + Copy(from, to) + "]";
            for (const std::string* const piece : pieces) {
                if (!shows(before.substr(0, before.size() - (to - from)) + set, *piece)) continue;
                back = to - from;
                written = set + *piece;
                return true;
            }
        }
        if (next.part == caret_.part && next.paragraph == caret_.paragraph && map_->SourceRange(caret_, next.at, from, to) && from < to && from == at &&
            editor_.Buffer().At(from) == '@') {
            const std::string set = "[" + Copy(from, to) + "]", end = OneLine(Copy(to, p.end));
            for (const std::string* const piece : pieces) {
                if (Plain(Shown(before + *piece + set + end, Here())) != wanted || !Holds(inCaption_, before + *piece + set + end)) continue;
                Apply({{from, to - from, *piece + set}}, at + piece->size());
                written.clear();
                return true;
            }
        }
    }
    // The text ends something begun before it: that beginning is written as text.
    static constexpr struct {
        char close, open;
    } kPairs[] = {{'`', '`'}, {'>', '<'}, {';', '&'}, {'~', '~'}, {'*', '*'}, {'_', '_'}, {')', '['}, {']', '['}, {'$', '$'}};
    for (const auto& pair : kPairs) {
        if (inCode_ || text.back() != pair.close) continue;
        std::string head = before;
        for (size_t i = head.size(); i-- > line && before.size() - i <= 256;) {
            if (head[i] != pair.open || (i > 0 && head[i - 1] == '\\')) continue;
            head.replace(i, 1, Escaped(pair.open));
            for (const std::string* const piece : pieces) {
                if (!shows(head, *piece)) continue;
                back = before.size() - i;
                written = head.substr(i) + *piece;
                return true;
            }
        }
    }
    if (known) {
        // Written anew, the text in the style of what is before it; what cannot be written there is not taken.
        std::vector<doc::InlineSpan> spans;
        if (!p.empty) spans = Spans(p, p.at.at, caret_.at);
        doc::InlineSpan span;
        if (!spans.empty() && !spans.back().raw) span = spans.back();
        span.text = std::string(text);
        written.clear();
        Rewrite anew;
        if (text.back() == '\\' && after.substr(0, 1) == "@") return true;
        if (Rewritten(p, caret_.at, caret_.at, {std::move(span)}, anew)) Put(anew, anew.last);
        return true;
    }
    if (!inCode_ && !block && StartsBlock(lineBefore + typed + lineAfter, below)) written = escaped;
    return true;
}

// Whether text on the line that starts at `lineStart` goes on from the one above.
bool PageEditor::GoesOn(size_t lineStart) const {
    if (lineStart == 0) return false;
    const std::string above = Copy(LineStart(lineStart - 1), lineStart - 1);
    const ui::markdown::LinePrefix item = ui::markdown::ParseLinePrefix(above);
    const std::string_view text = std::string_view(above).substr(item.list ? item.markerEnd : item.quoteEnd);   // an item's text goes on too
    return !AllBlank(text) && !StartsBlock(text);
}

// Whether a listing or its caption is next to the paragraph: "Listing: words" there would be the caption.
bool PageEditor::BesideCode(const Paragraph& p) const {
    if (!map_->References() || p.cell) return false;
    Position other;
    Paragraph q;
    for (const bool next : {true, false}) {
        if ((next ? NextParagraph(p.at, other) : PreviousParagraph(p.at, other)) && Find(other, q) && (q.code || q.caption != Caption::None)) return true;
    }
    return false;
}

// "# ", "- ", "1. ", "> " and "[ ] " typed at a paragraph's start make the block they mean.
bool PageEditor::AutoBlock(size_t at) {
    if (inCode_ || inCell_ || inCaption_ != Caption::None) return false;
    Paragraph p;
    const bool known = Current() && Find(caret_, p);
    if (known && p.style->role == doc::Role::Heading) return false;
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
    if (known && !p.empty && Letters(TextOf(p, p.at.at, caret_.at)) != Letters(marker)) return false;   // a mark of a style
    if (!prefix.list && GoesOn(lineStart)) return false;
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
    size_t end = at;
    std::string rest;
    if (hashes && known && p.followed) return false;   // a heading names no formula
    if (hashes && known && LineEnd(at) < p.end) {
        // A heading has one line.
        if (HasPicture(p)) return false;
        end = p.end;
        rest = OneLine(Copy(at, end));
    }
    Apply({{from, end - from, block + rest}}, from + block.size());
    return true;
}

// `line` as a paragraph of its own above a block when the caret is at its start, else below it.
void PageEditor::TypeBeside(const Paragraph& p, std::string_view line) {
    const std::string container = Continuation(p.prefix), blank = "\n" + TrimmedEnd(container) + "\n" + container;
    const auto blanks = [&](size_t at) {
        size_t n = 0;
        while (at + n < editor_.Buffer().Size() && Blank(editor_.Buffer().At(at + n))) n++;
        return n;
    };
    std::string text(line);
    if (caret_.at == p.at.at && p.textEnd > p.at.at) {
        const bool under = !ui::markdown::ParseLinePrefix(p.prefix).list && p.lineStart > 0 && !AllBlank(OneLine("\n" + Copy(LineStart(p.lineStart - 1), p.lineStart - 1)));
        const std::string lead = p.led || under ? blank : std::string();
        Apply({{p.begin, 0, lead + text + blank}}, p.begin + lead.size() + text.size());
        return;
    }
    const size_t at = p.followed ? p.end : LineEnd(p.end), next = LineEnd(at);
    text.insert(0, blank);
    const size_t caret = at + text.size();
    if (p.followed) {
        const size_t rest = at + blanks(at);
        std::string behind = Copy(rest, LineEnd(rest));
        for (const Replacement& edit : NoBlock(p, rest)) behind.replace(edit.pos - rest, edit.len, edit.text);
        Apply({{at, LineEnd(rest) - at, text + blank + behind}}, caret);
        return;
    }
    if (next < editor_.Buffer().Size() && !AllBlank(Copy(next + 1, LineEnd(next + 1)))) text += "\n" + TrimmedEnd(container);
    Apply({{at, 0, std::move(text)}}, caret);
}

// Text typed where the page has no place, at a comment, a page break or the front matter: a paragraph of its own there.
void PageEditor::TypeApart(std::string_view text) {
    const size_t size = editor_.Buffer().Size(), front = Copy(0, std::min<size_t>(size, 3)) == "---" ? ui::markdown::FrontMatterEnd(Copy(0, size)) : 0;
    const size_t at = std::max(editor_.Caret(), front), line = LineStart(at);
    const std::string own = AsText(Escaped(text), false), above = Copy(0, at);
    if (const size_t comment = above.rfind("<!--"); comment != std::string::npos && above.find("-->", comment) == std::string::npos && Copy(at, size).find("-->") == std::string::npos) return;   // all below is in it
    if (at == line) {
        const std::string lead = line > 0 && !AllBlank(Copy(LineStart(line - 1), line - 1)) ? "\n" : "";
        Apply({{line, 0, lead + own + "\n\n"}}, line + lead.size() + own.size());
        return;
    }
    size_t end = LineEnd(at);
    while (at > front && end < size && !AllBlank(Copy(end + 1, LineEnd(end + 1)))) end = LineEnd(end + 1);
    const bool below = end < size && !AllBlank(Copy(end + 1, LineEnd(end + 1)));
    Apply({{end, 0, "\n\n" + own + (below ? "\n" : "")}}, end + 2 + own.size());
}

// Whether a paragraph is a code block without a line: its place is where its closing fence begins.
bool PageEditor::AtFence(const Paragraph& p, size_t& mark) const {
    if (!p.code || p.begin != p.end) return false;
    const std::string line = Copy(LineStart(p.begin), LineEnd(p.begin));
    mark = std::min(line.find_first_not_of(" \t", ui::markdown::ParseLinePrefix(line).markerEnd), line.size());
    return IsFence(std::string_view(line).substr(mark));
}

// The edits that make the marks around a block of code longer when a line of `content`, which is to be in it, would be read
// as its last one; how much longer.
size_t PageEditor::WidenFence(const Paragraph& p, std::string_view content, std::vector<Replacement>& edits) const {
    if (content.find("```") == std::string_view::npos && content.find("~~~") == std::string_view::npos) return 0;
    std::vector<Paragraph> lines(1, p);
    (void)WholeCode(lines);
    const size_t first = lines.front().lineStart, last = LineEnd(lines.back().end);
    const std::string open = first > 0 ? Copy(LineStart(first - 1), first - 1) : std::string();
    const size_t mark = open.find_first_of("`~");
    const auto run = [](std::string_view line, size_t at) { return std::min(line.find_first_not_of(line[at], at), line.size()) - at; };
    if (mark == std::string::npos || run(open, mark) < 3) return 0;
    size_t longest = 0;
    for (size_t at = 0; at <= content.size(); at = std::min(content.find('\n', at), content.size()) + 1) {
        const std::string_view line = content.substr(at, content.find('\n', at) - at);
        const size_t from = line.find_first_not_of(" \t>");
        if (from != std::string_view::npos && line[from] == open[mark] && AllBlank(line.substr(from + run(line, from)))) longest = std::max(longest, run(line, from));
    }
    const size_t marks = run(open, mark);
    if (longest < marks) return 0;
    const std::string more(longest + 1 - marks, open[mark]);
    edits.push_back({LineStart(first - 1) + mark, 0, more});
    const std::string close = last < editor_.Buffer().Size() ? Copy(last + 1, LineEnd(last + 1)) : std::string();
    const size_t at = close.find_first_not_of(" \t>");
    if (at != std::string::npos && close[at] == open[mark]) edits.push_back({last + 1 + at, 0, more});
    return more.size();
}

// What stands before each line of a block of code: its container's marks, as before the marks that open it.
std::string PageEditor::CodeInside(const Paragraph& p) const {
    // Up from line to line, by where their paragraphs begin.
    size_t first = p.lineStart, begin = 0, end = 0;
    for (Position at = p.at; PreviousParagraph(at, at) && map_->Of().flow->styles->paragraphs[map_->ParagraphOf(at).style].role == p.style->role &&
                             map_->ParagraphRange(at, begin, end) && LineEnd(end) + 1 == first;) first = LineStart(begin);
    const std::string open = first > 0 ? Copy(LineStart(first - 1), first - 1) : std::string();
    const size_t mark = open.find_first_of("`~");
    if (mark == std::string::npos || open.find_first_not_of(" >") != mark) return AllBlank(p.prefix) || p.prefix.find('>') != std::string::npos ? p.prefix : std::string();
    return open.substr(0, mark);
}

// Puts `text` in place of [begin, end) in a line of code, which it keeps in the item it is in.
void PageEditor::PutCode(const Paragraph& p, size_t begin, size_t end, const std::string& text) {
    std::vector<Replacement> edits;
    const size_t moved = WidenFence(p, Copy(p.lineStart, begin) + text + Copy(end, LineEnd(end)), edits);
    const std::string inside = CodeInside(p);
    const size_t missing = AllBlank(p.prefix) && AllBlank(inside) && p.prefix.size() < inside.size() ? inside.size() - p.prefix.size() : 0;
    if (begin == p.lineStart) edits.push_back({begin, end - begin, std::string(missing, ' ') + text});
    else {
        if (missing > 0) edits.push_back({p.lineStart, 0, std::string(missing, ' ')});
        edits.push_back({begin, end - begin, text});
    }
    Apply(std::move(edits), begin + moved + missing + text.size());
}

// Gives such a block a line to write in; false for others.
bool PageEditor::OpenCode() {
    Paragraph p;
    size_t mark = 0;
    if (!inCodeBlock_ || !Current() || !Find(caret_, p) || !AtFence(p, mark)) return false;
    const size_t at = LineStart(p.begin), end = LineEnd(p.begin);
    const std::string inside = Continuation(Copy(at, at + mark)), above = at > 0 ? Copy(LineStart(at - 1), at - 1) : std::string();
    const std::string_view opening = std::string_view(above).substr(ui::markdown::ParseLinePrefix(above).markerEnd);
    // Above the fence that ends the block, or below one that nothing ends yet.
    if (IsFence(opening.substr(std::min(opening.find_first_not_of(" \t"), opening.size())))) Apply({{at, 0, inside + "\n"}}, at + inside.size());
    else Apply({{end, 0, "\n" + inside}}, end + 1 + inside.size());
    return true;
}

// Whether a picture or a formula is written beside the caret, which may be a block of its own: the page tells.
bool PageEditor::AtThing(size_t at) const {
    const std::string before = Copy(std::max(LineStart(at), at - std::min<size_t>(at, 2)), at), after = Copy(at, std::min(LineEnd(at), at + 4));
    return IsPicture(after) || after.compare(0, 2, "$$") == 0 || before == "$$" || (!before.empty() && before.back() == '}');
}

// Whether `at` is in "[[note|words]]", which brackets and bars would end.
bool PageEditor::InNoteName(size_t at) const {
    const std::string line = Copy(LineStart(at), LineEnd(at));
    const size_t in = at - LineStart(at), open = in > 0 ? line.rfind("[[", in - 1) : std::string::npos;
    if (open == std::string::npos || open + 2 > in) return false;
    const size_t close = line.find("]]", open + 2);
    return close != std::string::npos && close >= in;
}

void PageEditor::TypeNow(std::string_view text) {
    bool refused = false;
    if (editor_.HasSelection() && (!Current() || EraseSelection(refused))) {
        Again(std::string(text), Event::Kind::Text);
        return;
    }
    if (refused) return;
    const size_t at = editor_.Caret();
    const bool spaces = AllBlank(text);
    if (Current() && !caret_.Valid()) {
        if (!spaces) TypeApart(text);
        return;
    }
    Paragraph here;
    if (Current() && Find(caret_, here) && here.whole && at >= here.begin && at <= here.end) {
        if (spaces) return;
        std::vector<doc::InlineSpan> span(1);
        span[0].text = std::string(text);
        TypeBeside(here, doc::InlineMarkdown(span, doc::InlinePlace::Line, obsidian_));
        return;
    }
    if (obsidian_ && Current() && Find(caret_, here) && InNoteName(at)) {
        // Nothing that ends a name, or hides or marks a part of it.
        const auto beside = [&](size_t i) { return i < editor_.Buffer().Size() && editor_.Buffer().At(i) == text[0]; };
        if (text.find_first_of("[]|`\\") != std::string_view::npos || ((text[0] == '%' || text[0] == '=') && (beside(at) || beside(at - 1)))) return;
    }
    if (Current() && caret_.Valid() && !Find(caret_, here)) return;   // its place is not known
    if (OpenCode() || (!Current() && !inCodeBlock_ && AtThing(at))) {
        Again(std::string(text), Event::Kind::Text);
        return;
    }
    if (inCodeBlock_ && (text.find_first_of("`~") != std::string_view::npos || (at > 0 && LineStart(at) == at))) {
        // It may be read as the block's end, or as a line outside of the item the block is in.
        if (!Current()) Again(std::string(text), Event::Kind::Text);
        else if (Find(caret_, here)) PutCode(here, at, at, std::string(text));
        return;
    }
    if (Current() && Find(caret_, here) && (at < here.begin || at > (here.caption != Caption::None ? here.end : LineEnd(EndOf(here))))) {
        MoveTo(caret_, false);   // beside the text the page has it in
        Again(std::string(text), Event::Kind::Text);
        return;
    }
    if (text == " " && AutoBlock(at)) return;
    if (!spaces && std::any_of(std::begin(pending_), std::end(pending_), [](bool on) { return on; })) {
        if (!Current()) {
            Again(std::string(text), Event::Kind::Text);
            return;
        }
        if (TypeStyled(text)) return;
    }
    if (!held_.empty() && at > heldAt_ + held_.size() && AllBlank(Copy(heldAt_ + held_.size(), at))) {
        if (spaces) {
            editor_.HandleText(text);
            return;
        }
        // The style goes on over the space: its end moves behind the new text, where that is read as its end.
        const std::string between = Copy(heldAt_ + held_.size(), at), delimiters = held_;
        const size_t from = heldAt_;
        size_t lineBegin = 0, lineEnd = 0;
        Around(at, lineBegin, lineEnd);
        const std::string piece = Escaped(text);
        if (lineBegin <= from && lineEnd - lineBegin <= kMaxChecked) {
            const std::string before = Copy(lineBegin, from), after = Copy(at, lineEnd);
            if (Letters(Shown(before + between + piece + delimiters + after, Here())) ==
                Letters(Shown(before + delimiters + between, Here())) + Letters(text) + Letters(Shown(after, Here()))) {
                const size_t caret = from + between.size() + piece.size();
                Apply({{from, at - from, between + piece + delimiters}}, caret);
                if (piece == text) plainBegin_ = from + between.size();   // without a letter the space would be the style's end
                return;
            }
        }
    }
    held_.clear();
    if (spaces && !inCode_) {
        // A space is no part of a style's edge: it goes outside the delimiters.
        size_t from = 0, to = 0;
        Around(at, from, to);
        // In front of the text it would be indentation.
        if (!inCell_ && from >= at && (at == LineStart(at) || Blank(editor_.Buffer().At(at - 1)))) return;
        if (from <= at && to - from <= kMaxChecked) {
            const std::string before = Copy(from, at), after = Copy(at, to);
            const auto delimiter = [&](char c) { return c == '*' || c == '_' || c == '~' || (obsidian_ && c == '='); };
            size_t closing = 0, opening = 0;
            while (closing < after.size() && delimiter(after[closing])) closing++;
            while (opening < before.size() && delimiter(before[before.size() - 1 - opening])) opening++;
            const auto alone = [](std::string_view marks) { return marks == "~" || marks == "="; };   // which mean nothing
            if (alone(std::string_view(before).substr(before.size() - opening))) opening = 0;
            if (alone(std::string_view(after).substr(0, closing))) closing = 0;
            // Those that show at the caret are text.
            if (Current() && caret_.Valid()) {
                const std::string& all = map_->ChunkOf(caret_).text;
                const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
                if (opening > 0 && caret_.at > paragraph.textBegin && all[caret_.at - 1] == before.back()) opening = 0;
                if (closing > 0 && caret_.at < paragraph.textEnd && all[caret_.at] == after.front()) closing = 0;
            }
            // Whether the space would make text of them; then it goes past as few of them as it takes.
            bool atEnd = false, atStart = false;
            if (closing > 0 || opening > 0) {
                const std::string shown = Letters(Shown(before + after, Here()));
                const auto keeps = [&](size_t place) {
                    std::string line = before + after;
                    line.insert(place, 1, ' ');
                    if (inHeading_ && ClosesHeading(line)) return false;
                    return Letters(Shown(line, Here())) == shown;
                };
                if (!keeps(before.size())) {
                    for (size_t k = 1; k <= opening && !atStart && !after.empty(); k++) {
                        if (!keeps(before.size() - k)) continue;
                        opening = k;
                        atStart = true;
                    }
                    for (size_t k = 1; k <= closing && !atStart && !atEnd && !before.empty() && !Blank(before.back()); k++) {
                        if (!keeps(before.size() + k)) continue;
                        closing = k;
                        atEnd = true;
                    }
                }
            }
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
    if (Current() && Find(caret_, here) && here.empty && at == here.begin && at > here.lineStart && !here.prefix.empty() && here.prefix.back() == '#') {
        // A heading of marks alone.
        Apply({{at, 0, " "}}, at + 1);
        Again(std::string(text), Event::Kind::Text);
        return;
    }
    size_t back = 0, behind = 0;
    std::string written;
    if (!Written(at, text, written, back, behind)) {
        Again(std::string(text), Event::Kind::Text);
        return;
    }
    if (written.empty()) return;   // the whole paragraph was
    const bool plain = back == 0 && written == text;
    if (back > 0) {
        Apply({{at - back, back, written}}, at - back + written.size());
    } else {
        const size_t from = plainBegin_, to = plainEnd_;
        editor_.HandleText(written);
        if (behind > 0) editor_.Select(editor_.Caret() + behind, editor_.Caret() + behind);
        if (plain && behind == 0 && from != kNoSource && at >= from && at <= to) {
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
    bool turned = false, styled[5];
    std::copy(std::begin(pending_), std::end(pending_), styled);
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
        const std::string& shown = map_->ChunkOf(caret_).text;
        const bool more = caret_.at < map_->ParagraphOf(caret_).textEnd && !after.empty() && shown[caret_.at] == after[0];   // text, no delimiter
        if (found != std::string::npos && !(more && found > 0) && after.substr(0, found).find_first_not_of("*_~`") == std::string::npos) {
            target = std::max(target, at + found + end.size());
        } else {
            open += Delimiter(style, true);
            close = Delimiter(style, false) + close;
        }
        turned = true;
    }
    if (!turned) return false;
    const std::string escaped = Escaped(text);
    Paragraph p;
    if (Current() && Find(caret_, p) && !p.code && p.end - p.begin <= kMaxChecked) {
        const std::string wanted = Plain(TextOf(p, p.at.at, caret_.at) + std::string(text) + TextOf(p, caret_.at, p.textEnd));
        if (!Says(p, Copy(p.begin, target) + open + escaped + close + Copy(target, p.end), wanted)) {
            // Delimiters that would not be read as such here: written anew.
            const std::vector<doc::InlineSpan> spans = p.empty ? std::vector<doc::InlineSpan>() : Spans(p, p.at.at, caret_.at);
            doc::InlineSpan typed;
            if (!spans.empty() && !spans.back().raw) typed = spans.back();
            typed.text = std::string(text);
            for (int i = 0; i < 5; i++) {
                if (styled[i]) Flag(typed, static_cast<Style>(i)) = !Styled(caret_, caret_.at, static_cast<Style>(i));
            }
            Rewrite anew;
            if (!Rewritten(p, caret_.at, caret_.at, {std::move(typed)}, anew)) return false;   // it cannot have the style there
            Put(anew, anew.last);
            return true;
        }
    }
    Apply({{target, 0, open + escaped + close}}, target + open.size() + escaped.size());
    return true;
}

} // namespace rgui
