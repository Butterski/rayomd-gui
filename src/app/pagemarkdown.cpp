// SPDX-License-Identifier: Apache-2.0
#include "app/pagemarkdown.h"

#include "core/label.h"
#include "core/markdown_parser.h"
#include "ui/markdownedit.h"

#include <algorithm>
#include <utility>

namespace rgui::pagemarkdown {

bool Punctuation(char c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

std::string Plain(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool space = false;
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == kGhost[0] && text.compare(i, kGhost.size(), kGhost) == 0) {
            i += kGhost.size() - 1;
            continue;
        }
        if (text[i] == ' ' || text[i] == '\n' || text[i] == '\t') {
            space = true;
            continue;
        }
        const auto object = [&] {
            return out.size() >= doc::kObjectBytes && out.compare(out.size() - doc::kObjectBytes, doc::kObjectBytes, doc::kObject) == 0;
        };
        if (space && !out.empty() && !object()) out += ' ';
        space = false;
        out += text[i];
    }
    return out;
}

namespace {

// `text` from the first thing it shows on.
std::string_view FromShown(std::string_view text) {
    for (;;) {
        text.remove_prefix(std::min(text.find_first_not_of(" \n\t"), text.size()));
        if (text.substr(0, kGhost.size()) != kGhost) return text;
        text.remove_prefix(kGhost.size());
    }
}

} // namespace

bool ShowsNothing(std::string_view text) { return FromShown(text).empty(); }

bool IsObject(std::string_view text) {
    text = FromShown(text);
    return text.substr(0, doc::kObjectBytes) == doc::kObject && ShowsNothing(text.substr(doc::kObjectBytes));
}

std::string Letters(std::string_view text) {
    std::string out;
    for (const char c : Plain(text)) {
        if (c != ' ') out += c;
    }
    return out;
}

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

std::string AsRead(std::string_view source) {
    std::string out;
    size_t from = 0;
    for (size_t at = source.find("  \n"); at != std::string_view::npos; at = source.find("  \n", from)) {
        out += OneLine(source.substr(from, at - from)) + "\n";
        from = at + 2;
        while (from + 1 < source.size() && (Blank(source[from + 1]) || source[from + 1] == '>')) from++;
        from++;
    }
    return out + OneLine(source.substr(from));
}

std::vector<doc::InlineSpan> OnOneLine(std::vector<doc::InlineSpan> spans) {
    for (doc::InlineSpan& span : spans) {
        if (span.raw) span.text = span.text.compare(0, 3, "  \n") == 0 ? "<br>" : OneLine(span.text);   // a line break stays one
    }
    return spans;
}

doc::InlineSpan RawSpan(std::string markdown) {
    doc::InlineSpan span;
    span.raw = true;
    span.text = std::move(markdown);
    return span;
}

doc::InlineSpan TextSpan(std::string text) {
    doc::InlineSpan span;
    span.text = std::move(text);
    return span;
}

std::vector<doc::InlineSpan> OneSpan(doc::InlineSpan span) {
    std::vector<doc::InlineSpan> spans;
    spans.push_back(std::move(span));
    return spans;
}

bool Alike(const doc::InlineSpan& a, const doc::InlineSpan& b) {
    if (a.raw || b.raw || a.link != b.link) return false;
    const bool lines = a.strike == b.strike && a.underline == b.underline && a.mark == b.mark && a.script == b.script;
    return lines && a.bold == b.bold && a.italic == b.italic && a.code == b.code;
}

void EraseEach(std::string& text, std::string_view gone) {
    for (size_t at = text.find(gone); at != std::string::npos; at = text.find(gone, at)) text.erase(at, gone.size());
}

std::string Replaced(std::string_view text, char c, std::string_view with) {
    std::string out;
    for (const char t : text) {
        if (t == c) out += with;
        else out += t;
    }
    return out;
}

std::vector<std::string_view> LinesOf(std::string_view text) {
    std::vector<std::string_view> lines;
    for (size_t at = 0; at <= text.size();) {
        const size_t stop = std::min(text.find('\n', at), text.size());
        lines.push_back(text.substr(at, stop - at));
        at = stop + 1;
    }
    while (!lines.empty() && AllBlank(lines.back())) lines.pop_back();
    lines.erase(lines.begin(), std::find_if_not(lines.begin(), lines.end(), AllBlank));
    return lines;
}

std::string Backslashed(char c) {
    switch (c) {
    case '<': return "&lt;";
    case '>': return "&gt;";
    case '&': return "&amp;";
    default: break;
    }
    if (std::string_view("\\`*_{}[]()#+-.!").find(c) != std::string_view::npos) return std::string("\\") + c;
    if (Punctuation(c)) return "&#" + std::to_string(static_cast<int>(c)) + ";";
    return std::string(1, c);
}

namespace {

// Whether a line that begins with '<' begins a block of HTML: with an element that does not stand in text.
bool StartsHtml(std::string_view line) {
    const size_t name = line.substr(1, 1) == "/" ? 2 : 1;
    size_t end = name;
    while (end < line.size() && ((line[end] | 32) >= 'a' && (line[end] | 32) <= 'z')) end++;
    const std::string_view tag = line.substr(name, end - name);
    if (end < line.size() && (line[end] == ':' || line[end] == '@' || line[end] == '.')) return false;   // an address
    for (const std::string_view inl : {"u", "mark", "sup", "sub", "b", "i", "s", "a", "br", "em", "strong", "del", "ins", "code", "kbd",
                                       "span", "img", "small", "q", "var", "samp"}) {
        if (tag == inl) return false;
    }
    return !tag.empty() || (line.size() > 2 && (line[1] == '!' || line[1] == '?'));
}

// Whether a line is the one under a table's head.
bool RulesTable(std::string_view line) {
    return Has(line, '-') && Has(line, '|') && OnlyOf(line, "|-: \t");
}

} // namespace

bool StartsBlock(std::string_view line, bool below) {
    size_t at = 0;
    while (at < line.size() && line[at] == ' ' && at < 3) at++;
    line.remove_prefix(at);
    if (line.empty()) return false;
    if (line[0] != '$') line = line.substr(0, line.find('\n'));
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
        if (below && line[0] == '-' && AllBlank(line.substr(run('-')))) return true;
        size_t marks = 0;
        for (const char c : line) {
            if (c == line[0]) marks++;
            else if (!Blank(c)) return below && line[0] == '-' && RulesTable(line);
        }
        if (marks >= 3 && line[0] != '+') return true;
        break;
    }
    case '=': return below && AllBlank(line.substr(run('=')));
    case '<': {
        // A comment is a block with what is on its line, but may begin a paragraph.
        if (const size_t close = CommentEnd(line); close > 0) {
            const size_t text = line.find_first_not_of(" \t", close);
            return below || text == std::string_view::npos || StartsBlock(line.substr(text));
        }
        return StartsHtml(line);
    }
    case '$': return run('$') >= 2 && line.substr(2).find("$$") == std::string_view::npos;
    case '\\': return line.compare(0, 10, "\\pagebreak") == 0 || line.compare(0, 8, "\\newpage") == 0;
    case '[': {
        const size_t close = line.find("]:");
        if (close != std::string_view::npos && close > 1) return true;
        return line == "[TOC]" || line == "[[_TOC_]]";
    }
    default: break;
    }
    if (below && (line[0] == '|' || line[0] == ':' || line[0] == '-') && RulesTable(line)) return true;
    if (!Digit(line[0])) return false;
    size_t digits = 0;
    while (digits < line.size() && Digit(line[digits])) digits++;
    const bool mark = digits <= 9 && digits + 1 < line.size() && (line[digits] == '.' || line[digits] == ')');
    return mark && ends(digits + 1);
}

std::string AsText(std::string line, bool below) {
    if (const size_t comment = CommentEnd(line); comment > 0) {   // it would show
        const size_t text = std::min(line.find_first_not_of(" \t", comment), line.size());
        return line.substr(0, text) + AsText(line.substr(text), below);
    }
    if (!StartsBlock(line, below)) return line;
    size_t mark = line.find_first_not_of(' ');
    while (Digit(line[mark])) mark++;   // "1\."
    if (line[mark] == '[') {
        // By its colon, as the brackets may be those of a note or a link.
        const std::string_view first = std::string_view(line).substr(0, line.find('\n'));
        const size_t colon = first.find("]:");
        const bool one = colon != std::string_view::npos && !Has(first.substr(colon + 2), "]:");
        if (one && !Has(first.substr(0, colon), '`')) mark = colon + 1;
    }
    return line.replace(mark, 1, Backslashed(line[mark]));
}

std::string_view BehindComments(std::string_view line) {
    while (line.substr(0, 4) == "<!--" && line.find("-->") != std::string_view::npos) {
        line.remove_prefix(line.find("-->") + 3);
        line.remove_prefix(std::min(line.find_first_not_of(" \t"), line.size()));
    }
    return line;
}

std::string FenceFor(std::string_view code) {
    size_t longest = 0;
    for (size_t at = code.find('`'); at != std::string_view::npos; at = code.find('`', at)) {
        const size_t end = std::min(code.find_first_not_of('`', at), code.size());
        longest = std::max(longest, end - at);
        at = end;
    }
    return std::string(std::max<size_t>(3, longest + 1), '`');
}

bool IsCaption(std::string_view line) {
    line = BehindComments(line);
    const size_t colon = line.substr(0, 1) == ":" ? 0 : line.substr(0, 8) == "Listing:" ? 7 : std::string_view::npos;
    return colon != std::string_view::npos && colon + 1 < line.size() && (Blank(line[colon + 1]) || line[colon + 1] == '\n');
}

bool NamesCaption(std::string_view text) {
    text = BehindComments(text);
    const bool words = text.substr(0, 1) == ":" || text.substr(0, 6) == "Table:" || text.substr(0, 8) == "Listing:";
    return words && TinyPdf::Internal::LabelEnds(text).kind != TinyPdf::Internal::Label::None;
}

bool LoneDash(std::string_view line) {
    const size_t dash = line.find('-');
    return dash != std::string_view::npos && AllBlank(line.substr(0, dash)) && AllBlank(line.substr(dash + 1));
}

bool HasDash(std::string_view text) {
    for (size_t at = text.find('\n'); at != std::string_view::npos; at = text.find('\n', at + 1)) {
        std::string_view line = text.substr(at + 1, text.find('\n', at + 1) - at - 1);
        line.remove_prefix(ui::markdown::ParseLinePrefix(line).quoteEnd);
        if (LoneDash(line)) return true;
    }
    return false;
}

std::string NoMark(std::string line) {
    if (const size_t text = line.size() - BehindComments(line).size(); text > 0) return line.substr(0, text) + NoMark(line.substr(text));
    size_t mark = std::min(line.find_first_not_of(" \t"), line.size()), end = mark;
    while (end < line.size() && Digit(line[end])) end++;
    const std::string_view marks = end > mark ? ".)" : "-+*#";
    const bool marked = end < line.size() && Has(marks, line[end]);
    if (!marked || !AllBlank(std::string_view(line).substr(end + 1))) return line;
    return line.replace(end, 1, Backslashed(line[end]));
}

std::string NoFirstMark(std::string content) {
    const size_t end = std::min(content.find('\n'), content.size());
    if (StartsBlock(content)) return AsText(std::move(content), false);
    return NoMark(content.substr(0, end)) + content.substr(end);
}

std::string NoInnerMarks(std::string content) {
    for (size_t at = content.find('\n'); at != std::string::npos; at = content.find('\n', at + 1)) {
        const size_t text = content.find_first_not_of(" \t>", at + 1), end = content.find('\n', at + 1);
        if (end == std::string::npos) break;
        if (text < end) content.replace(text, end - text, NoMark(content.substr(text, end - text)));
    }
    return content;
}

size_t BlockNameOf(std::string_view content) {
    content = content.substr(0, content.find_last_not_of(" \t\n") + 1);
    const size_t word = content.find_last_of(" \t\n") + 1;
    if (content.size() < word + 2 || content[word] != '^') return std::string_view::npos;
    const auto sign = [](char c) { return c == '-' || Digit(c) || ((c | 32) >= 'a' && (c | 32) <= 'z'); };
    return std::all_of(content.begin() + static_cast<std::ptrdiff_t>(word) + 1, content.end(), sign) ? word : std::string_view::npos;
}

std::string NoLastMark(std::string content) {
    const size_t line = content.rfind('\n'), text = line == std::string::npos ? 0 : content.find_first_not_of(" \t>", line + 1);
    return text == std::string::npos ? content : content.substr(0, text) + NoMark(content.substr(text));
}

bool IsRule(std::string_view line) {
    size_t marks = 0;
    char mark = 0;
    for (const char c : line) {
        if (Blank(c)) continue;
        if (mark == 0) mark = c;
        if (c != mark || (c != '-' && c != '*' && c != '_')) return false;
        marks++;
    }
    return marks >= 3;
}

bool ClosesHeading(std::string_view content) {
    while (!content.empty() && Blank(content.back())) content.remove_suffix(1);
    const size_t text = content.find_last_not_of('#');
    return text == std::string_view::npos ? !content.empty() : text + 1 < content.size() && Blank(content[text]);
}

size_t CodeBegin(std::string_view line) {
    size_t open = 0, begin = std::string_view::npos;   // how many marks began it
    for (size_t at = 0; at < line.size();) {
        if (line[at] == '\\' && open == 0) {
            at += 2;
            continue;
        }
        const size_t end = line[at] == '`' ? std::min(line.find_first_not_of('`', at), line.size()) : at + 1;
        if (line[at] == '`' && (open == 0 || open == end - at)) {
            open = open == 0 ? end - at : 0;
            begin = open == 0 ? std::string_view::npos : end;
        }
        at = end;
    }
    return begin;
}

bool HeadingText(std::string_view line) {
    const size_t mark = std::min(line.find_first_not_of(" \t>"), line.size());
    return !AllBlank(line.substr(std::min(line.find_first_not_of('#', mark), line.size())));
}

size_t NameOf(std::string_view line) {
    return TinyPdf::Internal::SectionLabel(line.substr(0, line.find_last_not_of("# \t") + 1));
}

bool Balanced(std::string_view text) {
    int depth = 0;
    for (size_t at = text.find('<'); at != std::string_view::npos; at = text.find('<', at + 1)) {
        const bool close = text.compare(at + 1, 1, "/") == 0;
        size_t end = at + (close ? 2 : 1);
        const size_t name = end;
        while (end < text.size() && ((text[end] | 32) >= 'a' && (text[end] | 32) <= 'z')) end++;
        const std::string_view tag = text.substr(name, end - name);
        if (tag.empty() || tag == "br" || tag == "img" || end >= text.size() || (text[end] != '>' && text[end] != ' ')) continue;
        depth += close ? -1 : 1;
        if (depth < 0) return false;
    }
    return depth == 0;
}

std::string Continuation(std::string_view prefix) {
    const ui::markdown::LinePrefix p = ui::markdown::ParseLinePrefix(prefix);
    std::string out(prefix.substr(0, p.quoteEnd));
    if (!p.list) {
        for (const char c : prefix.substr(p.quote ? prefix.size() : p.quoteEnd)) {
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

std::string Relined(std::string_view content, std::string_view from, const std::string& to) {
    std::string out;
    for (size_t at = 0; at < content.size(); at++) {
        out += content[at];
        if (content[at] != '\n') continue;
        out += to;
        // As much of the container's marks as stands there.
        const auto within = [&] { return at + 1 < content.size() && (Blank(content[at + 1]) || content[at + 1] == '>'); };
        for (size_t skip = 0; skip < from.size() && within(); skip++) at++;
    }
    return out;
}

std::string NoComments(std::string text) {
    for (size_t at = text.find("<!--"); at != std::string::npos; at = text.find("<!--")) {
        const size_t end = text.find("-->", at);
        if (end == std::string::npos) break;
        text.erase(at, end + 3 - at);
    }
    return text;
}

size_t BehindHidden(std::string_view line) {
    size_t text = 0;
    while (line.compare(text, 2, "%%") == 0) {
        const size_t close = line.find("%%", text + 2);
        if (close == std::string_view::npos) break;
        text = std::min(line.find_first_not_of(" \t", close + 2), line.size());
    }
    return text;
}

std::string DialectMarks(std::string_view line) {
    std::string marks(line.size(), 0);
    const auto mark = [&](size_t from, size_t to) { std::fill_n(marks.begin() + static_cast<std::ptrdiff_t>(from), to - from, '\1'); };
    for (size_t at = 0; at + 1 < line.size();) {
        const char c = line[at];
        if (c == '`') {
            const size_t run = std::min(line.find_first_not_of(c, at), line.size()) - at, close = line.find(std::string(run, c), at + run);
            at = close == std::string_view::npos ? at + run : close + run;
            continue;
        }
        if (c == '\\' || marks[at] != 0 || line[at + 1] != c || (c != '[' && c != '=' && c != '%')) {
            at += c == '\\' ? 2 : 1;
            continue;
        }
        const size_t close = line.find(c == '[' ? "]]" : line.substr(at, 2), at + 2);
        const bool words = close != std::string_view::npos && close > at + 2;
        if (words && (c != '[' || !Has(line.substr(at + 2, close - at - 2), '['))) {
            const size_t bar = c == '[' ? line.substr(0, close).find('|', at) : std::string_view::npos;
            const size_t embeds = c == '[' && at > 0 && line[at - 1] == '!' ? 1 : 0;
            const size_t opened = bar == std::string_view::npos ? at + 2 : bar + 1;
            mark(at - embeds, c == '%' ? close : opened);
            mark(close, close + 2);
        }
        at += 2;
    }
    return marks;
}

std::string NoCode(std::string text) {
    for (size_t at = text.find_first_of("`\\"); at != std::string::npos; at = text.find_first_of("`\\", at)) {
        if (text[at] == '\\') {
            at += 2;
            continue;
        }
        const size_t marks = std::min(text.find_first_not_of('`', at), text.size()) - at;
        const size_t end = text.find(text.substr(at, marks), at + marks);
        if (end == std::string::npos) at += marks;
        else text.erase(at, end + marks - at);
    }
    return text;
}

std::string TrimmedEnd(std::string text) {
    while (!text.empty() && Blank(text.back())) text.pop_back();
    return text;
}

std::string Unbarred(std::string_view content) {
    std::string out;
    out.reserve(content.size());
    for (size_t i = 0; i < content.size(); i++) {
        if (content[i] == '|') break;
        if (content[i] == '\\' && i + 1 < content.size()) {
            if (content[i + 1] != '|') out += content[i];
            i++;
        }
        out += content[i];
    }
    return out;
}

size_t ClosingBracket(std::string_view line, size_t from) {
    int depth = 0;
    for (size_t i = from; i < line.size(); i++) {
        if (line[i] == '\\') i++;
        else if (line[i] == '[') depth++;
        else if (line[i] == ']' && depth-- == 0) return i;
    }
    return std::string_view::npos;
}

bool MadePicture(std::string_view content, std::string_view shows) {
    size_t pictures = 0, objects = 0;
    for (size_t at = content.find("!["), next = 0; at != std::string_view::npos; at = content.find("![", next)) {
        std::string words;
        TinyPdf::Internal::ImageSource picture;
        size_t marks = 0;
        while (marks < at && content[at - 1 - marks] == '\\') marks++;
        const size_t end = marks % 2 != 0 ? 0 : TinyPdf::Internal::ParseImageAt(content, at, words, picture);
        if (end != 0) {
            const size_t inner = content.find("![", at + 2), target = content.find("](", at);
            if (inner < end - 1 && (target == std::string_view::npos || inner + 1 < target)) return true;   // two in one
        }
        pictures += end != 0;
        next = end != 0 ? end : at + 2;
    }
    if (pictures == 0) return false;
    const std::string_view object(doc::kObject, doc::kObjectBytes);
    for (size_t at = shows.find(object); at != std::string_view::npos; at = shows.find(object, at + object.size())) objects++;
    return pictures > objects;
}

bool IsPicture(std::string_view source) {
    if (source.substr(0, 2) == "<a") return source.find("<img") != std::string_view::npos;   // one in a link
    return source.substr(0, 2) == "![" || source.substr(0, 3) == "[![" || source.substr(0, 4) == "<img";
}

std::vector<doc::InlineSpan> Paired(std::vector<doc::InlineSpan> spans) {
    const auto tag = [](const doc::InlineSpan& span) {
        const std::string_view text = span.text;
        return span.raw && text.size() > 2 && text[0] == '<' && text[1] != '!' && text != "<br>" && !IsPicture(text);
    };
    std::vector<size_t> open, alone;
    for (size_t i = 0; i < spans.size(); i++) {
        if (!tag(spans[i])) continue;
        if (spans[i].text[1] != '/') open.push_back(i);
        else if (open.empty()) alone.push_back(i);
        else open.pop_back();
    }
    alone.insert(alone.end(), open.begin(), open.end());
    std::sort(alone.begin(), alone.end());
    for (size_t i = alone.size(); i-- > 0;) spans.erase(spans.begin() + static_cast<std::ptrdiff_t>(alone[i]));
    return spans;
}

std::vector<doc::InlineSpan> Hidden(std::string& gap, int& anchors) {
    static constexpr std::string_view kStyles[] = {"b", "strong", "i", "em", "s", "del", "strike", "u", "ins",
                                                   "mark", "sup", "sub", "code", "kbd", "samp", "tt", "br"};
    std::vector<doc::InlineSpan> hidden;
    for (size_t at = gap.find_first_of("<!"); at != std::string::npos; at = gap.find_first_of("<!", at)) {
        size_t end = 0;
        if (gap.compare(at, 4, "<!--") == 0) {
            end = gap.find("-->", at) == std::string::npos ? 0 : gap.find("-->", at) + 3;
        } else if (gap.compare(at, 2, "![") == 0) {
            std::string words;
            TinyPdf::Internal::ImageSource picture;
            end = TinyPdf::Internal::ParseImageAt(gap, at, words, picture);
        } else if (gap[at] == '<') {
            size_t name = at + (gap.compare(at + 1, 1, "/") == 0 ? 2 : 1), stop = name;
            while (stop < gap.size() && (gap[stop] | 32) >= 'a' && (gap[stop] | 32) <= 'z') stop++;
            const std::string_view tag = std::string_view(gap).substr(name, stop - name);
            const size_t close = gap.find('>', stop);
            const bool ends = name == at + 2;
            const bool style = std::find(std::begin(kStyles), std::end(kStyles), tag) != std::end(kStyles);
            bool kept = !style && !tag.empty() && close != std::string::npos;
            if (kept && tag == "a") {
                kept = ends ? anchors > 0 : gap.substr(at, close - at).find("href") == std::string::npos;
                if (kept) anchors += ends ? -1 : 1;
            }
            if (kept) end = close + 1;
        }
        if (end == 0) {
            at++;
            continue;
        }
        hidden.push_back(RawSpan(gap.substr(at, end - at)));
        gap.erase(at, end - at);
    }
    return hidden;
}

const char* Delimiter(Style style, bool close) {
    switch (style) {
    case Style::Bold: return "**";
    case Style::Italic: return "*";
    case Style::Underline: return close ? "</u>" : "<u>";
    case Style::Strike: return "~~";
    case Style::Code: return "`";
    }
    return "";
}

bool& Flag(doc::InlineSpan& span, Style style) {
    switch (style) {
    case Style::Bold: return span.bold;
    case Style::Italic: return span.italic;
    case Style::Underline: return span.underline;
    case Style::Strike: return span.strike;
    case Style::Code: break;
    }
    return span.code;
}

} // namespace rgui::pagemarkdown
