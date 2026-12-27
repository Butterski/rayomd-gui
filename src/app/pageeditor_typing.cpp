// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include "core/label.h"

#include <algorithm>
#include <utility>

namespace rgui {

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
bool Certain(std::string_view text, std::string_view before, std::string_view after) {
    const auto syntax = [](std::string_view s) { return s.find_first_of("*_~`[]<>&\\$|") != std::string_view::npos; };
    if (std::none_of(text.begin(), text.end(), Punctuation)) {
        // Letters are, but for those that belong to a tag, a reference or an address, or stand at a delimiter,
        // whose sides decide what it does.
        if ((!before.empty() && syntax(before.substr(before.size() - 1))) || syntax(after.substr(0, 1))) return false;
        // A space behind a mark, or a digit before one, may make a block of the line.
        if ((AllBlank(text) || Digit(text[0])) && before.find_first_not_of("-+*#>0123456789.) \t") == std::string_view::npos) return false;
        const bool colon = !before.empty() && before.back() == ':' && before.find_first_of(" \t") == std::string_view::npos;
        if (colon && AllBlank(text)) return false;   // or a caption
        const size_t space = before.find_last_of(" \t");
        return before.substr(space == std::string_view::npos ? 0 : space).find_first_of("<&[") == std::string_view::npos &&
               before.find("](") == std::string_view::npos;
    }
    // A sign after a word starts no block, and most mean nothing alone.
    const auto letter = [](char c) { return !Blank(c) && !Punctuation(c) && !Digit(c); };
    const bool sign = OnlyOf(text, ".,;:!?'\"()/-%@=+") && !before.empty() && !Blank(before.back());
    return sign && !syntax(before) && !syntax(after) && std::any_of(before.begin(), before.end(), letter);
}

// The same in inline code: nothing in it is syntax but its own marks, the space beside them, of which one at both
// ends is none of the code's, and a cell's bar behind a backslash. In a <code> element all is syntax.
bool CertainCode(std::string_view text, std::string_view before, std::string_view after) {
    const size_t mark = before.rfind('`'), element = before.rfind("<code");
    const bool within = element != std::string_view::npos && (mark == std::string_view::npos || mark < element);
    if (within) return !AllBlank(text) && std::none_of(text.begin(), text.end(), Punctuation);
    if (text.find('`') != std::string_view::npos || before.empty() || after.empty()) return false;
    const size_t begin = CodeBegin(before);
    if (begin == std::string_view::npos) return false;   // behind its end
    const bool first = before.back() == '`', last = after[0] == '`';
    if (((first || last) && AllBlank(text)) || (first && after[0] == ' ')) return false;
    if (last && before.back() == ' ' && before[begin] == ' ') return false;
    return text[0] != '|' || before.back() != '\\';
}

} // namespace

// Text typed, and what is around its place, by which the Markdown is chosen that shows it.
struct PageEditor::Typing {
    const Paragraph& p;
    bool found = false;         // `p` is the paragraph it is in
    size_t at = 0;
    std::string_view text{};
    std::string typed{};        // as its place takes it, whatever stands around it (Fitted)
    std::string escaped{};      // with every sign as text
    bool known = false;         // and what that shows is known from the page
    size_t lineBegin = 0;
    std::string lineBefore{}, lineAfter{};
    // The same of all the paragraph when it is known, and where the line begins in `before`.
    std::string before{}, after{};
    size_t line = 0;
    std::string wanted{};       // what is to show with the text
    std::string markers{};      // before the line's content
    bool sentence = false;      // a sign in a sentence around a formula, which is read as one
    bool heading = false;       // in a heading, which may have a name
    bool atx = false;           // in one behind "#"
    bool content = false;       // where no block begins
    bool below = false;         // on a line under others of its paragraph
    bool block = false;         // no block begins there, or one does already
    bool item = false;          // a '-' alone is one there
    bool label = false;         // it ends a name, "{#fig:x}"
    bool beside = false;        // next to a listing, whose caption the line could be

    // The line with `head` and `piece` in place of what is before the caret.
    std::string Line(const std::string& head, const std::string& piece) const {
        return head.substr(std::min(line, head.size())) + piece + lineAfter;
    }
};

// `text` as its place takes it whatever stands around it: "|" ends a cell, in code too; brackets end a figure's words,
// quotation marks a listing's.
std::string PageEditor::Fitted(size_t at, std::string_view text) const {
    std::string out(text);
    if (inCell_) {
        for (size_t i = 0; i < out.size(); i++) {
            if (out[i] == '|') out.insert(i++, "\\");
        }
        return out;
    }
    const bool figure = inCaption_ == Caption::Figure;
    if (!(figure && !inCode_) && inCaption_ != Caption::Fence) return out;
    const auto byte = [&](size_t i) { return i < editor_.Buffer().Size() ? editor_.Buffer().At(i) : '\0'; };
    out.clear();
    for (size_t i = 0; i < text.size(); i++) {
        const char last = i > 0 ? text[i - 1] : at > 0 ? byte(at - 1) : '\0', next = i + 1 < text.size() ? text[i + 1] : byte(at);
        if (figure && text[i] == ']' && (next == '(' || (obsidian_ && next == ']'))) out += kBracket;   // nor "![[words]]"
        else if (figure && text[i] == '(' && last == ']') out += "&#40;";
        else if (std::string_view(figure ? "[]" : "\"`").find(text[i]) != std::string_view::npos) out += Escaped(text[i]);
        else out += text[i];
    }
    return out;
}

// The Markdown that shows `text` at `at`, the plainest that does; `p`, when it is `found`, is the paragraph there. False when the
// page has to show the text as it is now first.
bool PageEditor::WriteTyped(size_t at, std::string_view text, const Paragraph& p, bool found, Typed& out) {
    if (inCodeBlock_) {
        out.markdown = text;
        return true;
    }
    out.markdown = Fitted(at, text);
    Typing t{p, found, at, text};
    size_t lineEnd = 0;
    Around(at, t.lineBegin, lineEnd);
    if (t.lineBegin > at || lineEnd - t.lineBegin > kMaxChecked) return true;
    if (t.found && t.p.item && t.p.begin > t.lineBegin && t.p.begin <= at) t.lineBegin = t.p.begin;   // an item in an item
    t.lineBefore = Copy(t.lineBegin, at);
    t.lineAfter = Copy(at, lineEnd);
    if (inCode_ && inCaption_ != Caption::Figure && CertainCode(text, t.lineBefore, t.lineAfter)) return true;
    if (obsidian_ && WriteDialect(t, out)) return true;
    if (inCell_ && text == "@" && caret_.Valid() && Current() && caret_.at > 0 && map_->ChunkOf(caret_).text[caret_.at - 1] == '\\') {
        out.markdown.clear();   // the backslash would not show
        return true;
    }
    t.sentence = t.found && (t.p.led || t.p.followed) && Punctuation(text[0]);
    const bool named = inHeading_ && (t.lineBefore + t.lineAfter).find("{#") != std::string::npos;   // or nearly
    const bool plain = !inCode_ && !t.sentence && !named && out.markdown == text;
    if (plain && Certain(text, t.lineBefore, t.lineAfter) && !Refers(t.lineBefore, text, t.lineAfter)) return true;
    if (!Current()) return false;

    t.typed = out.markdown;
    Surround(t);
    if (WriteAsTyped(t, out)) return true;
    if (!inCode_ && (WriteEscaped(t, out) || WriteAtReference(t, out) || WriteOpening(t, out))) return true;
    if (t.known) WriteAnew(t, out);
    else if (!inCode_ && !t.block && StartsBlock(t.lineBefore + t.typed + t.lineAfter, t.below)) out.markdown = t.escaped;
    return true;
}

// Obsidian's marks, which the page does not tell of: a letter that would make one with those beside it.
bool PageEditor::WriteDialect(const Typing& t, Typed& out) const {
    const char sign = t.text[0];
    const std::string_view last = std::string_view(t.lineBefore).substr(t.lineBefore.empty() ? 0 : t.lineBefore.size() - 1);
    // The page does not say it of a cell whose table has a formula.
    const bool odd = inCell_ && std::count(t.lineBefore.begin(), t.lineBefore.end(), '`') % 2 != 0;
    const bool code = inCode_ || (odd && Has(t.lineAfter, '`'));
    if (!code && t.text.size() == 1) {
        const auto doubles = [&](std::string_view beside) { return Has("=%[", sign) && !beside.empty() && beside[0] == sign; };
        const auto name = [](char c) { return Blank(c) || c == '-' || !Punctuation(c); };   // "^" begins a block's
        const bool names = sign == '^' && AllBlank(last) && std::all_of(t.lineAfter.begin(), t.lineAfter.end(), name);
        if (names || doubles(last) || doubles(t.lineAfter)) {
            out.markdown = Escaped(sign);
            return true;
        }
    }
    if (!code && Ends(t.lineBefore, "==") && Begins(t.lineAfter, "==")) {
        out.back = 1;   // between two marks that would have a text
        out.markdown = Escaped('=') + Escaped(t.text);
        return true;
    }
    if (t.text.size() == 1 && (!Punctuation(sign) || sign == '-') && sign != ' ' && (t.lineAfter.empty() || !Punctuation(t.lineAfter[0]))) {
        // A letter behind such a "^" already there.
        const size_t word = t.lineBefore.find_last_of(" \t") + 1;
        const bool names = word < t.lineBefore.size() && t.lineBefore[word] == '^';
        if (names && t.lineBefore.find_first_of("*_~`[]<>&\\$|", word) == std::string::npos) {
            out.back = t.lineBefore.size() - word;
            out.markdown = Escaped('^') + t.lineBefore.substr(word + 1) + std::string(t.text);
            return true;
        }
    }
    return false;
}

// What the paragraph shows with the text, as the page tells it, and what could begin or end there.
void PageEditor::Surround(Typing& t) const {
    const Paragraph& p = t.p;
    const size_t at = t.at;
    t.known = t.found && at >= p.begin && at <= p.end && p.end - p.begin <= kMaxChecked;
    t.before = t.known ? Copy(p.begin, at) : t.lineBefore;
    t.after = t.known ? OneLine(Copy(at, p.end)) : t.lineAfter;
    t.line = t.before.size() - std::min(t.before.size(), t.lineBefore.size());
    // The page shows one of two blanks side by side, both with text between them.
    const auto shown = [&] {
        const std::string head = TextOf(p, p.at.at, caret_.at), tail = TextOf(p, caret_.at, p.textEnd);
        return head + std::string(t.text) + (Ends(head, " ") && HidesBlank(t.after) ? " " : "") + tail;
    };
    t.wanted = Plain(t.known ? shown() : Shown(t.before, Here()) + std::string(t.text) + Shown(t.after, Here()));
    t.markers = Copy(LineStart(at), t.lineBegin);
    t.heading = t.known && p.style->role == doc::Role::Heading;
    t.atx = t.heading && p.prefix.find('#') != std::string::npos;
    t.content = inCell_ || t.atx || inCaption_ != Caption::None;
    // An empty paragraph's line may lie right under another's.
    t.below = t.known && (!p.empty || p.item) ? t.lineBegin > p.begin : GoesOn(LineStart(at));
    t.block = t.content || StartsBlock(t.lineBefore + t.lineAfter, t.below);
    t.item = !t.block && (!t.known || BelowItem(p));
    t.label = Has(t.text, '}') && TinyPdf::Internal::LabelEnds(t.before + t.typed).kind != TinyPdf::Internal::Label::None;
    t.beside = t.known && BesideCode(p);
    for (const char c : t.text) t.escaped += t.label && c == '}' ? std::string(kBrace) : Escaped(c);
}

// Whether `piece` behind `head` shows the text typed and leaves what is around it what it is: no name, link, picture or block
// begins or ends with it.
bool PageEditor::Shows(const Typing& t, const std::string& head, const std::string& piece) const {
    if (t.label && piece == t.typed) return false;   // a name
    // What ends it may be behind a formula.
    const bool target = piece == "(" && Ends(head, "]");
    if (t.sentence && (piece == "[" || piece == "`" || piece.back() == '$' || target)) return false;
    if (piece == "[" && t.after.find("![") != std::string::npos) return false;   // the engine looks for links before pictures
    const bool embeds = piece.back() == '!' && (piece.size() == 1 || obsidian_);
    if (embeds && Begins(t.after, "[")) return false;   // it would be a picture, or what is embedded
    if (t.text.back() == '\\' && t.after.substr(0, 1) == "@") return false;   // which keeps a reference from being one, and does not show
    if (inCell_ && t.after.empty() && piece.back() == '\\') return false;
    const std::string all = head + piece + t.after;
    if (t.known && Linked(t.p) && all.find("](") != std::string::npos) return false;
    if (t.heading) {
        const auto named = [](const std::string& content) { return NameOf(content) != std::string::npos; };
        if (named(all) && !named(t.before + t.after)) return false;
        if (!named(head + piece + t.lineAfter) && named(t.before + t.lineAfter)) return false;
        if (t.atx && ClosesHeading(all)) return false;
    }
    if (!t.content || t.beside) {
        const std::string line = t.Line(head, piece), was = t.lineBefore + t.lineAfter;
        if (!t.content && NamesCaption(line)) return false;
        if (t.beside && !IsCaption(was) && IsCaption(line)) return false;
        if (!t.block && IsRule(std::string(SkipQuotes(t.markers)) + line)) return false;
        const bool same = t.block && (t.content || was[0] == line[0]);   // the block that is there
        if (!same && (StartsBlock(line, t.below) || (t.item && LoneDash(line)))) return false;
    }
    if (!Holds(inCaption_, all) || (MadePicture(all, t.wanted) && !MadePicture(t.before + t.after, t.wanted))) return false;
    if (t.known && inCell_ && Ambiguous(all) && !Ambiguous(Copy(t.p.begin, t.p.end))) return false;
    if (t.known && (t.p.led || t.p.followed) && !InSentence(t.p, all)) return false;
    return (t.known ? Reading(t.p, head + piece + Copy(t.at, t.p.end)) : Plain(Shown(all, Here()))) == t.wanted;
}

// How far behind the text its place is: the engine may take what follows it for a part of it, or it for a part of that.
size_t PageEditor::Past(const Typing& t, const std::string& piece) const {
    const std::string all = t.before + piece + (t.known ? Copy(t.at, t.p.end) : t.lineAfter);
    const size_t letters = Letters(t.known ? TextOf(t.p, t.p.at.at, caret_.at) : Shown(t.before, Here())).size() + Letters(t.text).size();
    const size_t shown = BehindLetters(all, letters, Here(), t.known && t.p.item), end = t.before.size() + piece.size();
    return shown > end ? shown - end : 0;
}

// The text as it is typed, or with its signs as text.
bool PageEditor::WriteAsTyped(const Typing& t, Typed& out) const {
    if (Shows(t, t.before, t.typed)) {
        out.behind = Past(t, t.typed);
        // A bracket before a reference would be of its text.
        if (out.behind > 0 && Refers({}, {}, t.after) && Shows(t, t.before, t.escaped)) {
            out.markdown = t.escaped;
            out.behind = 0;
        }
        return true;
    }
    if (inCode_ || !Shows(t, t.before, t.escaped)) return false;
    out.markdown = t.escaped;
    out.behind = Past(t, t.escaped);
    return true;
}

// The text by the numbers of its signs, where a backslash is no help, as for a digit behind a formula; or behind the sign
// before it as text.
bool PageEditor::WriteEscaped(const Typing& t, Typed& out) const {
    std::string numbers;
    for (const char c : t.text) {
        if (Punctuation(c) || Digit(c)) numbers += "&#" + std::to_string(static_cast<int>(c)) + ";";
        else numbers += c;
    }
    if (!(inCell_ && Refers(t.before, {}, t.after)) && Shows(t, t.before, numbers)) {
        out.markdown = std::move(numbers);
        return true;
    }
    if (t.before.size() <= t.line || !Punctuation(t.before.back())) return false;
    const std::string last = Escaped(t.before.back()), head = t.before.substr(0, t.before.size() - 1) + last;
    for (const std::string* const piece : {&t.typed, &t.escaped}) {
        if (!Shows(t, head, *piece)) continue;
        out.back = 1;
        out.markdown = last + *piece;
        return true;
    }
    return false;
}

// The text at a name or a reference, which a letter there would change: a name typed is text, as all that is typed, and a
// reference right before the text or behind it is set off by brackets.
bool PageEditor::WriteAtReference(const Typing& t, Typed& out) {
    if (!t.known || !map_->References()) return false;
    const std::string& before = t.before;
    const size_t sign = before.rfind('@');
    if (sign != std::string::npos && sign >= t.line && (sign == 0 || before[sign - 1] != '\\')) {
        const std::string head = before.substr(0, sign) + std::string(inHeading_ ? kHeadingSign : kSign) + before.substr(sign + 1);
        if (Shows(t, head, t.typed)) {
            out.back = before.size() - sign;
            out.markdown = head.substr(sign) + t.typed;
            return true;
        }
    }
    size_t from = 0, to = 0;
    const auto reference = [&](const Position& left, const Position& right) {
        return OneParagraph(left, right) && map_->SourceRange(left, right.at, from, to) && from < to && editor_.Buffer().At(from) == '@';
    };
    if (reference(map_->Previous(caret_), caret_) && to == t.at) {
        const std::string set = "[" + Copy(from, to) + "]", head = before.substr(0, before.size() - (to - from)) + set;
        for (const std::string* const piece : {&t.typed, &t.escaped}) {
            if (!Shows(t, head, *piece)) continue;
            out.back = to - from;
            out.markdown = set + *piece;
            return true;
        }
    }
    if (reference(caret_, map_->Next(caret_)) && from == t.at) {
        const std::string set = "[" + Copy(from, to) + "]", end = OneLine(Copy(to, t.p.end));
        for (const std::string* const piece : {&t.typed, &t.escaped}) {
            const std::string all = before + *piece + set + end;
            if (Plain(Shown(all, Here())) != t.wanted || !Holds(inCaption_, all)) continue;
            Apply({{from, to - from, *piece + set}}, t.at + piece->size());
            out.markdown.clear();
            return true;
        }
    }
    return false;
}

// The text where it ends something begun before it: that beginning is written as text.
bool PageEditor::WriteOpening(const Typing& t, Typed& out) const {
    static constexpr struct {
        char close, open;
    } kPairs[] = {{'`', '`'}, {'>', '<'}, {';', '&'}, {'~', '~'}, {'*', '*'}, {'_', '_'}, {')', '['}, {']', '['}, {'$', '$'}};
    for (const auto& pair : kPairs) {
        if (t.text.back() != pair.close) continue;
        std::string head = t.before;
        for (size_t i = head.size(); i-- > t.line && t.before.size() - i <= 256;) {
            if (head[i] != pair.open || (i > 0 && head[i - 1] == '\\')) continue;
            head.replace(i, 1, Escaped(pair.open));
            for (const std::string* const piece : {&t.typed, &t.escaped}) {
                if (!Shows(t, head, *piece)) continue;
                out.back = t.before.size() - i;
                out.markdown = head.substr(i) + *piece;
                return true;
            }
        }
    }
    return false;
}

// Text in the style of what is before the caret in `p`.
doc::InlineSpan PageEditor::LikeBefore(const Paragraph& p, std::string_view text) const {
    const std::vector<doc::InlineSpan> spans = p.empty ? std::vector<doc::InlineSpan>() : Spans(p, p.at.at, caret_.at);
    doc::InlineSpan span;
    if (!spans.empty() && !spans.back().raw) span = spans.back();
    span.text = std::string(text);
    return span;
}

// Writes the paragraph anew with the text; what cannot be written there is not taken.
void PageEditor::WriteAnew(const Typing& t, Typed& out) {
    out.markdown.clear();
    if (t.text.back() == '\\' && t.after.substr(0, 1) == "@") return;
    Rewrite anew;
    if (Rewritten(t.p, caret_.at, caret_.at, OneSpan(LikeBefore(t.p, t.text)), anew)) Put(anew, anew.last);
}

// Whether text on the line that starts at `lineStart` goes on from the one above.
bool PageEditor::GoesOn(size_t lineStart) const {
    if (lineStart == 0) return false;
    const std::string above = Copy(LineStart(lineStart - 1), lineStart - 1);
    const ui::markdown::LinePrefix item = ui::markdown::ParseLinePrefix(above);
    // An item's text goes on too.
    const std::string_view text = std::string_view(above).substr(item.list ? item.markerEnd : item.quoteEnd);
    return !AllBlank(text) && !StartsBlock(text);
}

// Whether a listing or its caption is next to the paragraph: "Listing: words" there would be the caption.
bool PageEditor::BesideCode(const Paragraph& p) const {
    if (!map_->References() || p.cell) return false;
    Position other;
    Paragraph q;
    for (const bool next : {true, false}) {
        const bool there = next ? NextParagraph(p.at, other) : PreviousParagraph(p.at, other);
        if (there && Find(other, q) && (q.code || q.caption != Caption::None)) return true;
    }
    return false;
}

// "# ", "- ", "1. ", "> " and "[ ] " typed at the start of a paragraph, `p` when that is `known`, make the block they mean.
bool PageEditor::AutoBlock(size_t at, const Paragraph& p, bool known) {
    if (inCode_ || inCell_ || inCaption_ != Caption::None) return false;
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
    if (hashes && known && (p.followed || HasPicture(p))) return false;   // a heading names no formula, and shows no picture
    if (hashes && known && LineEnd(at) < p.end) {   // it has one line
        end = p.end;
        rest = OneLine(Copy(at, end));
    }
    Apply({{from, end - from, block + rest}}, from + block.size());
    return true;
}

// `line` as a paragraph of its own above a block when the caret is at its start, else below it.
void PageEditor::TypeBeside(const Paragraph& p, std::string_view line) {
    const std::string container = Continuation(p.prefix), blank = "\n" + TrimmedEnd(container) + "\n" + container;
    std::string text(line);
    if (caret_.at == p.at.at && p.textEnd > p.at.at) {
        const bool above = p.lineStart > 0 && !AllBlank(OneLine("\n" + Copy(LineStart(p.lineStart - 1), p.lineStart - 1)));
        const bool under = above && !ui::markdown::ParseLinePrefix(p.prefix).list;
        const std::string lead = p.led || under ? blank : std::string();
        Apply({{p.begin, 0, lead + text + blank}}, p.begin + lead.size() + text.size());
        return;
    }
    const size_t at = p.followed ? p.end : LineEnd(p.end), next = LineEnd(at);
    text.insert(0, blank);
    const size_t caret = at + text.size();
    if (p.followed) {
        const size_t rest = PastBlanks(at);
        std::string behind = Copy(rest, LineEnd(rest));
        const std::vector<Replacement> edits = NoBlock(p, rest);
        for (size_t i = edits.size(); i-- > 0;) behind.replace(edits[i].pos - rest, edits[i].len, edits[i].text);
        Apply({{at, LineEnd(rest) - at, text + blank + behind}}, caret);
        return;
    }
    if (next < editor_.Buffer().Size() && !AllBlank(Copy(next + 1, LineEnd(next + 1)))) text += "\n" + TrimmedEnd(container);
    Apply({{at, 0, std::move(text)}}, caret);
}

// Markdown put where the page has no place, at a comment, a page break or the front matter: a paragraph of its own there.
void PageEditor::PutApart(const std::string& own) {
    const size_t size = editor_.Buffer().Size();
    const size_t front = Copy(0, std::min<size_t>(size, 3)) == "---" ? ui::markdown::FrontMatterEnd(Copy(0, size)) : 0;
    const size_t at = std::max(editor_.Caret(), front), line = LineStart(at);
    const std::string above = Copy(0, at);
    const size_t comment = above.rfind("<!--");
    const bool within = comment != std::string::npos && above.find("-->", comment) == std::string::npos;
    if (within && Copy(at, size).find("-->") == std::string::npos) return;   // all below is in it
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
        if (from == std::string_view::npos || line[from] != open[mark]) continue;
        if (AllBlank(line.substr(from + run(line, from)))) longest = std::max(longest, run(line, from));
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
    const auto roleOf = [&](const Position& at) { return map_->Of().flow->styles->paragraphs[map_->ParagraphOf(at).style].role; };
    for (Position at = p.at; PreviousParagraph(at, at) && roleOf(at) == p.style->role;) {
        if (!map_->ParagraphRange(at, begin, end) || LineEnd(end) + 1 != first) break;
        first = LineStart(begin);
    }
    const std::string open = first > 0 ? Copy(LineStart(first - 1), first - 1) : std::string();
    const size_t mark = open.find_first_of("`~");
    if (mark != std::string::npos && open.find_first_not_of(" >") == mark) return open.substr(0, mark);
    return AllBlank(p.prefix) || Has(p.prefix, '>') ? p.prefix : std::string();
}

// Puts `code` in place of [begin, end) in a line of code, which it keeps, with those it begins, in the item or quote it is in.
void PageEditor::PutCode(const Paragraph& p, size_t begin, size_t end, std::string_view code) {
    std::vector<Replacement> edits;
    const std::string inside = CodeInside(p), text = Replaced(code, '\n', "\n" + inside);
    const size_t moved = WidenFence(p, Copy(p.lineStart, begin) + text + Copy(end, LineEnd(end)), edits);
    const size_t missing = AllBlank(p.prefix) && AllBlank(inside) && p.prefix.size() < inside.size() ? inside.size() - p.prefix.size() : 0;
    if (begin == p.lineStart) edits.push_back({begin, end - begin, std::string(missing, ' ') + text});
    else {
        if (missing > 0) edits.push_back({p.lineStart, 0, std::string(missing, ' ')});
        edits.push_back({begin, end - begin, text});
    }
    Apply(std::move(edits), begin + moved + missing + text.size());
}

// Gives a block of code without a line, `p`, one to write in; false for others.
bool PageEditor::OpenCode(const Paragraph& p) {
    size_t mark = 0;
    if (!inCodeBlock_ || !AtFence(p, mark)) return false;
    const size_t at = LineStart(p.begin), end = LineEnd(p.begin);
    const std::string inside = Continuation(Copy(at, at + mark)), above = at > 0 ? Copy(LineStart(at - 1), at - 1) : std::string();
    const std::string_view opening = std::string_view(above).substr(ui::markdown::ParseLinePrefix(above).markerEnd);
    // Above the fence that ends the block, or below one that nothing ends yet.
    if (IsFence(SkipBlanks(opening))) Apply({{at, 0, inside + "\n"}}, at + inside.size());
    else Apply({{end, 0, "\n" + inside}}, end + 1 + inside.size());
    return true;
}

// Whether a picture or a formula is written beside the caret, which may be a block of its own: the page tells.
bool PageEditor::AtThing(size_t at) const {
    const std::string before = Copy(std::max(LineStart(at), at - std::min<size_t>(at, 2)), at);
    const std::string after = Copy(at, std::min(LineEnd(at), at + 4));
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

// Behind a space after a style, which goes on over it: its end moves behind the new text, where that is read as its end.
// False when the text is typed as any other.
bool PageEditor::TypeOn(std::string_view text, size_t at) {
    const size_t from = heldAt_, behind = from + held_.size();
    if (held_.empty() || at <= behind || !AllBlank(Copy(behind, at))) return false;
    if (AllBlank(text)) {
        editor_.HandleText(text);
        return true;
    }
    size_t lineBegin = 0, lineEnd = 0;
    Around(at, lineBegin, lineEnd);
    if (lineBegin > from || lineEnd - lineBegin > kMaxChecked) return false;
    const std::string between = Copy(behind, at), piece = Escaped(text), before = Copy(lineBegin, from), after = Copy(at, lineEnd);
    if (Letters(Shown(before + between + piece + held_ + after, Here())) !=
        Letters(Shown(before + held_ + between, Here())) + Letters(text) + Letters(Shown(after, Here()))) return false;
    Apply({{from, at - from, between + piece + held_}}, from + between.size() + piece.size());
    if (piece == text) plainBegin_ = from + between.size();   // without a letter the space would be the style's end
    return true;
}

// How many delimiters a space between `before` and `after` has to pass to leave them what they are: some of those that open a
// style before it, or that close one behind it. None where it can stand, and where no way helps.
void PageEditor::PassedMarks(const std::string& before, const std::string& after, size_t& opening, size_t& closing) const {
    opening = closing = 0;
    const auto delimiter = [&](char c) { return c == '*' || c == '_' || c == '~' || (obsidian_ && c == '='); };
    const auto alone = [](std::string_view marks) { return marks == "~" || marks == "="; };   // which mean nothing
    size_t opens = 0, closes = 0;
    while (closes < after.size() && delimiter(after[closes])) closes++;
    while (opens < before.size() && delimiter(before[before.size() - 1 - opens])) opens++;
    if (alone(std::string_view(before).substr(before.size() - opens))) opens = 0;
    if (alone(std::string_view(after).substr(0, closes))) closes = 0;
    // Those that show at the caret are text.
    if (Current() && caret_.Valid()) {
        const std::string& all = map_->ChunkOf(caret_).text;
        const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
        if (opens > 0 && caret_.at > paragraph.textBegin && all[caret_.at - 1] == before.back()) opens = 0;
        if (closes > 0 && caret_.at < paragraph.textEnd && all[caret_.at] == after.front()) closes = 0;
    }
    if (opens == 0 && closes == 0) return;
    const std::string shown = Letters(Shown(before + after, Here()));
    const auto keeps = [&](size_t place) {
        std::string line = before + after;
        line.insert(place, 1, ' ');
        return !(inHeading_ && ClosesHeading(line)) && Letters(Shown(line, Here())) == shown;
    };
    if (keeps(before.size())) return;
    for (size_t k = 1; k <= opens && !after.empty(); k++) {
        if (!keeps(before.size() - k)) continue;
        opening = k;
        return;
    }
    for (size_t k = 1; k <= closes && !before.empty() && !Blank(before.back()); k++) {
        if (!keeps(before.size() + k)) continue;
        closing = k;
        return;
    }
}

// A space is no part of a style's edge: it goes outside the delimiters. False when it goes where it is typed.
bool PageEditor::TypeSpace(std::string_view text, size_t at) {
    size_t from = 0, to = 0;
    Around(at, from, to);
    // In front of the text it would be indentation.
    if (at == leads_ || (!inCell_ && from >= at && (at == LineStart(at) || Blank(editor_.Buffer().At(at - 1))))) return true;
    if (from > at || to - from > kMaxChecked) return false;
    const std::string after = Copy(at, to);
    size_t opening = 0, closing = 0;
    PassedMarks(Copy(from, at), after, opening, closing);
    if (opening > 0) {
        Apply({{at - opening, 0, std::string(text)}}, at + text.size());
        return true;
    }
    if (closing == 0) return false;
    // Styles turned off end here; the others go on with the next word.
    bool off = false;
    for (const Style style : {Style::Bold, Style::Italic, Style::Underline, Style::Strike}) {
        bool& pending = pending_[static_cast<int>(style)];
        if (!pending || !caret_.Valid() || !map_ || !Styled(caret_, caret_.at, style)) continue;
        pending = false;
        off = true;
    }
    Apply({{at + closing, 0, std::string(text)}}, at + closing + text.size());
    if (off) return true;
    held_ = after.substr(0, closing);
    heldAt_ = at;
    return true;
}

// Puts text at the caret as Markdown that shows it.
void PageEditor::PutTyped(std::string_view text, size_t at, const Paragraph& p, bool found) {
    if (at == leads_ && !kept_) {
        Apply({{at, 0, " "}}, at);
        Lead(true);
    }
    Typed typed;
    if (!WriteTyped(at, text, p, found, typed)) {
        Again(std::string(text), Event::Kind::Text);
        return;
    }
    if (typed.markdown.empty()) return;
    if (typed.back > 0) {
        Apply({{at - typed.back, typed.back, typed.markdown}}, at - typed.back + typed.markdown.size());
        return;
    }
    const size_t from = plainBegin_, to = plainEnd_;
    editor_.HandleText(typed.markdown);
    if (typed.behind > 0) editor_.Select(editor_.Caret() + typed.behind, editor_.Caret() + typed.behind);
    if (typed.markdown == text && typed.behind == 0 && from != kNoSource && at >= from && at <= to) {
        plainBegin_ = from;
        plainEnd_ = to + typed.markdown.size();
    } else {
        plainBegin_ = plainEnd_ = editor_.Caret();
    }
}

void PageEditor::TypeNow(std::string_view text) {
    const auto again = [&] { Again(std::string(text), Event::Kind::Text); };   // once the page shows the text as it is now
    bool refused = false;
    if (editor_.HasSelection() && (!Current() || EraseSelection(refused))) {
        again();
        return;
    }
    if (refused) return;
    const size_t at = editor_.Caret();
    const bool spaces = AllBlank(text);
    Paragraph here;
    const bool found = Current() && Find(caret_, here);
    if (Current() && !found) {   // its place is not known, or there is none
        if (!caret_.Valid() && !spaces) PutApart(AsText(Escaped(text), false));
        return;
    }
    if (found && here.whole && at >= here.begin && at <= here.end) {
        if (!spaces) TypeBeside(here, doc::InlineMarkdown(OneSpan(TextSpan(std::string(text))), doc::InlinePlace::Line, obsidian_));
        return;
    }
    if (found && obsidian_ && InNoteName(at)) {
        // Nothing that ends a name, or hides or marks a part of it.
        const auto beside = [&](size_t i) { return i < editor_.Buffer().Size() && editor_.Buffer().At(i) == text[0]; };
        const bool ends = text.find_first_of("[]|`\\") != std::string_view::npos, half = text[0] == '%' || text[0] == '=';
        if (ends || (half && (beside(at) || beside(at - 1)))) return;
    }
    if ((found && OpenCode(here)) || (!Current() && !inCodeBlock_ && AtThing(at))) {
        again();
        return;
    }
    if (inCodeBlock_ && (text.find_first_of("`~") != std::string_view::npos || (at > 0 && LineStart(at) == at))) {
        // It may be read as the block's end, or as a line outside of the item the block is in.
        if (found) PutCode(here, at, at, text);
        else again();
        return;
    }
    if (found && (at < here.begin || at > (here.caption != Caption::None ? here.end : LineEnd(EndOf(here))))) {
        MoveTo(caret_, false);   // beside the text the page has it in
        if (editor_.Caret() != at) again();
        else if (!spaces) PutApart(AsText(Escaped(text), false));   // that is written elsewhere
        return;
    }
    if (text == " " && AutoBlock(at, here, found)) return;
    if (!spaces && std::any_of(std::begin(pending_), std::end(pending_), [](bool on) { return on; })) {
        if (!found) {
            again();
            return;
        }
        if (TypeStyled(here, text)) return;
    }
    if (TypeOn(text, at)) return;
    held_.clear();
    if (spaces && !inCode_ && TypeSpace(text, at)) return;
    if (found && here.empty && at == here.begin && at > here.lineStart && !here.prefix.empty() && here.prefix.back() == '#') {
        // A heading of marks alone.
        Apply({{at, 0, " "}}, at + 1);
        again();
        return;
    }
    PutTyped(text, at, here, found);
}

// Text typed after a style was turned on or off at the caret in `p`.
bool PageEditor::TypeStyled(const Paragraph& p, std::string_view text) {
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
        const bool within = caret_.at < map_->ParagraphOf(caret_).textEnd && !after.empty();
        const bool more = within && shown[caret_.at] == after[0];   // text, no delimiter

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
    if (!p.code && p.end - p.begin <= kMaxChecked) {
        const std::string wanted = Plain(TextOf(p, p.at.at, caret_.at) + std::string(text) + TextOf(p, caret_.at, p.textEnd));
        if (!Says(p, Copy(p.begin, target) + open + escaped + close + Copy(target, p.end), wanted)) {
            // Delimiters that would not be read as such here: written anew.
            doc::InlineSpan typed = LikeBefore(p, text);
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
