// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include "core/inline_trace.h"
#include "core/label.h"
#include "core/markdown_parser.h"
#include "doc/references.h"
#include "ui/markdownedit.h"
#include "ui/markdownnames.h"

#include <algorithm>
#include <iterator>
#include <unordered_map>
#include <utility>

namespace rgui {
namespace {

using doc::kNoSource;
using doc::kNone;

// What keeps "@fig:rig" from being a reference, in a heading too, where the engine looks for them in the text it shows;
// and "{#fig:rig}" from being a name.
constexpr std::string_view kSign = "\\@", kHeadingSign = "\\\\@", kBrace = "&#125;";
constexpr const char* kBracket = "&#93;";    // before a "(" in a picture's words, which would end one that is a link
constexpr const char* kBacktick = "&#96;";   // in the line that opens a fence
constexpr size_t kMaxLabel = 4096;   // the braces of a name are no longer
constexpr size_t kMaxChecked = 16 * 1024;             // longer lines are not read again on a key press

bool Blank(char c) { return c == ' ' || c == '\t'; }
bool Digit(char c) { return c >= '0' && c <= '9'; }
bool Punctuation(char c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}
bool AllBlank(std::string_view text) { return std::all_of(text.begin(), text.end(), Blank); }

// What a comparison of texts looks at: spaces and line ends of any number as one space, none at the ends,
// no ghosts, none behind a formula or picture either: behind a display formula in a sentence the page shows none.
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
        const auto object = [&] {
            return out.size() >= doc::kObjectBytes && out.compare(out.size() - doc::kObjectBytes, doc::kObjectBytes, doc::kObject) == 0;
        };
        if (space && !out.empty() && !object()) out += ' ';
        space = false;
        out += text[i];
    }
    return out;
}

// `text` without its spaces, line ends and ghosts.
std::string Letters(std::string_view text) {
    std::string out;
    for (const char c : Plain(text)) {
        if (c != ' ') out += c;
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

// The same as it is read: a line break stays one.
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

// A character of syntax as text: behind a backslash where the engine takes one, else by its number.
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

// Whether a line of content (after its container's markers) starts another block than a paragraph; `below`:
// under a line of the paragraph it would be in, which it may turn into a heading.
bool StartsBlock(std::string_view line, bool below = false) {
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
            else if (!Blank(c)) return below && line[0] == '-' && line.find('|') != std::string_view::npos && line.find_first_not_of("|-: \t") == std::string_view::npos;   // a table's
        }
        if (marks >= 3 && line[0] != '+') return true;
        break;
    }
    case '=': return below && AllBlank(line.substr(run('=')));
    case '<': {
        // A comment is a block with what is on its line, but may begin a paragraph.
        if (const size_t close = line.compare(0, 4, "<!--") == 0 ? line.find("-->") : std::string_view::npos; close != std::string_view::npos) {
            const size_t text = line.find_first_not_of(" \t", close + 3);
            return below || text == std::string_view::npos || StartsBlock(line.substr(text));
        }
        // An element of its own starts a block of HTML; one that stands in text does not.
        size_t name = 1;
        if (name < line.size() && line[name] == '/') name++;
        size_t end = name;
        while (end < line.size() && ((line[end] | 32) >= 'a' && (line[end] | 32) <= 'z')) end++;
        const std::string_view tag = line.substr(name, end - name);
        for (const std::string_view inl : {"u", "mark", "sup", "sub", "b", "i", "s", "a", "br", "em", "strong", "del", "ins", "code", "kbd", "span", "img", "small", "q", "var", "samp"}) {
            if (tag == inl) return false;
        }
        return !tag.empty() || (line.size() > 2 && (line[1] == '!' || line[1] == '?'));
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
    if (below && (line[0] == '|' || line[0] == ':' || line[0] == '-') && line.find('-') != std::string_view::npos && line.find('|') != std::string_view::npos && line.find_first_not_of("|-: \t") == std::string_view::npos) return true;   // a table's
    if (!Digit(line[0])) return false;
    size_t digits = 0;
    while (digits < line.size() && Digit(line[digits])) digits++;
    return digits <= 9 && digits < line.size() && (line[digits] == '.' || line[digits] == ')') && ends(digits + 1) && digits + 1 < line.size();
}

std::string NoIndent(std::string line) { return line.erase(0, line.find_first_not_of(" \t")); }

// A line of a paragraph's text with what would start another block (StartsBlock) as text.
std::string AsText(std::string line, bool below) {
    if (const size_t comment = line.compare(0, 4, "<!--") == 0 ? line.find("-->") : std::string::npos; comment != std::string::npos) {   // it would show
        const size_t text = std::min(line.find_first_not_of(" \t", comment + 3), line.size());
        return line.substr(0, text) + AsText(line.substr(text), below);
    }
    if (!StartsBlock(line, below)) return line;
    size_t mark = line.find_first_not_of(' ');
    while (Digit(line[mark])) mark++;   // "1\."
    return line.replace(mark, 1, Backslashed(line[mark]));
}

// A line from what is behind the comments it begins with.
std::string_view BehindComments(std::string_view line) {
    while (line.substr(0, 4) == "<!--" && line.find("-->") != std::string_view::npos) {
        line.remove_prefix(line.find("-->") + 3);
        line.remove_prefix(std::min(line.find_first_not_of(" \t"), line.size()));
    }
    return line;
}

// The marks around a block of code that none of its lines ends.
std::string FenceFor(std::string_view code) {
    size_t longest = 0;
    for (size_t at = code.find('`'); at != std::string_view::npos; at = code.find('`', at)) {
        const size_t end = std::min(code.find_first_not_of('`', at), code.size());
        longest = std::max(longest, end - at);
        at = end;
    }
    return std::string(std::max<size_t>(3, longest + 1), '`');
}

bool IsFence(std::string_view line) { return line.substr(0, 3) == "```" || line.substr(0, 3) == "~~~"; }

// Whether a line would give the listing next to it its words.
bool IsCaption(std::string_view line) {
    line = BehindComments(line);
    const size_t colon = line.substr(0, 1) == ":" ? 0 : line.substr(0, 8) == "Listing:" ? 7 : std::string_view::npos;
    return colon != std::string_view::npos && colon + 1 < line.size() && Blank(line[colon + 1]);
}

// Whether a paragraph's text would be the caption of a table or a listing by the name behind it.
bool NamesCaption(std::string_view text) {
    text = BehindComments(text);
    const bool words = text.substr(0, 1) == ":" || text.substr(0, 6) == "Table:" || text.substr(0, 8) == "Listing:";
    return words && TinyPdf::Internal::LabelEnds(text).kind != TinyPdf::Internal::Label::None;
}

bool LoneDash(std::string_view line) {
    const size_t dash = line.find('-');
    return dash != std::string_view::npos && AllBlank(line.substr(0, dash)) && AllBlank(line.substr(dash + 1));
}

// Whether a line but the first is a '-' alone, which is an item in one.
bool HasDash(std::string_view text) {
    for (size_t at = text.find('\n'); at != std::string_view::npos; at = text.find('\n', at + 1)) {
        std::string_view line = text.substr(at + 1, text.find('\n', at + 1) - at - 1);
        line.remove_prefix(ui::markdown::ParseLinePrefix(line).quoteEnd);
        if (LoneDash(line)) return true;
    }
    return false;
}

// `line` with a mark that has nothing behind it, "1." or "+", as text: with a space there it would begin an item.
std::string NoMark(std::string line) {
    size_t mark = std::min(line.find_first_not_of(" \t"), line.size()), end = mark;
    while (end < line.size() && Digit(line[end])) end++;
    const std::string_view marks = end > mark ? ".)" : "-+*#";
    if (end >= line.size() || marks.find(line[end]) == std::string_view::npos || !AllBlank(std::string_view(line).substr(end + 1))) return line;
    return line.replace(end, 1, Backslashed(line[end]));
}

// A paragraph's lines with the first as text (AsText, NoMark).
std::string NoFirstMark(std::string content) {
    const size_t end = std::min(content.find('\n'), content.size());
    if (StartsBlock(content)) return AsText(std::move(content), false);
    return NoMark(content.substr(0, end)) + content.substr(end);
}

// Lines of a paragraph with a last one that may have a space behind it (NoMark).
std::string NoLastMark(std::string content) {
    const size_t line = content.rfind('\n'), text = line == std::string::npos ? 0 : content.find_first_not_of(" \t>", line + 1);
    return text == std::string::npos ? content : content.substr(0, text) + NoMark(content.substr(text));
}

// Whether a whole line, its markers too, is a rule: "- --".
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

// Whether a heading's content ends in marks that would be read as its line's end.
bool ClosesHeading(std::string_view content) {
    while (!content.empty() && Blank(content.back())) content.remove_suffix(1);
    const size_t text = content.find_last_not_of('#');
    return text == std::string_view::npos ? !content.empty() : text + 1 < content.size() && Blank(content[text]);
}

// Where the name in a heading's line begins, before the marks that may end it; npos for none.
size_t NameOf(std::string_view line) {
    return TinyPdf::Internal::SectionLabel(line.substr(0, line.find_last_not_of("# \t") + 1));
}

// Whether every inline element of a stretch of Markdown begins and ends in it.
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

// The markers of a line up to its content: what the next line of the same paragraph starts with, quotes
// kept, list markers and headings as spaces.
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

// Lines of `from`'s content as those of `to`'s, in its quote or item.
std::string Relined(std::string_view content, std::string_view from, const std::string& to) {
    std::string out;
    for (size_t at = 0; at < content.size(); at++) {
        out += content[at];
        if (content[at] != '\n') continue;
        out += to;
        for (size_t skip = 0; skip < from.size() && at + 1 < content.size() && (Blank(content[at + 1]) || content[at + 1] == '>'); skip++) at++;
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

// `text` without its inline code, for what brackets in it do.
std::string NoCode(std::string text) {
    for (size_t at = text.find_first_of("`\\"); at != std::string::npos; at = text.find_first_of("`\\", at)) {
        if (text[at] == '\\') {
            at += 2;
            continue;
        }
        const size_t marks = std::min(text.find_first_not_of('`', at), text.size()) - at, end = text.find(text.substr(at, marks), at + marks);
        if (end == std::string::npos) at += marks;
        else text.erase(at, end + marks - at);
    }
    return text;
}

std::string TrimmedEnd(std::string text) {
    while (!text.empty() && Blank(text.back())) text.pop_back();
    return text;
}

// A cell's content as it is read: "\\|" is a bar, and one that is not behind a backslash ends the cell.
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

// The ']' that closes a bracket opened before `from`; npos for none.
size_t ClosingBracket(std::string_view line, size_t from) {
    int depth = 0;
    for (size_t i = from; i < line.size(); i++) {
        if (line[i] == '\\') i++;
        else if (line[i] == '[') depth++;
        else if (line[i] == ']' && depth-- == 0) return i;
    }
    return std::string_view::npos;
}

// Whether more pictures are read in a paragraph's content than it `shows`: they are looked for before references.
bool MadePicture(std::string_view content, std::string_view shows) {
    size_t pictures = 0, objects = 0;
    for (size_t at = content.find("!["), next = 0; at != std::string_view::npos; at = content.find("![", next)) {
        std::string words;
        TinyPdf::Internal::ImageSource picture;
        size_t marks = 0;
        while (marks < at && content[at - 1 - marks] == '\\') marks++;
        const size_t end = marks % 2 != 0 ? 0 : TinyPdf::Internal::ParseImageAt(content, at, words, picture);
        if (end != 0 && content.substr(at + 2, end - at - 2).find("![") != std::string_view::npos && content.substr(at + 2, content.find("](", at) - at - 2).find("![") != std::string_view::npos) return true;   // two in one
        pictures += end != 0;
        next = end != 0 ? end : at + 2;
    }
    if (pictures == 0) return false;
    for (size_t at = shows.find(doc::kObject); at != std::string_view::npos; at = shows.find(doc::kObject, at + doc::kObjectBytes)) objects++;
    return pictures > objects;
}

// Whether what is written so is a formula, which a title shows as text.
bool IsFormula(std::string_view source) { return source.size() > 2 && source[0] == '$'; }

// Whether what is written so is a picture, which one that is missing shows as words.
bool IsPicture(std::string_view source) {
    return source.substr(0, 2) == "![" || source.substr(0, 3) == "[![" || source.substr(0, 4) == "<img";
}

// `spans` without tags whose other end is not among them.
std::vector<doc::InlineSpan> Paired(std::vector<doc::InlineSpan> spans) {
    const auto tag = [](const doc::InlineSpan& span) { return span.raw && span.text.size() > 2 && span.text[0] == '<' && span.text[1] != '!' && span.text != "<br>" && span.text.compare(0, 4, "<img") != 0; };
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

// Whether a line below a paragraph may be none of it, though it need not be.
bool EndsText(const std::string& line) { return StartsBlock(line + " ") || line.compare(0, 4, "<!--") == 0 || IsPicture(line) || line.find('|') != std::string::npos; }

// What of the Markdown between two texts of a paragraph shows nothing and is no mark of a style or a link, each as it is
// written: comments, tags that no style has, pictures without words. `anchors`: how many <a> without a target are open. The
// rest of it stays in `gap`.
std::vector<doc::InlineSpan> Hidden(std::string& gap, int& anchors) {
    static constexpr std::string_view kStyles[] = {"b", "strong", "i", "em", "s", "del", "strike", "u", "ins", "mark", "sup", "sub", "code", "kbd", "samp", "tt", "br"};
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
            bool kept = !tag.empty() && close != std::string::npos && std::find(std::begin(kStyles), std::end(kStyles), tag) == std::end(kStyles);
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
        doc::InlineSpan span;
        span.raw = true;
        span.text = gap.substr(at, end - at);
        hidden.push_back(std::move(span));
        gap.erase(at, end - at);
    }
    return hidden;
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

// ---- what Markdown shows ------------------------------------------------------------------------------------

// What a paragraph's or a cell's content shows.
std::string PageEditor::Shown(std::string_view content, doc::InlinePlace place) const {
    const doc::ReferenceWriter* const references = map_ ? map_->References() : nullptr;
    if (const size_t end = content.find('\n'); end != std::string_view::npos) {
        // No mark goes on over a line break, but for the code that references are not looked for in.
        const std::string written = references ? references->Write(content, false) : std::string(content);
        std::string shown;
        for (size_t at = 0; at <= written.size();) {
            const size_t stop = std::min(written.find('\n', at), written.size());
            if (at > 0) shown += '\n';
            shown += doc::InlineText(std::string_view(written).substr(at, stop - at), nullptr);
            at = stop + 1;
        }
        return shown;
    }
    if (place == doc::InlinePlace::Cell) {
        return doc::InlineText(content.find('|') != std::string_view::npos ? Unbarred(content) : std::string(content), references);
    }
    return doc::InlineText(content, references, place == doc::InlinePlace::Heading);
}

// What `content` shows as that of `p`. An item's lines are one for the engine, line breaks too.
std::string PageEditor::Reading(const Paragraph& p, std::string_view content) const {
    return Plain(Shown(p.item ? OneLine(content) : AsRead(content), p.Place()));
}

// Whether a cell reads otherwise when references are looked for in what it shows, as the engine may do in a table with formulas.
bool PageEditor::Ambiguous(std::string_view content) const {
    const doc::ReferenceWriter* const references = map_ ? map_->References() : nullptr;
    if (!references || content.find('@') == std::string_view::npos) return false;
    const std::string read = Unbarred(content);
    return doc::InlineText(read, references) != doc::InlineText(read, references, true);
}

// Where in a paragraph's content the first `letters` bytes of what it shows end, spaces not counted; its size
// when it shows fewer.
size_t PageEditor::BehindLetters(std::string_view content, size_t letters, doc::InlinePlace place, bool item) const {
    if (letters == 0) return 0;
    if (place == doc::InlinePlace::Cell && content.find("\\|") != std::string_view::npos) {
        const size_t read = BehindLetters(Unbarred(content), letters, doc::InlinePlace::Line);
        size_t at = 0;
        for (size_t i = 0; i < read && at < content.size(); i++) at += content.compare(at, 2, "\\|") == 0 ? 2 : 1;
        return at;
    }
    if (const size_t end = content.find("  \n"); end != std::string_view::npos && !item) {
        const size_t first = Letters(Shown(OneLine(content.substr(0, end)), place)).size();
        if (letters <= first) return BehindLetters(content.substr(0, end), letters, place);
        const size_t next = std::min(content.find_first_not_of(" \t>", end + 3), content.size());
        return next + BehindLetters(content.substr(next), letters - first, place);
    }
    std::string line(content);
    for (size_t i = 0; i < line.size(); i++) {
        if (line[i] != '\n') continue;
        line[i] = ' ';
        while (i + 1 < line.size() && (Blank(line[i + 1]) || line[i + 1] == '>')) line[++i] = ' ';
    }
    std::string text;
    std::vector<TinyPdf::Internal::InlinePiece> pieces;
    std::unordered_map<std::string, int> notes;   // a reference to one is one thing
    for (size_t at = line.find("[^"); at != std::string::npos; at = line.find("[^", at + 2)) {
        if (const size_t close = line.find(']', at); close != std::string::npos) notes.emplace(line.substr(at + 2, close - at - 2), 1);
    }
    if (map_ && map_->References() && line.find('@') != std::string::npos) {
        text = map_->References()->Trace(line, place == doc::InlinePlace::Heading, notes, pieces);
    } else {
        TinyPdf::Internal::InlineRuns runs;
        TinyPdf::Internal::TraceInlineRuns(line, runs, pieces, &notes);
        text = std::move(runs.text);
    }
    size_t seen = 0;
    for (const TinyPdf::Internal::InlinePiece& piece : pieces) {
        const std::string_view source = std::string_view(line).substr(piece.from, piece.size);
        if (!piece.copied && source.compare(0, 4, "![](") == 0 && place == doc::InlinePlace::Heading) continue;   // which does not show
        if (!piece.copied && (source[0] == '$' || source.compare(0, 2, "![") == 0 || (source.size() > 2 && source.compare(0, 2, "\\(") == 0) || source.compare(0, 2, "[^") == 0)) {
            seen += doc::kObjectBytes;   // one thing of the page
            if (seen >= letters) return piece.from + piece.size;
            continue;
        }
        for (uint32_t i = 0; i < piece.length; i++) {
            if (text[piece.at + i] != ' ' && ++seen == letters) return piece.copied ? piece.from + i + 1 : piece.from + piece.size;
        }
    }
    return content.size();
}

bool PageEditor::Refers(std::string_view before, std::string_view text, std::string_view after) const {
    if (!map_ || !map_->References()) return false;
    const size_t blank = before.find_last_of(" \t\n");
    return before.find('@', blank == std::string_view::npos ? 0 : blank) != std::string_view::npos || text.find('@') != std::string_view::npos ||
           after.substr(0, after.find_first_of(" \t\n")).find('@') != std::string_view::npos;
}

std::string PageEditor::Escaped(char c) const {
    if (inCell_ && c == '\\') return "&#92;";   // before a bar it would escape that
    if (inCaption_ == Caption::Fence && c == '`') return kBacktick;
    if (c == '@' && map_ && map_->References()) return "\\@";
    return Backslashed(c);
}

std::string PageEditor::Escaped(std::string_view text) const {
    std::string out;
    for (const char c : text) {
        if (inCell_ && c == '|') out += "\\|";
        else if ((inCaption_ == Caption::Fence && c == '"') || (!inCode_ && std::string_view("*_~`[]<>&\\$").find(c) != std::string_view::npos)) out += Escaped(c);
        else out += c;
    }
    return out;
}

bool PageEditor::Holds(Caption caption, std::string_view content) {
    if (caption == Caption::Fence) return content.find_first_of("\"`\n") == std::string_view::npos;
    if (caption == Caption::Line) {   // nor is its name behind a backslash
        const size_t text = content.find_last_not_of('\\');
        return content.find("\n\n") == std::string_view::npos && (content.size() - (text == std::string_view::npos ? 0 : text + 1)) % 2 == 0;
    }
    if (caption == Caption::None) return true;
    // Its brackets are closed in it, and its end closes the figure's.
    const std::string words = std::string(content) + "]", shown = NoCode(words);
    return ClosingBracket(words, 0) == content.size() && ClosingBracket(shown, 0) + 1 == shown.size() && content.find("]:") == std::string_view::npos;
}

bool PageEditor::ShowsPicture(const doc::InlineSpan& span) {
    return span.raw && span.text.find("![") != std::string::npos;
}

bool PageEditor::IsReference(const doc::InlineSpan& span) {
    if (!span.raw || span.text.size() < 2) return false;
    return span.text[0] == '@' || (span.text[0] == '[' && span.text[1] != '^' && span.text.find('@') != std::string::npos);
}

std::vector<doc::InlineSpan> PageEditor::Placed(const std::vector<doc::InlineSpan>& all, Caption caption, doc::InlinePlace place, bool part) const {
    namespace engine = TinyPdf::Internal;
    const auto alike = [](const doc::InlineSpan& a, const doc::InlineSpan& b) {
        return !a.raw && !b.raw && a.bold == b.bold && a.italic == b.italic && a.strike == b.strike && a.underline == b.underline && a.code == b.code && a.mark == b.mark &&
               a.script == b.script && a.link == b.link;
    };
    std::vector<doc::InlineSpan> spans;   // as long as they look alike, for names that lie in two
    for (const doc::InlineSpan& span : all) {
        if (!spans.empty() && alike(spans.back(), span)) spans.back().text += span.text;
        else spans.push_back(span);
    }
    const doc::ReferenceWriter* const references = map_ ? map_->References() : nullptr;
    const auto edge = [&](size_t k, size_t of) {   // but for what a link's bracket stands before
        return k < spans.size() && !IsReference(spans[k]) && (place == doc::InlinePlace::Heading || spans[k].link == spans[of].link) ? spans[k].text : std::string();
    };
    const auto behind = [&](size_t k) {
        std::string text = edge(k + 1, k);
        for (size_t next = k + 2; next < spans.size() && text.size() < 64 && !edge(next, k).empty(); next++) text += edge(next, k);
        return text;
    };
    std::vector<doc::InlineSpan> out;
    std::vector<engine::InlinePiece> pieces;
    out.reserve(spans.size());
    for (size_t k = 0; k < spans.size(); k++) {
        if (spans[k].raw) {
            out.push_back(spans[k]);
            if (IsReference(spans[k])) out.back().text = ui::markdown::ReferenceBetween(spans[k].text, k > 0 ? edge(k - 1, k) : std::string(), behind(k));
            continue;
        }
        doc::InlineSpan like = spans[k];
        like.text.clear();
        if (caption == Caption::Fence) like.code = false;
        // The characters that need more than the writer gives them go in as Markdown.
        const std::string& text = spans[k].text;
        std::string ahead;   // a name may begin there
        for (size_t from = out.size(); from > 0 && ahead.size() < 64;) ahead.insert(0, out[--from].text);
        const bool before = std::any_of(spans.begin() + static_cast<std::ptrdiff_t>(k), spans.end(), [](const doc::InlineSpan& span) { return IsReference(span) || ShowsPicture(span); });
        pieces.clear();
        if (references && text.find('@') != std::string::npos) {
            std::string read = text;
            if (part || before || caption == Caption::Figure) std::replace(read.begin(), read.end(), '[', '(');   // which are escaped
            references->Write(read, true, &pieces);
        }
        const auto markdown = [&](size_t at) -> std::string {
            if (!spans[k].link.empty() && text.compare(at, 2, "[^") == 0) return "&#91;";   // no note
            if (part && !spans[k].link.empty() && (text[at] == '[' || text[at] == ']')) return text[at] == '[' ? "&#91;" : std::string(kBracket);
            if (part && std::string_view("[]`*_~$<\\").find(text[at]) != std::string_view::npos) return Backslashed(text[at]);
            switch (text[at]) {
            case '(': if (part && at > 0 && text[at - 1] == ']') return "&#40;";
                return at == 0 && k > 0 && IsReference(spans[k - 1]) ? "&#40;" : at == 0 && k > 0 && spans[k - 1].raw && spans[k - 1].text.compare(0, 2, "[^") == 0 ? "&#40;" : "";   // no link's target
            case '[': return before || caption == Caption::Figure ? "\\[" : "";   // the link a reference becomes would begin there
            case ']':
                if (caption == Caption::Figure && (at + 1 == text.size() || text[at + 1] == '(')) return kBracket;
                [[fallthrough]];
            case ':': return caption == Caption::Figure && at > 0 && text[at - 1] == ']' ? "&#58;" : "";
            case '\\': return caption == Caption::Figure ? std::string("\\") + text[at] : "";
            case '"': case '`': return caption != Caption::Fence ? "" : text[at] == '`' ? kBacktick : Backslashed('"');
            case '}': return engine::LabelEnds(ahead + text.substr(0, at + 1)).kind != engine::Label::None || (at > 0 && text[at - 1] == '}' && engine::LabelEnds(ahead + text.substr(0, at)).kind != engine::Label::None) ? std::string(kBrace) : "";
            case '@': {
                const auto taken = [&](const engine::InlinePiece& piece) { return !piece.copied && piece.from <= at && at < size_t(piece.from) + piece.size; };
                if (std::none_of(pieces.begin(), pieces.end(), taken)) return {};
                return std::string(place == doc::InlinePlace::Heading ? kHeadingSign : kSign);
            }
            default: return {};
            }
        };
        size_t from = 0;
        const auto plain = [&](size_t to) {
            if (to == from) return;
            out.push_back(like);
            out.back().text = text.substr(from, to - from);
        };
        for (size_t at = 0; at < text.size() && !like.code; at++) {
            std::string written = markdown(at);
            if (written.empty()) continue;
            plain(at);
            out.push_back(like);   // in the style of what is around it, as "\\@" is read with the name behind it
            out.back().raw = true;
            out.back().text = std::move(written);
            from = at + 1;
        }
        plain(text.size());
    }
    return out;
}

// ---- the page and the editor ------------------------------------------------------------------------------

void PageEditor::SetMap(std::shared_ptr<const doc::PageMap> map, uint64_t revision) {
    map_ = std::move(map);
    revision_ = revision;
    Take();   // the toolbar shows what is at the caret in the frame the pages come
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
        const bool text = before > start && (!inCell_ || buffer.At(before - 1) != '|' || (before > start + 1 && buffer.At(before - 2) == '\\'));
        // Nor does the page show one before a line's end, a formula, a heading's name or marks, or the end of a link or style
        // that ends a heading or a cell.
        const std::string rest = Copy(next, end);
        const auto begins = [&](std::string_view with) { return std::string_view(rest).substr(0, with.size()) == with; };
        const bool titled = inHeading_ && Copy(start, before).find_first_not_of(" \t#>") != std::string::npos;
        const bool shows = text && before - start > ui::markdown::ParseLinePrefix(Copy(start, before) + " ").markerEnd;
        if (text && (begins("<br") || (shows && begins("<!--")) || (next > at && begins("$$")) || (titled && (begins("#") || NameOf(rest) == 0)) || ((inCell_ || titled) && (begins("](") || begins("</"))))) return here();
        if (inCell_) return text && next < end && buffer.At(next) == '|' ? here() : ghost;
        const std::string head = Copy(start, std::min(before, start + ui::markdown::kLinePrefixBytes));
        if (text && next == end && before - start > ui::markdown::ParseLinePrefix(head + " ").markerEnd &&
            head.find_first_not_of(" \t#") != std::string::npos && (inHeading_ || Copy(start, end).compare(std::min(ui::markdown::ParseLinePrefix(head).markerEnd, end - start), 4, "<!--") == 0 || end >= buffer.Size() || next >= at + 2 || blankAt(end + 1) || EndsText(NoIndent(Copy(end + 1, LineEnd(end + 1)))))) {
            return here();
        }
    }
    if (inCaption_ != Caption::None) {
        // Its words count without the spaces at their ends, and none are no caption.
        size_t from = 0, to = 0;
        Around(at, from, to);
        return at <= to && AllBlank(Copy(at, to)) && (at <= from || Blank(buffer.At(at - 1))) ? here() : ghost;
    }
    if (inCell_ || end - start > ui::markdown::kLinePrefixBytes) return ghost;
    std::string line = Copy(start, end);
    // The name of a heading is no text of it.
    if (const size_t label = NameOf(line); label != std::string::npos && start + label >= at) line.resize(label);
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
    // Spaces behind a marker: from the first on they are the empty text's.
    while (content > at - start && content > 0 && Blank(line[content - 1]) && at > start && Blank(line[at - start - 1])) content--;
    if (at - start < content || !AllBlank(std::string_view(line).substr(content))) return ghost;
    if (content == 0 || (!prefix.list && prefix.quote && content == prefix.quoteEnd)) {
        // A blank line, or one with quote markers only: a paragraph of its own between blank lines, or the line
        // after a line break.
        const auto depth = [](std::string_view of) {
            size_t quotes = 0;
            for (const char c : of.substr(0, ui::markdown::ParseLinePrefix(of).quoteEnd)) quotes += c == '>';
            return quotes;
        };
        const std::string before = start > 0 ? Copy(LineStart(start - 1), start - 1) : std::string();
        const bool above = start == 0 || blankAt(LineStart(start - 1)) || depth(before) < depth(line);
        bool below = end >= editor_.Buffer().Size() || blankAt(end + 1);
        if (!below) {
            // Or a block that ends a paragraph above it.
            const std::string next = Copy(end + 1, LineEnd(end + 1));
            const std::string_view text = std::string_view(next).substr(ui::markdown::ParseLinePrefix(next).quoteEnd);
            below = depth(next) > depth(line) || (StartsBlock(text) && text.find_first_not_of("-= \t") != std::string_view::npos);
        }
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
    if (caret_.Valid()) caret_.at = std::max(caret_.at, FirstAt(caret_));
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
    inCode_ = inCodeBlock_ = inCell_ = inHeading_ = false;
    inCaption_ = Caption::None;
    size_t textBegin = 0, textEnd = 0;
    // Beside a paragraph's text the caret is in none of it.
    if (!caret_.Valid() || !map_->ParagraphRange(caret_, textBegin, textEnd) || caret < textBegin || caret > textEnd) return;
    const doc::Chunk& chunk = map_->ChunkOf(caret_);
    const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
    const doc::Styles& styles = *map_->Of().flow->styles;
    Paragraph p;
    if (!Find(caret_, p)) return;
    inCodeBlock_ = p.code;
    inCell_ = p.cell;
    inHeading_ = p.style->role == doc::Role::Heading;
    inCaption_ = p.caption;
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
    bool needsMap = true;
    if (event.kind == Event::Kind::Text) {
        needsMap = false;   // TypeNow tells
    } else if (event.kind == Event::Kind::Key) {
        const rgui::Key key = event.key;
        if (key == rgui::Key::Z || key == rgui::Key::Y) needsMap = false;
        else if (key == rgui::Key::B || key == rgui::Key::I || key == rgui::Key::U) needsMap = editor_.HasSelection();
    }
    if (queue_.empty() && (Current() || !needsMap)) return false;
    if (queue_.empty() && event.kind == Event::Kind::Key && event.key == rgui::Key::Backspace && event.mods == 0 && !editor_.HasSelection() &&
        plainBegin_ != kNoSource && editor_.Caret() > plainBegin_ && editor_.Caret() <= plainEnd_) {
        // Inside text that shows as it is written the character before goes without a map.
        const size_t at = editor_.Caret(), before = editor_.Buffer().Prev(at), line = LineStart(at);
        const size_t from = std::max(line, at - std::min(at, ui::markdown::kMaxFilterBytes)), to = std::min(LineEnd(at), at + ui::markdown::kMaxFilterBytes);
        if ((before > plainBegin_ && !Refers(Copy(from, at), {}, Copy(at, to))) || inCodeBlock_) {
            editor_.HandleKey(rgui::Key::Backspace, 0, nullptr);
            plainEnd_ -= at - before;
            return true;
        }
    }
    queue_.push_back(std::move(event));
    return true;
}

// Does `text` once the page shows the text as it is now, before what waits already.
void PageEditor::Again(std::string text, Event::Kind kind) {
    Event event;
    event.kind = kind;
    event.text = std::move(text);
    queue_.insert(queue_.begin(), std::move(event));
}

void PageEditor::Apply(std::vector<Replacement> replacements, size_t anchor, size_t caret) {
    std::stable_sort(replacements.begin(), replacements.end(), [](const Replacement& a, const Replacement& b) { return a.pos < b.pos; });
    editor_.ReplaceAll(std::move(replacements), anchor, caret);
    plainBegin_ = plainEnd_ = editor_.Caret();
    held_.clear();
    std::fill(std::begin(pending_), std::end(pending_), false);
}

size_t PageEditor::LineStart(size_t at) const {
    const ui::TextBuffer& buffer = editor_.Buffer();
    return buffer.LineStart(buffer.LineOf(at));
}

size_t PageEditor::LineEnd(size_t at) const {
    const ui::TextBuffer& buffer = editor_.Buffer();
    return buffer.LineEnd(buffer.LineOf(at));
}

// Which caption `out` is, and a heading's name; false for one whose words cannot be edited.
bool PageEditor::FindCaption(const Position& p, Paragraph& out) const {
    const doc::Paragraph& paragraph = map_->ParagraphOf(p);
    if (out.style->role == doc::Role::Heading) {
        const std::string tail = Copy(out.end, LineEnd(out.end));
        if (const size_t label = NameOf(tail); label != std::string::npos) out.label = tail.substr(0, tail.find('}', label) + 1);
        return true;
    }
    if (FirstAt(p) <= paragraph.textBegin || paragraph.task || out.cell || out.style->role == doc::Role::Note) return true;
    // Behind the "Figure 1: " that is the engine's.
    const std::string head = TrimmedEnd(out.prefix);
    const auto ends = [&](std::string_view with) { return head.size() >= with.size() && head.compare(head.size() - with.size(), with.size(), with) == 0; };
    if (ends("caption=") || ends("caption='")) return false;   // the engine reads those with less in them
    out.caption = ends("![") ? Caption::Figure : ends("caption=\"") ? Caption::Fence : Caption::Line;
    return true;
}

// Whether a paragraph's text goes on in the line below, or from the one above, with a formula that has a name, a block of the page.
bool PageEditor::FormulaBeside(const Paragraph& p, bool below) const {
    Position other;
    size_t begin = 0, end = 0;
    if (!(below ? NextParagraph(p.at, other) : PreviousParagraph(p.at, other)) || !map_->ParagraphRange(other, begin, end) || begin == end || Copy(begin, std::min(end, begin + 2)) != "$$") return false;
    if (below) return LineEnd(p.end) < editor_.Buffer().Size() && LineStart(begin) == LineEnd(p.end) + 1 && GoesOn(LineStart(begin));
    const std::string text = Copy(begin, end);
    return LineEnd(end) + 1 == LineStart(p.begin) && TinyPdf::Internal::LabelEnds(text).kind != TinyPdf::Internal::Label::None && !ui::markdown::ParseLinePrefix(p.prefix).list && !StartsBlock(Copy(p.begin, LineEnd(p.begin)));
}

bool PageEditor::Find(const Position& p, Paragraph& out) const {
    out = Paragraph();
    if (!p.Valid() || !map_->ParagraphRange(p, out.begin, out.end)) return false;
    const doc::Chunk& chunk = map_->ChunkOf(p);
    const doc::Paragraph& paragraph = map_->ParagraphOf(p);
    out.at = {p.part, p.paragraph, paragraph.textBegin};
    out.textEnd = paragraph.textEnd;
    if (chunk.text[paragraph.textBegin] != ' ') {
        while (out.begin < out.end && Blank(editor_.Buffer().At(out.begin))) out.begin++;   // of its line, not shown
    }
    out.lineStart = LineStart(out.begin);
    out.prefix = Copy(out.lineStart, out.begin);
    if (const size_t comment = out.prefix.find("<!--"); comment != std::string::npos && AllBlank(NoComments(out.prefix.substr(comment))) &&
        Copy(out.begin, std::min(out.begin + 2, out.end)) != "$$" &&
        !(Plain(chunk.Text(paragraph)) == std::string_view(doc::kObject, doc::kObjectBytes) && Copy(out.begin, std::min(out.begin + 3, out.end)).find("![") < 2)) {   // which is of the text
        out.begin = out.lineStart + comment;
        out.prefix.resize(comment);
    }
    out.style = &map_->Of().flow->styles->paragraphs[paragraph.style];
    // The frame of a quote is a table of the page too; a cell of the Markdown's has its bars.
    out.cell = out.style->role == doc::Role::Cell &&
               (out.prefix.find('|') != std::string::npos || (out.lineStart > 0 && Copy(LineStart(out.lineStart - 1), out.lineStart - 1).find('|') != std::string::npos) || Copy(out.end, LineEnd(out.end)).find('|') != std::string::npos);
    out.code = out.style->role == doc::Role::Code || out.style->role == doc::Role::MathSource;
    if (map_->References() && !FindCaption(p, out)) return false;
    out.item = paragraph.item || paragraph.task;
    const std::string_view text = chunk.Text(paragraph);
    out.empty = out.code ? text.empty() || text == kGhost : Plain(text).empty();
    // Nothing but a picture or a formula that is a block of its own.
    out.whole = out.style->role == doc::Role::Rule || out.style->role == doc::Role::Figure;
    if (!out.whole && !out.cell && out.caption == Caption::None && out.style->role != doc::Role::Heading) {
        const std::string first = Copy(out.begin, std::min(out.end, out.begin + 4));
        const auto thing = [&](const doc::Piece& piece) { return !piece.copied; };
        if (const auto from = chunk.pieces.begin() + paragraph.pieceBegin, to = chunk.pieces.begin() + paragraph.pieceEnd; !out.empty && std::all_of(from, to, thing)) {
            // A picture below that text.
            const std::string source = from != to ? PieceSource(out, *from) : Copy(out.begin, std::min(out.end, out.begin + 64));
            if (source.compare(std::min(ui::markdown::ParseLinePrefix(source).markerEnd, source.size()), 2, "<!") == 0) return false;
            if (from == to && IsFence(source) && source.compare(3, 4, "math") != 0) return false;   // nor is what its place is not known of
        }
        const bool object = Plain(chunk.Text(paragraph)) == std::string_view(doc::kObject, doc::kObjectBytes);
        out.whole = (object && first.find_first_of("$!`\\[<") == 0 && (first[0] != '`' || IsFence(first)) && first.compare(0, 2, "[^") != 0 && first != "<!--") ||
                    (IsPicture(first) && std::all_of(chunk.pieces.begin() + paragraph.pieceBegin, chunk.pieces.begin() + paragraph.pieceEnd, [&](const doc::Piece& piece) {
                         return !piece.copied && piece.source == chunk.pieces[paragraph.pieceBegin].source;
                     }));
    }
    if (out.whole && out.end > out.begin && editor_.Buffer().At(out.end - 1) == '}') {
        const std::string tail = Copy(std::max(out.begin, out.end - std::min(out.end, kMaxLabel)), out.end);
        out.named = TinyPdf::Internal::LabelEnds(tail).kind != TinyPdf::Internal::Label::None;
    }
    if (out.item && !out.named && out.style->role != doc::Role::Rule && out.style->role != doc::Role::Figure) out.whole = false;   // text goes into the item
    if (map_->References() && !out.cell && !out.code && out.caption == Caption::None && out.style->role != doc::Role::Heading && out.style->role != doc::Role::Note) {
        std::string_view lead = out.prefix;
        for (size_t marker = 1; marker > 0 && !lead.empty(); lead.remove_prefix(marker)) marker = std::min(ui::markdown::ParseLinePrefix(lead).markerEnd, lead.size());
        out.led = !AllBlank(lead);
        out.followed = !AllBlank(Copy(out.end, LineEnd(out.end)));
        if (!out.followed && !out.named) out.followed = FormulaBeside(out, true);
        if (!out.led && !out.named) out.led = FormulaBeside(out, false);
    }
    const bool embed = obsidian_ && Copy(out.begin, std::min(out.end, out.begin + 3)) == "![[";
    out.styled = !out.code && !out.named && !embed && out.style->role != doc::Role::Heading;
    return true;
}

void PageEditor::Beside(const Paragraph& p, std::string& before, std::string& after) const {
    size_t begin = p.begin, end = p.end;
    Position at = p.at;
    for (Paragraph q = p; q.led && PreviousParagraph(at, at) && Find(at, q) && q.begin < begin;) begin = q.begin;
    at = p.at;
    for (Paragraph q = p; q.followed && NextParagraph(at, at) && Find(at, q) && q.end > end;) end = q.end;
    before = OneLine(Copy(begin, p.begin));
    after = OneLine(Copy(p.end, end));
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

// Whether the paragraph stands on a line below an item, or in one.
bool PageEditor::BelowItem(const Paragraph& p) const {
    if (ui::markdown::ParseLinePrefix(p.prefix).list) return false;
    const auto depth = [](const ui::markdown::LinePrefix& prefix) { return prefix.quoteEnd > 0; };
    const bool quote = depth(ui::markdown::ParseLinePrefix(p.prefix));
    size_t line = LineStart(p.begin);
    bool apart = false;
    for (int lines = 0; line > 0 && lines < 200; lines++) {
        line = LineStart(line - 1);
        const std::string text = Copy(line, std::min(LineEnd(line), line + ui::markdown::kLinePrefixBytes));
        const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(text);
        if (depth(prefix) != quote && !AllBlank(text)) return false;
        const std::string_view content = std::string_view(text).substr(prefix.quoteEnd);
        if (prefix.list || (content.substr(0, 2) == "[^" && content.find("]:") != std::string_view::npos)) return true;   // a note's text goes on as an item's does
        const bool blank = AllBlank(content);
        if (!blank && !Blank(text[prefix.quoteEnd])) apart = true;   // unless it goes on from an item's line
        if (blank && apart) return false;
    }
    return false;
}

// ---- moving ---------------------------------------------------------------------------------------------------

// The Markdown of the page's text between two places: from its first character's to its last one's, without
// the delimiters around it.
bool PageEditor::SourceBetween(const Position& from, const Position& to, size_t& begin, size_t& end) const {
    begin = map_->SourceOf(from);
    end = map_->SourceOf(to);
    if (begin == kNoSource || end == kNoSource) return false;
    const bool one = from.part == to.part && from.paragraph == to.paragraph;
    size_t a = 0, b = 0;
    if (map_->SourceRange(from, one ? to.at : map_->ParagraphOf(from).textEnd, a, b)) begin = a;
    if (map_->SourceRange(one ? from : ParagraphStart(to), to.at, a, b)) end = b;
    if (end < begin) end = begin;
    return true;
}

// Where a paragraph's own text begins: a task's box, a heading's number and a caption's before it are not to stand in.
uint32_t PageEditor::FirstAt(const Position& p) const {
    const doc::Paragraph& paragraph = map_->ParagraphOf(p);
    if (paragraph.pieceBegin < paragraph.pieceEnd) return map_->ChunkOf(p).pieces[paragraph.pieceBegin].begin;
    // Without text of its own all there is stands before that.
    const bool caption = map_->ChunkOf(p).Text(paragraph).find("\xC2\xA0") != std::string_view::npos;
    return paragraph.task || caption || (paragraph.sourced && paragraph.source == paragraph.sourceEnd) ? paragraph.textEnd : paragraph.textBegin;
}

void PageEditor::MoveTo(Position to, bool extend, float x) {
    if (!to.Valid()) return;
    to.at = std::max(to.at, FirstAt(to));
    size_t source = map_->SourceOf(to);
    if (source == kNoSource) return;
    Paragraph p;
    if (Find(to, p)) source = std::max(source, p.begin);
    caret_ = to;
    if (!extend || anchor_ == to) {
        anchor_ = to;
        anchorSource_ = source;
    } else if (anchor_.Valid()) {
        size_t begin = 0, end = 0;
        if (SourceBetween(std::min(anchor_, to), std::max(anchor_, to), begin, end)) {
            anchorSource_ = anchor_ < to ? begin : end;
            source = anchor_ < to ? end : begin;
        }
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

// The editor's own caret may stand in a marker, a fence or between blocks; on the page it is at the text
// next to that, and there an edit goes.
void PageEditor::Settle() {
    if (!Current() || editor_.HasSelection() || !caret_.Valid()) return;
    size_t begin = 0, end = 0;
    if (!map_->ParagraphRange(caret_, begin, end) || (editor_.Caret() >= begin && editor_.Caret() <= end)) return;
    if (GhostOf().at != kNoSource) return;   // on a line of its own, which the page is about to show
    const uint64_t moves = moves_;
    MoveTo(caret_, false, x_);
    moves_ = moves;
}

void PageEditor::Do(Event event, ui::Context* ctx) {
    Settle();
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
            if (map_->Sourced(at) && at.at >= FirstAt(at)) {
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
    if (obsidian_ && text.size() == 1 && (!Punctuation(text[0]) || text[0] == '-') && text[0] != ' ') {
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
        if (piece == "[" && after.find("![") != std::string::npos) return false;   // the engine looks for links before pictures
        if (piece == "!" && after.substr(0, 1) == "[") return false;   // it would be a picture
        if (text.back() == '\\' && after.substr(0, 1) == "@") return false;   // which keeps a reference from being one, and does not show
        if (!content && NamesCaption(head.substr(std::min(line, head.size())) + piece + lineAfter)) return false;
        if (beside && !IsCaption(lineBefore + lineAfter) && IsCaption(head.substr(std::min(line, head.size())) + piece + lineAfter)) return false;
        if (!block && IsRule(markers.substr(std::min(markers.find_first_not_of(" \t>"), markers.size())) + head.substr(std::min(line, head.size())) + piece + lineAfter)) return false;
        if (inCell_ && after.empty() && !piece.empty() && piece.back() == '\\') return false;
        if (atx && ClosesHeading(head + piece + after)) return false;
        if (!Holds(inCaption_, head + piece + after) || (MadePicture(head + piece + after, wanted) && !MadePicture(before + after, wanted))) return false;
        if (obsidian_ && text == "`" && piece == typed && (lineBefore + lineAfter).find("==") != std::string::npos) return false;   // Shown does not know that mark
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
    mark = std::min(line.find_first_not_of(" \t>"), line.size());
    return line.compare(mark, 3, "```") == 0 || line.compare(mark, 3, "~~~") == 0;
}

// The edits that make the marks around a block of code longer when a line of `content`, which is to be in it, would be read
// as its last one; how much longer.
size_t PageEditor::WidenFence(const Paragraph& p, std::string_view content, std::vector<Replacement>& edits) const {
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
    std::vector<Paragraph> lines(1, p);
    (void)WholeCode(lines);
    const size_t first = lines.front().lineStart;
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
    const size_t at = LineStart(p.begin);
    Apply({{at, 0, Copy(at, at + mark) + "\n"}}, at + mark);
    return true;
}

// Whether a picture or a formula is written beside the caret, which may be a block of its own: the page tells.
bool PageEditor::AtThing(size_t at) const {
    const std::string before = Copy(std::max(LineStart(at), at - std::min<size_t>(at, 2)), at), after = Copy(at, std::min(LineEnd(at), at + 4));
    return IsPicture(after) || after.compare(0, 2, "$$") == 0 || before == "$$" || (!before.empty() && before.back() == '}');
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
    if (obsidian_ && Current() && Find(caret_, here) && Copy(here.begin, std::min(here.end, here.begin + 3)) == "![[" && text.find_first_of("[]|") != std::string_view::npos) return;   // no name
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
                plainBegin_ = from;
                plainEnd_ = caret;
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
                    if (obsidian_) {
                        // Shown does not know that mark: beside it, but not within what it marks.
                        const std::string all = before + after;
                        size_t marks = 0;
                        for (size_t mark = all.find("=="); mark < place; mark = all.find("==", mark + 2)) marks++;
                        const bool beside = (place > 0 && all[place - 1] == '=') || (place < all.size() && all[place] == '=');
                        if (beside && (marks % 2 != 0 || (place > 0 && all.compare(place - 1, 2, "==") == 0))) return false;
                    }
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

// The look of a paragraph's text without styles; an alert's title is bold.
doc::CharStyle PageEditor::Base(const Paragraph& p) const {
    doc::CharStyle base = map_->Of().flow->styles->chars[p.style->mark];
    base.bold = base.bold || IsTitle(p);
    return base;
}

// How a piece of the page that is one thing is written; empty for text copied.
std::string PageEditor::PieceSource(const Paragraph& p, const doc::Piece& piece) const {
    size_t begin = 0, end = 0;
    return !piece.copied && map_->SourceRange({p.at.part, p.at.paragraph, piece.begin}, piece.end, begin, end) ? Copy(begin, end) : std::string();
}

// The text [from, to) of a paragraph in spans of one style, what is no text as it is written; `behind`: with what stands
// behind the last of it and shows nothing; `marks`: with those of styles where
// none show, in a heading or an alert's title.
std::vector<doc::InlineSpan> PageEditor::Spans(const Paragraph& p, uint32_t from, uint32_t to, bool behind, bool marks) const {
    std::vector<doc::InlineSpan> spans;
    const doc::Chunk& chunk = map_->ChunkOf(p.at);
    const doc::Paragraph& paragraph = map_->ParagraphOf(p.at);
    const doc::Styles& styles = *map_->Of().flow->styles;
    const doc::CharStyle base = Base(p);
    // The targets of links as they are written, which the page has only of those that lead somewhere: "[" and
    // "](target)" lie between the pieces of text.
    std::vector<std::string> links(paragraph.pieceEnd - paragraph.pieceBegin);
    std::vector<std::vector<doc::InlineSpan>> hidden(links.size() + 1);   // before each piece, and behind the last one
    int anchors = 0;
    size_t open = std::string::npos, last = p.begin;
    for (uint32_t k = 0; k <= links.size(); k++) {
        size_t begin = p.end, end = p.end;
        if (k < links.size()) {
            const doc::Piece& piece = chunk.pieces[paragraph.pieceBegin + k];
            if (!map_->SourceRange({p.at.part, p.at.paragraph, piece.begin}, piece.end, begin, end)) continue;
        }
        std::string gap = Copy(last, std::max(last, begin));
        last = end;
        if (marks) {
            doc::InlineSpan all;
            all.raw = true;
            all.text = gap;
            hidden[k] = std::vector<doc::InlineSpan>(AllBlank(gap) ? 0 : 1, all);
            continue;
        }
        hidden[k] = Hidden(gap, anchors);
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
    size_t thing = kNoSource;   // where the last reference or picture is written, whose other texts are the same one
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
            if (a == piece.begin) spans.insert(spans.end(), hidden[k - paragraph.pieceBegin].begin(), hidden[k - paragraph.pieceBegin].end());
            doc::InlineSpan span = like;
            const std::string_view text = chunk.Text(a, b);
            span.link = links[k - paragraph.pieceBegin];
            if (span.link.empty() && run.link != kNone && !marks) {
                // By a reference; an address that stands for itself links itself again.
                const doc::Link& link = chunk.links[run.link];
                const std::string_view target = chunk.Text(link.begin, link.end);
                // One within the document that is not written there is a reference's, which the engine made.
                if (target.substr(0, 1) != "#" && target != chunk.Text(run.begin, run.end) && target.find(chunk.Text(run.begin, run.end)) == std::string_view::npos) span.link = target;
            }
            size_t begin = 0, end = 0;
            const bool known = map_->SourceRange({p.at.part, p.at.paragraph, a}, b, begin, end);
            if (known && !piece.copied && end - begin > 1) {
                doc::InlineSpan whole;
                whole.raw = true;
                whole.text = Copy(begin, end);
                if (IsPicture(whole.text) || IsFormula(whole.text) || (map_->References() && IsReference(whole))) {
                    if (IsReference(whole)) whole.link = links[k - paragraph.pieceBegin];
                    if (begin != thing) spans.push_back(std::move(whole));
                    thing = begin;
                    continue;
                }
            }
            const bool line = !piece.copied && known && Copy(begin, end).find('\n') != std::string::npos;
            if (run.kind != doc::Run::Kind::Text || line) {
                span = doc::InlineSpan();
                span.raw = true;
                span.text = known ? Copy(begin, end) : std::string(" ");
                // The space behind a display formula, which the page leaves out.
                if (known && run.object != kNone && b == run.end && b < to && k + 1 < paragraph.pieceEnd) {
                    size_t next = 0, nextEnd = 0;
                    const doc::Piece& following = chunk.pieces[k + 1];
                    if (map_->SourceRange({p.at.part, p.at.paragraph, following.begin}, following.end, next, nextEnd) && next > end && AllBlank(Copy(end, next))) span.text += ' ';
                }
            } else {
                span.text = std::string(text);
                for (size_t ghost = span.text.find(kGhost); ghost != std::string::npos; ghost = span.text.find(kGhost)) span.text.erase(ghost, kGhost.size());
                if (span.text.empty()) continue;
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
    if (behind && to == paragraph.textEnd) spans.insert(spans.end(), hidden.back().begin(), hidden.back().end());
    return spans;
}

std::string PageEditor::Written(const std::vector<doc::InlineSpan>& spans, Caption caption, doc::InlinePlace place, bool part) const {
    std::string text = doc::InlineMarkdown(map_->References() || part || std::any_of(spans.begin(), spans.end(), ShowsPicture) ? Placed(spans, caption, place, part) : spans, place, obsidian_);
    if (place == doc::InlinePlace::Heading && ClosesHeading(text)) text.insert(text.find_last_of('#'), 1, '\\');   // no marks of its line's end
    return text;
}

std::string PageEditor::Written(const std::vector<doc::InlineSpan>& spans, const Paragraph& p) const {
    std::string text = Written(spans, p.caption, p.Place(), p.led || p.followed);
    return p.Place() == doc::InlinePlace::Line ? NoCaption(std::move(text), p) : text;
}

// A paragraph's text kept from being a caption.
std::string PageEditor::NoCaption(std::string text, const Paragraph& p) const {
    if (NamesCaption(text)) text.replace(text.rfind('}'), 1, kBrace);
    if (IsCaption(text) && BesideCode(p)) text.replace(text.find(':'), 1, Backslashed(':'));
    return text;
}

// Where in `text`, a paragraph's Markdown that begins with what shows as `shown`, text goes that is to look as that ends.
size_t PageEditor::Behind(const std::string& shown, std::string_view text, const Paragraph& p) const {
    const size_t caret = BehindLetters(text, Letters(shown).size(), p.Place(), p.item);
    if (shown.empty() || !Blank(shown.back())) return caret;
    // Behind the space too, which stands outside the delimiters.
    const size_t blank = text.find(' ', caret);
    return blank != std::string_view::npos && text.find_first_not_of("*_~`</>umarksp", caret) >= blank ? blank + 1 : caret;
}

// What `spans` show.
std::string PageEditor::Shown(const std::vector<doc::InlineSpan>& spans, doc::InlinePlace place) const {
    std::string text;
    for (const doc::InlineSpan& span : spans) text += span.raw ? Shown(AsRead(span.text), place) : span.text;
    return text;
}

// `before` and `after` as a paragraph's content; `caret` gets the place between them where text goes that is
// to look as what is before it.
std::string PageEditor::Written(std::vector<doc::InlineSpan> before, const std::vector<doc::InlineSpan>& after, const Paragraph& p, size_t& caret) const {
    const std::string shown = Shown(before, p.Place());
    before.insert(before.end(), after.begin(), after.end());
    const std::string text = Written(before, p);
    caret = Behind(shown, text, p);
    return text;
}

// `spans` as a paragraph begins with them: without what would show nothing at the start of its first line.
std::vector<doc::InlineSpan> PageEditor::Begun(std::vector<doc::InlineSpan> spans, const Paragraph& p) {
    if (p.cell || p.caption != Caption::None) return spans;
    const auto comment = [](const doc::InlineSpan& span) { return span.raw && span.text.compare(0, 4, "<!--") == 0; };
    const auto end = [](const doc::InlineSpan& span) { return AllBlank(span.text) || (span.raw && (span.text == "<br>" || AllBlank(OneLine(span.text)))); };   // of a line
    const auto shown = std::find_if(spans.begin(), spans.end(), [&](const doc::InlineSpan& span) { return !comment(span) && !end(span); });
    spans.erase(std::remove_if(spans.begin(), shown, end), shown);
    return spans;
}

// Whether a paragraph's text can be written anew up to `at`, or from there on, and the rest stay as it is written: within
// plain text, at a space that stays (`before`: the one before it).
bool PageEditor::Seam(const Paragraph& p, uint32_t at, bool before) const {
    const doc::Chunk& chunk = map_->ChunkOf(p.at);
    if (chunk.text[at] == ' ' ? before : !before) return false;
    if (chunk.text[at - 1] == ' ' ? !before : before) return false;
    const doc::Paragraph& paragraph = map_->ParagraphOf(p.at);
    const auto holds = [at](const auto& stretch) { return stretch.begin < at && at < stretch.end; };
    const auto run = std::find_if(chunk.runs.begin() + paragraph.runBegin, chunk.runs.begin() + paragraph.runEnd, holds);
    const auto piece = std::find_if(chunk.pieces.begin() + paragraph.pieceBegin, chunk.pieces.begin() + paragraph.pieceEnd, holds);
    if (run == chunk.runs.begin() + paragraph.runEnd || piece == chunk.pieces.begin() + paragraph.pieceEnd || !piece->copied || run->link != kNone) return false;
    const std::vector<doc::CharStyle>& styles = map_->Of().flow->styles->chars;
    const doc::CharStyle &look = styles[run->style], base = Base(p);
    return look.bold == base.bold && look.italic == base.italic && !look.strike && !look.underline && !look.code && !look.mark && look.script == 0;
}

// Whether the rest of the sentence a paragraph is a piece of shows around `content` as it did: it is read as one.
bool PageEditor::InSentence(const Paragraph& p, const std::string& content) const {
    std::string lead, rest;
    Beside(p, lead, rest);
    const auto shown = [&](const std::string& before, std::string_view piece, const std::string& after) { return Letters(Shown(before + OneLine(piece) + after, p.Place())); };
    const std::string had = Copy(p.begin, p.end), was = shown({}, had, {});
    std::string sentence = shown(lead, had, rest);
    const size_t at = shown(lead, {}, {}).size();
    if (at > sentence.size() || sentence.compare(at, was.size(), was) != 0) return true;   // read otherwise already
    return shown(lead, content, rest) == sentence.replace(at, was.size(), shown({}, content, {}));
}

// Whether a line of a paragraph's content is empty, or has nothing but a picture, which would be a paragraph of its own.
bool PageEditor::Parts(std::string_view content) {
    if (content.find('\n') == std::string_view::npos) return false;
    for (size_t at = 0; at <= content.size();) {
        const size_t end = std::min(content.find('\n', at), content.size());
        size_t from = std::min(content.find_first_not_of(" \t>", at), end);
        if (from < end) {
            std::string words;
            TinyPdf::Internal::ImageSource picture;
            const std::string_view line = content.substr(0, end);
            const size_t open = line[from] == '[' ? from + 1 : from;
            size_t stop = line.compare(open, 2, "![") == 0 ? TinyPdf::Internal::ParseImageAt(line, open, words, picture) : 0;
            if (stop != 0 && open != from) stop = line.compare(stop, 2, "](") == 0 ? line.find(')', stop) + 1 : 0;
            if (stop != 0) from = std::min(line.find_first_not_of(" \t", stop), end);
        }
        if (from == end) return true;
        at = end + 1;
    }
    return false;
}

// What stands before an item's text on its line, but for the quotes and blanks before that.
std::string PageEditor::Marker(const Paragraph& p) { return p.prefix.substr(std::min(p.prefix.find_first_not_of(" \t>"), p.prefix.size())); }

// Whether `content` as a paragraph's says `wanted`, and stays that paragraph's.
bool PageEditor::Says(const Paragraph& p, const std::string& content, const std::string& wanted) const {
    if (Reading(p, content) != wanted || !Holds(p.caption, content)) return false;
    if (Linked(p) ? content.find("](") != std::string::npos : MadePicture(content, wanted) && !MadePicture(Copy(p.begin, p.end), TextOf(p, p.at.at, p.textEnd))) return false;
    if (obsidian_ && Copy(LineStart(p.begin), LineEnd(p.end)).find("==") != std::string::npos && content.find('`') != std::string::npos) {
        // Shown does not know that mark, which ends in code or begins again.
        const std::string had = Copy(p.begin, p.end);
        if (std::count(content.begin(), content.end(), '`') != std::count(had.begin(), had.end(), '`')) return false;
    }
    if (p.cell && Ambiguous(content) && !Ambiguous(Copy(p.begin, p.end))) return false;
    if (p.cell || p.caption != Caption::None) return true;
    if ((p.led || p.followed) && !InSentence(p, content)) return false;
    if (p.style->role == doc::Role::Heading) return p.prefix.find('#') == std::string::npos ? !StartsBlock(content) : !ClosesHeading(content) && NameOf(content) == std::string::npos;
    if (wanted.empty()) return true;   // a comment may be left
    if (content.compare(std::min(content.find_first_not_of(' '), content.size()), 4, "<!--") == 0 && content.find('\n') != std::string::npos && Copy(p.begin, std::min(p.begin + 4, p.end)) != "<!--") return false;   // which has its line for itself
    if (p.item && IsRule(Marker(p) + content)) return false;
    if ((LoneDash(content) && BelowItem(p)) || ((p.followed || LineEnd(p.end) > p.end) && NoLastMark(content) != content)) return false;
    if (Parts(content) && !Parts(Copy(p.begin, p.end))) return false;
    const std::string had = OneLine(Copy(p.begin, p.end));
    return !Blocks(p, content) || (StartsBlock(had) && had[0] == content[0] && content.find('\n') == std::string::npos) || (IsCaption(had) && IsCaption(content));
}

// A paragraph with `with` in place of [from, to) of its text, written anew around it as little as says it, so that the rest
// stays as it was written with all that shows nothing; false when no way to write it is found.
bool PageEditor::Rewritten(const Paragraph& p, uint32_t from, uint32_t to, const std::vector<doc::InlineSpan>& with, Rewrite& out) const {
    const uint32_t start = p.empty ? p.textEnd : p.at.at;
    from = std::max(from, start);
    to = std::max(to, from);
    // The marks of styles that do not show stay, or go where nothing else says it.
    if (p.style->role == doc::Role::Heading || IsTitle(p)) return Rewritten(p, from, to, with, true, out) || Rewritten(p, from, to, with, false, out);
    return Rewritten(p, from, to, with, false, out);
}

bool PageEditor::Rewritten(const Paragraph& p, uint32_t from, uint32_t to, const std::vector<doc::InlineSpan>& with, bool marks, Rewrite& out) const {
    const uint32_t start = p.empty ? p.textEnd : p.at.at;
    const std::string before = TextOf(p, start, from), put = Shown(with, p.Place()), wanted = Plain(before + put + TextOf(p, to, p.textEnd));
    const auto source = [&](uint32_t at) {
        size_t begin = 0, end = 0;
        map_->SourceRange({p.at.part, p.at.paragraph, at}, at + 1, begin, end);
        return begin;
    };
    uint32_t left = from, right = to;
    bool whole = false, line = false;   // all of it, and on one line
    for (int turn = 0; !line; turn++) {
        line = whole;
        if (turn < 3) {
            // A word further on each side.
            left -= left > start ? 1 : 0;
            right += right < p.textEnd ? 1 : 0;
            while (left > start && !Seam(p, left, true)) left--;
            while (right < p.textEnd && !Seam(p, right, false)) right++;
        } else {
            left = start;
            right = p.textEnd;
        }
        whole = left == start && right == p.textEnd;
        out.begin = left == start ? p.begin : source(left);
        out.end = right == p.textEnd ? p.end : source(right);
        std::vector<doc::InlineSpan> spans = Spans(p, left, from, false, marks), after = Spans(p, to, right, true, marks);
        // Comments that begin the paragraph stay in front.
        const auto first = std::find_if(after.begin(), after.end(), [&](const doc::InlineSpan& span) { return from != start || to != from || !span.raw || span.text.compare(0, 4, "<!--") != 0; });
        spans.insert(spans.end(), after.begin(), first);
        spans.insert(spans.end(), with.begin(), with.end());
        spans.insert(spans.end(), first, after.end());
        if (line) spans = OnOneLine(std::move(spans));
        const std::vector<doc::InlineSpan> begun = left == start ? Begun(spans, p) : spans;
        const std::string head = Copy(p.begin, out.begin), tail = Copy(out.end, p.end);
        for (const bool part : {false, true}) {
            out.text = Written(begun, p.caption, p.Place(), part || p.led || p.followed);
            const std::string content = head + out.text + tail;
            // What would begin a block is text.
            if (out.begin == p.begin && !p.cell && p.caption == Caption::None && p.prefix.find('#') == std::string::npos) {
                std::string text = NoCaption(AsText(content, false), p);
                if (p.item && IsRule(Marker(p) + text)) text.insert(0, 1, '\\');
                if ((LoneDash(text) && BelowItem(p)) || p.followed || LineEnd(p.end) > p.end) text = NoLastMark(std::move(text));
                if (text.size() >= tail.size() && text.compare(text.size() - tail.size(), tail.size(), tail) == 0) out.text = text.substr(0, text.size() - tail.size());
            }
            // From the paragraph's begin, as the stretch may lie within bold text.
            const std::string all = head + out.text + tail;
            out.first = before.empty() ? out.begin : p.begin + Behind(before, all, p);
            const bool thing = to == p.textEnd && !with.empty() && with.back().raw && (IsPicture(with.back().text) || IsFormula(with.back().text));
            out.last = put.empty() ? out.first : thing ? p.begin + all.size() : p.begin + Behind(before + put, all, p);
            if (Says(p, all, wanted)) return KeepsComments(p, from, to, out);
        }
    }
    // What the page has is not all known here, as a link by a reference: it is written as well as it can be.
    const std::string had = Copy(p.begin, p.end);
    return !marks && Holds(p.caption, out.text) && KeepsComments(p, from, to, out) && Reading(p, had) != Plain(TextOf(p, start, p.textEnd));
}

// Whether the comments outside of [from, to) are still there: where the page has something else than what is read here they
// may not be known.
bool PageEditor::KeepsComments(const Paragraph& p, uint32_t from, uint32_t to, const Rewrite& out) const {
    const std::string had = Copy(out.begin, out.end);
    for (size_t at = had.find("<!--"); at != std::string::npos; at = had.find("<!--", at + 1)) {
        const size_t end = had.find("-->", at);
        if (end == std::string::npos) break;
        const bool goes = out.begin + at >= map_->SourceOf({p.at.part, p.at.paragraph, from}) && out.begin + at < map_->SourceOf({p.at.part, p.at.paragraph, to});
        if (!goes && out.text.find(had.substr(at, end - at)) == std::string::npos) return false;
    }
    return true;
}

// ---- Enter -----------------------------------------------------------------------------------------------------------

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
    const std::string markers = Marker(p);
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
            if (!first.empty()) stop = from;
            if (!last.empty()) start = from;
            const std::string head = OneLine(Copy(p.begin, stop)) + first, tail = last + OneLine(Copy(start, p.end));
            if (heading && p.prefix.find('#') != std::string::npos && ClosesHeading(head)) continue;
            if (between == "<br>" && Plain(Shown(head + between + tail, p.Place())) != Plain(wantedHead + " " + wantedTail)) continue;
            if (!Balanced(head) || Plain(Shown(head, p.Place())) != wantedHead || Plain(Shown(tail, tailPlace)) != wantedTail) continue;
            if (!p.cell && ((!last.empty() && HasDash(Copy(start, p.end))) || (!block && starts(head)) || (soft && StartsBlock(tail, true)) || (LineEnd(p.end) > p.end && NoLastMark(Copy(start, p.end)) != Copy(start, p.end)) || ((p.led || !head.empty()) && last.empty() && (StartsBlock(tail) || Blocks(p, Copy(start, p.end)))) || (first.empty() && turns(Copy(p.begin, stop))))) break;
            const std::string text = first + between + last;
            edits.insert(edits.begin(), {stop, start - stop, text});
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
    }
    const size_t caret = p.begin + head.size() + between.size() + last.size();
    edits.insert(edits.begin(), {p.begin, p.end - p.begin, head + between + tail});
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
            return;
        }
        if (OpenCode()) return;
        const size_t at = std::clamp(editor_.Caret(), p.begin, p.end);
        PutCode(p, at, at, "\n" + CodeInside(p));
        return;
    }
    const std::string continuation = Continuation(p.prefix);
    const bool heading = p.style->role == doc::Role::Heading;
    if (soft && !p.named) {   // a figure or formula with a name stays alone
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

// ---- erasing -----------------------------------------------------------------------------------------------------------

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
        Apply({{from, to - from, ""}}, second.begin - (to - from));
        return;
    }
    if (second.style->role == doc::Role::Rule) {
        const size_t from = second.lineStart, to = std::min(LineEnd(second.end) + 1, editor_.Buffer().Size());
        Apply({{from, to - from, ""}}, first.end);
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
    const std::string next = (second.end == line || (tail.compare(0, 4, "<!--") == 0 && AllBlank(Copy(second.end, line)))) && line < editor_.Buffer().Size() && second.style->role != doc::Role::Heading ? Copy(line + 1, LineEnd(line + 1)) : std::string();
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
    if (!first.code && (marks || (Blocks(first, head + tail) && !Blocks(first, head)) || Reading(first, lead + head + tail + rest) != Plain(Shown(lead + AsRead(head), first.Place()) + Shown(AsRead(tail) + rest, second.Place())))) {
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
        // One deeper than the first is as deep then.
        const ui::markdown::LinePrefix over = ui::markdown::ParseLinePrefix(a.prefix), under = ui::markdown::ParseLinePrefix(b.prefix);
        std::string prefix = b.prefix;
        if (under.list && under.quoteEnd == over.quoteEnd && under.indent > over.indent) prefix.erase(under.quoteEnd, under.indent - over.indent);
        if (to.at <= FirstAt(to)) {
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
            made.push_back(std::move(edit));
        }
        Apply(std::move(made), static_cast<size_t>(static_cast<std::ptrdiff_t>(caret + into) + shift));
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

// ---- clipboard ---------------------------------------------------------------------------------------------------------

void PageEditor::CopySelection(ui::Context& ctx) {
    Position begin, end;
    if (!Selection(begin, end)) return;
    std::string text;
    copiedSpans_.clear();
    Position at = begin;
    bool first = true, cell = false, table = false;
    for (;;) {
        const doc::Chunk& chunk = map_->ChunkOf(at);
        const doc::Paragraph& paragraph = map_->ParagraphOf(at);
        const bool last = at.part == end.part && at.paragraph == end.paragraph;
        Paragraph p;
        const bool kept = TakesPicture(at, end);   // a cut leaves it too
        const bool found = !kept && Find(at, p), inCell = found && p.cell;
        if (!first) text += cell && inCell ? '\t' : '\n';
        // Text without a place, of HTML, may go; what the engine made of names, a no-break space in it, may not.
        const std::string shown(map_->ChunkOf(at).Text(at.at, last ? end.at : paragraph.textEnd));
        if (found || (!kept && !shown.empty() && shown.find("\xC2\xA0") == std::string::npos)) {
            if (!copiedSpans_.empty()) {
                doc::InlineSpan between;
                between.text = cell && inCell ? " " : "<br>";
                between.raw = !(cell && inCell);
                copiedSpans_.push_back(std::move(between));
            }
            std::vector<doc::InlineSpan> spans(1);
            if (!found) spans[0].text = shown;
            else if (p.code) spans[0].text = TextOf(p, at.at, last ? end.at : p.textEnd);
            else spans = Spans(p, at.at, last ? end.at : p.textEnd);
            copiedSpans_.insert(copiedSpans_.end(), std::make_move_iterator(spans.begin()), std::make_move_iterator(spans.end()));
        }
        first = false;
        cell = inCell;
        table = table || inCell;
        text += chunk.Text(at.at, last ? end.at : paragraph.textEnd);
        const Position next = last ? at : map_->Next({at.part, at.paragraph, paragraph.textEnd});
        if (last || end < next || next.paragraph == at.paragraph) break;
        at = next;
    }
    // Objects and ghosts are no text elsewhere.
    for (const std::string_view gone : {std::string_view(doc::kObject, doc::kObjectBytes), kGhost}) {
        for (size_t i = text.find(gone); i != std::string::npos; i = text.find(gone, i)) text.erase(i, gone.size());
    }

    // For a paste on the page: the text in its styles, without what the document does not have, and paragraphs as
    // Markdown, the first with its marker when all of it is taken.
    copiedMarkdown_.clear();
    copiedCode_ = false;
    Paragraph a, b;
    if (Find(begin, a) && Find(end, b)) {
        const bool one = begin.part == end.part && begin.paragraph == end.paragraph;
        copiedCode_ = a.code && b.code;
        const bool captions = a.caption != Caption::None || b.caption != Caption::None;
        if (!one && !copiedCode_ && !(table && (a.cell || b.cell)) && !a.code && !b.code && !captions) {
            const std::string head = begin.at == a.at.at ? a.prefix.substr(ui::markdown::ParseLinePrefix(a.prefix).quoteEnd) + Copy(a.begin, a.end)
                                                         : Written(Spans(a, begin.at, a.textEnd), a);
            const std::string tail = end.at == b.textEnd ? Copy(b.begin, b.end) : Written(Spans(b, b.at.at, end.at), b);
            copiedMarkdown_ = head + Copy(a.end, std::max(a.end, b.begin)) + tail;
        }
    }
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
    bool refused = false;
    if (editor_.HasSelection() && EraseSelection(refused)) {
        Again(std::move(text), Event::Kind::Paste);
        return;
    }
    Paragraph p;
    if (refused || !Find(caret_, p)) return;
    if (p.named) {
        TypeBeside(p, {});
        Again(std::move(text), Event::Kind::Paste);
        return;
    }
    if (OpenCode()) {
        Again(std::move(text), Event::Kind::Paste);
        return;
    }
    const bool own = !copied_.empty() && text == copied_;
    text = ui::NormalizeEditorText(text);
    if (!p.code) std::replace(text.begin(), text.end(), '\t', ' ');   // Markdown has no use for one within text
    if (own && p.code) {
        // References as they are written, and no caption's number.
        text.clear();
        for (const doc::InlineSpan& span : copiedSpans_) {
            if (!span.raw || IsReference(span)) text += span.text;
            else if (span.text == "<br>") text += '\n';
            else if (span.text.find('\n') != std::string::npos && AllBlank(OneLine(span.text))) text += ' ';
        }
    }
    const size_t at = editor_.Caret();
    const auto lines = [&](const std::string& between) {
        std::string out;
        for (const char c : text) {
            if (c == '\n') out += between;
            else out += c;
        }
        return out;
    };
    if (p.code) {
        const std::string pasted = lines("\n" + CodeInside(p));
        PutCode(p, at, at, pasted);
        return;
    }
    if (own && !copiedCode_ && (copiedMarkdown_.empty() || p.cell || p.caption != Caption::None)) {
        if (!copiedSpans_.empty()) PasteSpans(p, copiedSpans_);
        return;
    }
    if (p.caption != Caption::None || p.style->role == doc::Role::Note || (inCode_ && text.find('\n') == std::string::npos)) {
        // As it is: within a word of code it is code, in a caption one line.
        std::replace(text.begin(), text.end(), '\n', ' ');
        std::vector<doc::InlineSpan> plain(1);
        plain[0].text = std::move(text);
        PasteSpans(p, std::move(plain));
        return;
    }
    if (p.cell) text = lines("<br>");   // a cell has one line
    if (own && copiedCode_) {
        if (text.find('\n') == std::string::npos) {
            std::vector<doc::InlineSpan> code(1);
            code[0].text = text;
            code[0].code = true;
            PasteSpans(p, code);
            return;
        }
        text = "```\n" + text + "\n```";
    } else if (own && !copiedMarkdown_.empty()) {
        text = copiedMarkdown_;
    } else if (text.find('\n') != std::string::npos) {
        text = Paragraphs(text);
    }
    if (text.find('\n') != std::string::npos) {
        PasteBlocks(p, text);
    } else if (p.empty && !p.cell) {
        Apply({{at, 0, text}}, at + text.size());
    } else {
        // Markdown, to be read as such here.
        std::vector<doc::InlineSpan> markdown(1);
        markdown[0].text = std::move(text);
        markdown[0].raw = true;
        PasteSpans(p, std::move(markdown));
    }
}

// Text in its styles at the caret: as it is where that shows it, else with the paragraph written anew.
void PageEditor::PasteSpans(const Paragraph& p, std::vector<doc::InlineSpan> copied) {
    const size_t at = std::clamp(editor_.Caret(), p.begin, p.end);
    if (inCode_) {
        for (doc::InlineSpan& span : copied) span.code = !span.raw;
    }
    if (Linked(p)) {
        for (doc::InlineSpan& span : copied) span.link.clear();
    }
    if (p.Place() != doc::InlinePlace::Line) copied = OnOneLine(std::move(copied));
    if (!p.empty || copied.size() > 1) {
        // Among text a picture or formula is no figure or equation, and has no name.
        for (doc::InlineSpan& span : copied) {
            const TinyPdf::Internal::Label label = span.raw && !IsReference(span) ? TinyPdf::Internal::LabelEnds(span.text) : TinyPdf::Internal::Label();
            if (label.kind != TinyPdf::Internal::Label::None) span.text = TrimmedEnd(span.text.substr(0, label.begin));
        }
    }
    const doc::InlinePlace within = p.cell || p.style->role == doc::Role::Heading ? p.Place() : doc::InlinePlace::Within;
    const std::string pasted = Written(copied, p.caption, within, p.led || p.followed);
    const std::string before = OneLine(Copy(p.begin, at)), after = OneLine(Copy(at, p.end));
    // The page shows one of two spaces side by side.
    const auto space = [](bool there) { return there ? " " : ""; };
    const std::string wanted = Plain(TextOf(p, p.at.at, caret_.at) + space(!before.empty() && Blank(before.back())) + Shown(pasted, p.Place()) + space(!after.empty() && Blank(after[0])) + TextOf(p, caret_.at, p.textEnd));
    if (!pasted.empty() && !p.empty && !inCode_ && !StartsBlock(before + pasted + after) && Says(p, before + pasted + after, wanted)) {
        Apply({{at, 0, pasted}}, at + pasted.size());
        return;
    }
    Rewrite anew;
    if (Rewritten(p, caret_.at, caret_.at, copied, anew)) Put(anew, anew.last);
}

// Lines of a text from elsewhere as paragraphs: without a blank line in it, each line is one, but for those
// of a list, a quote, a table or a code block, which go together.
std::string PageEditor::Paragraphs(std::string_view text) {
    std::vector<std::string_view> lines;
    for (size_t at = 0; at <= text.size();) {
        const size_t stop = std::min(text.find('\n', at), text.size());
        lines.push_back(text.substr(at, stop - at));
        at = stop + 1;
    }
    while (!lines.empty() && AllBlank(lines.back())) lines.pop_back();
    while (!lines.empty() && AllBlank(lines.front())) lines.erase(lines.begin());
    if (std::any_of(lines.begin(), lines.end(), AllBlank)) {
        std::string out;
        for (const std::string_view line : lines) {
            if (!out.empty()) out += '\n';
            out += line;
        }
        return out;
    }
    std::string out;
    bool fence = false;
    for (size_t i = 0; i < lines.size(); i++) {
        const std::string_view line = lines[i];
        const size_t mark = line.find_first_not_of(" \t");
        const bool fenced = line.compare(mark, 3, "```") == 0 || line.compare(mark, 3, "~~~") == 0;
        if (i > 0) {
            const ui::markdown::LinePrefix here = ui::markdown::ParseLinePrefix(line), above = ui::markdown::ParseLinePrefix(lines[i - 1]);
            const auto bar = [](std::string_view s) { return s.find('|') != std::string_view::npos; };
            const bool together = fence || (here.quote && above.quote) || (here.list && (above.list || Blank(lines[i - 1][0]))) ||
                                  (Blank(line[0]) && (above.list || Blank(lines[i - 1][0]))) || (bar(line) && bar(lines[i - 1]));
            out += together ? "\n" : "\n\n";
        }
        out += line;
        if (fenced) fence = !fence;
    }
    return out;
}

// Markdown of several lines at the caret: the first paragraph's text joins what is before the caret, what is
// after it joins the last one; other blocks stand by themselves, in the container the caret is in.
void PageEditor::PasteBlocks(const Paragraph& p, std::string_view text) {
    std::vector<std::string_view> lines;
    for (size_t at = 0; at <= text.size();) {
        const size_t stop = std::min(text.find('\n', at), text.size());
        lines.push_back(text.substr(at, stop - at));
        at = stop + 1;
    }
    while (!lines.empty() && AllBlank(lines.back())) lines.pop_back();
    while (!lines.empty() && AllBlank(lines.front())) lines.erase(lines.begin());
    if (lines.empty()) return;
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(p.prefix);
    const std::string container = Continuation(p.prefix), blank = "\n" + TrimmedEnd(container) + "\n";
    const bool atStart = caret_.at <= FirstAt(caret_), atEnd = caret_.at == p.textEnd, heading = p.style->role == doc::Role::Heading;
    bool fence = false;
    for (const std::string_view line : lines) {
        const size_t mark = line.find_first_not_of(" \t");
        if (mark != std::string_view::npos && (line.compare(mark, 3, "```") == 0 || line.compare(mark, 3, "~~~") == 0)) fence = !fence;
    }
    // A table's rows are no text to go on with.
    const auto rows = [&](size_t from) {
        const auto row = [](std::string_view line) { return line.find('|') != std::string_view::npos; };
        const bool ruled = from + 1 < lines.size() && row(lines[from]) && row(lines[from + 1]) && lines[from + 1].find_first_not_of("|-: \t") == std::string_view::npos;
        return ruled && std::all_of(lines.begin() + static_cast<std::ptrdiff_t>(from), lines.end(), row);
    };
    bool table = false;
    for (size_t i = 0; i < lines.size() && !table; i++) table = rows(i);
    const bool block = StartsBlock(lines.front()) || (lines.size() > 1 && lines.front().find('|') != std::string_view::npos && lines[1].find_first_not_of("|-: \t") == std::string_view::npos);
    // The last line takes the text after it when it ends in text of its own.
    const std::string_view last = lines.back();
    const ui::markdown::LinePrefix lastPrefix = ui::markdown::ParseLinePrefix(last);
    const std::string_view lastText = last.substr(lastPrefix.markerEnd);
    const bool marked = lastPrefix.list || lastPrefix.quote || StartsBlock(lastText);
    const bool open = !fence && !table && (lastPrefix.list || lastPrefix.quote || !StartsBlock(lastText) || lastText[0] == '#');

    const auto joined = [&](const std::string& lead) {
        std::string all;
        for (size_t i = 0; i < lines.size(); i++) {
            if (i > 0) all += '\n';
            all += AllBlank(lines[i]) ? TrimmedEnd(lead) : lead + std::string(lines[i]);
        }
        return all;
    };
    if (atStart && !p.empty && !p.led && (block || marked || !p.item)) {
        // Above the paragraph, which goes on behind the last line of text, in that one's block if it has one.
        const std::string content = AsRead(Copy(p.begin, p.end));
        const bool joins = open && lines.size() > 1 && !(marked && (heading || (prefix.list && Continuation(p.prefix).size() != Continuation(last.substr(0, lastPrefix.markerEnd)).size()))) &&
                           Plain(Shown(std::string(lastText) + content, p.Place())) == Plain(Shown(lastText, p.Place()) + Shown(content, p.Place()));
        // A last line that is an item takes the place of the paragraph's own marker: as deep in the text as that is here.
        const size_t deep = joins && lastPrefix.list ? std::min(prefix.indent, lastPrefix.indent) : 0;
        const std::string lead = prefix.list ? p.prefix.substr(0, prefix.quoteEnd) + std::string(prefix.indent - deep, ' ') : container;
        std::string above;
        size_t caret = 0;
        if (joins) {
            const std::string end(lines.back());
            lines.pop_back();
            above = joined(lead) + "\n" + (marked ? lead : p.prefix) + end;
            caret = above.size();
        } else {
            above = joined(lead) + "\n" + TrimmedEnd(lead) + "\n" + p.prefix;
            caret = above.size();
        }
        const std::string before = p.lineStart > 0 ? Copy(LineStart(p.lineStart - 1), p.lineStart - 1) : std::string();
        if (!AllBlank(OneLine("\n" + before)) && !(prefix.list && ui::markdown::ParseLinePrefix(before).list)) {
            above.insert(0, TrimmedEnd(lead) + "\n");
            caret += TrimmedEnd(lead).size() + 1;
        }
        Apply({{p.lineStart, p.begin - p.lineStart, above}}, p.lineStart + caret);
        return;
    }

    std::string between, head, tail;   // the text that joins what is before the caret and behind it
    std::string_view first = lines.front();
    if (p.empty) {
        // In an item or a heading there is a marker already.
        const ui::markdown::LinePrefix own = ui::markdown::ParseLinePrefix(first);
        if (prefix.list && own.list) first.remove_prefix(own.markerEnd);
        between += (heading || p.led) && block ? blank + container + std::string(first) : std::string(first);
    } else if (block) {
        between += blank + container + std::string(first);
    } else {
        head = first;
    }
    std::vector<Replacement> edits;
    if (heading) between.insert(block ? 0 : between.size(), HeadingEnd(p, edits));
    for (size_t i = 1; i < lines.size(); i++) {
        between += '\n';
        if (i + 1 == lines.size() && open && !atEnd) {
            between += container + std::string(last.substr(0, last.size() - lastText.size()));
            tail = lastText;
        } else {
            between += AllBlank(lines[i]) ? TrimmedEnd(container) : container + std::string(lines[i]);
        }
    }
    if (((!atEnd && !p.empty) || p.followed) && !open) between += blank + container;
    if (const size_t blanks = Copy(p.end, LineEnd(p.end)).find_first_not_of(' '); p.followed && !open && blanks != std::string::npos) edits.push_back({p.end, blanks, ""});
    const size_t line = LineEnd(p.end);
    const std::string below = line < editor_.Buffer().Size() ? Copy(line + 1, LineEnd(line + 1)) : std::string();
    if ((atEnd || p.empty) && !AllBlank(below) && (!open || !StartsBlock(below))) between += "\n" + TrimmedEnd(container);
    if (lastPrefix.list && !p.item) KeepDash(LineEnd(EndOf(p)), false, edits);
    SplitAt(p, between, std::move(edits), head, tail);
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
        Paragraph p;
        if (!Current() || !Find(caret_, p) || p.styled) pending_[static_cast<int>(style)] = !pending_[static_cast<int>(style)];
        return;
    }
    // The selected parts of the paragraphs, without the spaces at their ends.
    struct Part {
        Paragraph p;
        uint32_t from, to;
        bool first, last;   // of the selection
    };
    std::vector<Part> parts;
    for (Position at = begin;;) {
        Paragraph p;
        const bool last = at.part == end.part && at.paragraph == end.paragraph;
        if (Find(at, p) && p.styled) {
            const std::string& text = map_->ChunkOf(at).text;
            uint32_t from = at.at, to = last ? end.at : p.textEnd;
            while (from < to && (text[from] == ' ' || text[from] == '\n')) from++;
            while (to > from && (text[to - 1] == ' ' || text[to - 1] == '\n')) to--;
            if (from < to) parts.push_back({p, from, to, parts.empty(), false});
        }
        Position next;
        if (last || !NextParagraph(at, next) || end < next) break;
        at = next;
    }
    if (parts.empty()) return;
    parts.back().last = true;
    // As they are written: a caption stands below its table there.
    std::sort(parts.begin(), parts.end(), [](const Part& a, const Part& b) { return a.p.begin < b.p.begin; });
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
    for (const Part& part : parts) {
        size_t from = 0, to = 0;
        if (!map_->SourceRange({part.p.at.part, part.p.at.paragraph, part.from}, part.to, from, to)) continue;
        const std::string head = Copy(part.p.begin, from), middle = Copy(from, to), tail = Copy(to, part.p.end);
        const std::string shown = Reading(part.p, head + middle + tail);
        const std::string open = Delimiter(style, false), close = Delimiter(style, true);
        std::vector<Replacement> made;
        size_t first = 0, last = 0;   // the text's new place
        // Around it, when it has no styles of its own there; off again when the delimiters lie around it.
        if (obsidian_ && head.size() >= 2 && head.compare(head.size() - 2, 2, "[[") == 0) continue;   // the name of a note
        const bool bare = middle.find_first_of("*_~`<[\n") == std::string::npos && (!obsidian_ || (head + middle + tail).find("==") == std::string::npos);
        const auto keeps = [&](const std::string& line) { return Says(part.p, line, shown); };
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
            std::vector<doc::InlineSpan> spans = Spans(part.p, part.from, part.to);
            for (doc::InlineSpan& span : spans) {
                if (!span.raw) Flag(span, style) = on;
            }
            Rewrite anew;
            if (!Rewritten(part.p, part.from, part.to, spans, anew)) continue;
            made = {{anew.begin, anew.end - anew.begin, anew.text}};
            // Inside the delimiters rather than before them.
            size_t into = anew.first - anew.begin, out = anew.last - anew.begin;
            while (into < anew.text.size() && std::string_view("*_~`").find(anew.text[into]) != std::string_view::npos) into++;
            while (out > into && std::string_view("*_~`").find(anew.text[out - 1]) != std::string_view::npos) out--;
            first = anew.begin + into;
            last = anew.begin + out;
        }
        if (part.first) anchor = static_cast<size_t>(static_cast<std::ptrdiff_t>(first) + shift);
        if (part.last) caret = static_cast<size_t>(static_cast<std::ptrdiff_t>(last) + shift);
        for (Replacement& edit : made) {
            shift += static_cast<std::ptrdiff_t>(edit.text.size()) - static_cast<std::ptrdiff_t>(edit.len);
            edits.push_back(std::move(edit));
        }
    }
    if (edits.empty()) return;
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
    if (!Find(caret_, p) || !p.styled) return;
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
    if (!Find(begin, p) || !p.styled || Linked(p)) return;
    std::vector<doc::InlineSpan> spans = Spans(p, begin.at, end.at);
    if (TextOf(p, begin.at, end.at).find("[^") != std::string::npos) return;   // which is never a link's text
    for (doc::InlineSpan& span : spans) {
        if (!span.raw || IsReference(span)) span.link = std::string(target);
    }
    Rewrite anew;
    if (!Rewritten(p, begin.at, end.at, spans, anew)) return;
    const size_t caret = anew.first - anew.begin;
    Put(anew, anew.first + (anew.text.compare(caret, 1, "[") == 0 ? 1 : 0));
}

PageEditor::State PageEditor::StateAt() const {
    State state;
    if (!map_ || !caret_.Valid() || takenMap_ != map_.get()) return state;
    const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
    const doc::ParagraphStyle& style = map_->Of().flow->styles->paragraphs[paragraph.style];
    state.editable = map_->Sourced(caret_);
    state.styled = state.editable && style.role != doc::Role::Heading && style.role != doc::Role::Code && style.role != doc::Role::MathSource;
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

// Whether a paragraph is the caption of a figure that is a link, which can hold no other.
bool PageEditor::Linked(const Paragraph& p) {
    const std::string head = TrimmedEnd(p.prefix);
    return p.caption == Caption::Figure && head.size() >= 3 && head.compare(head.size() - 3, 3, "[![") == 0;
}

// Whether pictures show in a paragraph: a heading and an alert's title leave them out.
bool PageEditor::TakesPictures(const Paragraph& p) { return p.style->role != doc::Role::Heading && !IsTitle(p); }
bool PageEditor::IsTitle(const Paragraph& p) { return p.prefix.find("[!") != std::string::npos && p.caption == Caption::None && !p.cell; }

bool PageEditor::HasPicture(const Paragraph& p) const {
    const doc::Chunk& chunk = map_->ChunkOf(p.at);
    const doc::Paragraph& paragraph = map_->ParagraphOf(p.at);
    return std::any_of(chunk.pieces.begin() + paragraph.pieceBegin, chunk.pieces.begin() + paragraph.pieceEnd, [&](const doc::Piece& piece) { return IsPicture(PieceSource(p, piece)); });
}

// Adds the lines of code around `lines`, some of a block's; false when that has a name or a caption.
bool PageEditor::WholeCode(std::vector<Paragraph>& lines) const {
    Position at;
    Paragraph p;
    while (PreviousParagraph(lines.front().at, at) && Find(at, p) && p.code && LineEnd(p.end) + 1 == lines.front().lineStart) lines.insert(lines.begin(), std::move(p));
    while (NextParagraph(lines.back().at, at) && Find(at, p) && p.code && LineEnd(lines.back().end) + 1 == p.lineStart) lines.push_back(std::move(p));
    if (lines.front().lineStart > 0) {
        const std::string fence = Copy(LineStart(lines.front().lineStart - 1), lines.front().lineStart - 1);
        if (TinyPdf::Internal::LabelAt(fence, fence.find('{')).kind == TinyPdf::Internal::Label::Listing) return false;
    }
    return !PreviousParagraph(lines.front().at, at) || !Find(at, p) || p.caption == Caption::None || p.caption == Caption::Figure;
}

// The text [from, to) of a paragraph as code: a reference, a formula or a picture as it is written. False when it has what
// shows nothing, which code would show.
bool PageEditor::AsCode(const Paragraph& p, uint32_t from, uint32_t to, std::string& code) const {
    code.clear();
    if (p.empty) return true;
    for (const doc::InlineSpan& span : Spans(p, std::max(from, FirstAt(p.at)), std::max(to, FirstAt(p.at)))) {
        const bool line = span.raw && (span.text == "<br>" || AllBlank(OneLine(span.text)));
        if (span.raw && !line && Shown(span.text, doc::InlinePlace::Line).empty()) return false;
        code += line ? "\n" : span.text;
    }
    return true;
}

// The lines from `line` on that belong to `item`, with `inside` before them where its own marks were.
void PageEditor::MoveInside(size_t line, const Paragraph& item, const std::string& inside, std::vector<Replacement>& edits) const {
    const ui::markdown::LinePrefix was = ui::markdown::ParseLinePrefix(item.prefix);
    const std::string quotes = TrimmedEnd(item.prefix.substr(0, was.quoteEnd));
    const size_t inner = was.quoteEnd + was.indent + (was.ordered ? std::to_string(was.number).size() + 2 : 2);
    std::vector<Replacement> blank;   // between them, or behind the last one
    for (; line < editor_.Buffer().Size(); line = LineEnd(line) + 1) {
        const std::string text = Copy(line, LineEnd(line));
        if (text.compare(0, quotes.size(), quotes) != 0) break;
        if (AllBlank(std::string_view(text).substr(quotes.size()))) {
            if (inside.find('>') != std::string::npos || !quotes.empty()) blank.push_back({line, text.size(), TrimmedEnd(inside)});
            continue;
        }
        if (text.size() <= inner || !AllBlank(std::string_view(text).substr(quotes.size(), inner - quotes.size()))) break;
        edits.insert(edits.end(), blank.begin(), blank.end());
        blank.clear();
        edits.push_back({line, inner, inside});
    }
}

void PageEditor::SetNow(Block block) {
    Position begin, end;
    if (!Selection(begin, end)) begin = end = caret_;
    if (!begin.Valid()) return;
    std::vector<Paragraph> paragraphs;
    for (Position at = begin;;) {
        Paragraph p;
        const bool last = at.part == end.part && at.paragraph == end.paragraph;
        if (!Find(at, p) || p.led || p.followed || p.caption != Caption::None || p.style->role == doc::Role::Note) return;   // a caption stays with what it belongs to
        if (block >= Block::Heading1 && block <= Block::Heading6 && HasPicture(p)) return;   // which a heading does not show
        if (p.named && (block == Block::Code || (block >= Block::Heading1 && block <= Block::Heading6))) return;
        if (!p.cell && p.style->role != doc::Role::Rule && p.style->role != doc::Role::Figure) paragraphs.push_back(std::move(p));
        Position next;
        if (last || !NextParagraph(at, next) || end < next) break;
        at = next;
    }
    if (paragraphs.empty()) return;
    if (block == Block::Code) {
        // A caption beside it would be this one's.
        Position beside;
        Paragraph q;
        if (NextParagraph(paragraphs.back().at, beside) && Find(beside, q) && q.caption == Caption::Line) return;
        if (PreviousParagraph(paragraphs.front().at, beside) && Find(beside, q) && q.caption == Caption::Line) return;
    }
    // Code changes with its whole block; one with a name or a caption stays.
    if (paragraphs.front().code && !WholeCode(paragraphs)) return;
    // What lies between them and is none of them, a table, a picture, a page break, is not to go.
    for (size_t i = 1; i < paragraphs.size(); i++) {
        if (paragraphs[i].code && paragraphs[i - 1].code && LineEnd(paragraphs[i - 1].end) + 1 != paragraphs[i].lineStart) return;   // two blocks
        for (size_t line = LineEnd(paragraphs[i - 1].end) + 1; line < paragraphs[i].lineStart && !paragraphs[i].code; line = LineEnd(line) + 1) {
            const std::string text = Copy(line, LineEnd(line));
            const std::string_view content = std::string_view(text).substr(ui::markdown::ParseLinePrefix(text).quoteEnd);
            if (!AllBlank(content) && content.find_first_not_of("=- \t") != std::string_view::npos) return;
        }
    }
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
    else if (!first.led) container += Continuation(first.prefix.substr(lead.quoteEnd));   // in an item
    size_t from = first.lineStart, to = std::max(LineEnd(final.end), final.end);
    if (code) {
        // With the fences around them.
        if (from > 0) {
            const std::string above = Copy(LineStart(from - 1), from - 1);
            const size_t mark = above.find_first_not_of(" \t>-*+0123456789.");
            if (mark != std::string::npos && (above.compare(mark, 3, "```") == 0 || above.compare(mark, 3, "~~~") == 0)) {
                if (above.find_first_not_of(" \t>") != mark) return;   // on an item's own line
                from = LineStart(from - 1);
            }
        }
        if (to < editor_.Buffer().Size()) {
            const std::string below = Copy(to + 1, LineEnd(to + 1));
            const size_t mark = below.find_first_not_of(" \t>");
            if (mark != std::string::npos && (below.compare(mark, 3, "```") == 0 || below.compare(mark, 3, "~~~") == 0)) to = LineEnd(to + 1);
        }
        const std::string head = Copy(from, LineEnd(from));
        const size_t mark = std::min(head.find_first_not_of(" \t>"), head.size());
        const bool fenced = head.compare(mark, 3, "```") == 0 || head.compare(mark, 3, "~~~") == 0;
        container = head.substr(0, fenced ? mark : mark - std::min<size_t>(mark, 4));   // four blanks are the code's own marks
    } else if (final.style->role == doc::Role::Heading && final.prefix.find('#') == std::string::npos && to < editor_.Buffer().Size()) {
        to = LineEnd(to + 1);   // the line under it
    }
    const std::string blank = TrimmedEnd(container);
    std::string text;
    std::string inside;   // before what belongs to the last one
    size_t caret = 0;
    const size_t source = editor_.Caret();
    int number = 1;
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
        const bool heading = block >= Block::Heading1 && block <= Block::Heading6;
        const doc::InlinePlace place = heading ? doc::InlinePlace::Heading : doc::InlinePlace::Line;
        bool anew = code;
        if (block == Block::Code) {
            if (!AsCode(p, p.at.at, p.textEnd, content)) return;
        } else if (code) {
            std::vector<doc::InlineSpan> spans(1);
            spans[0].text = std::string(map_->ChunkOf(p.at).Text(p.at.at, p.textEnd));
            spans[0].text.erase(0, std::min(spans[0].text.find_first_not_of(" \t"), spans[0].text.size()));
            content = Written(spans, Caption::None, doc::InlinePlace::Line, true);   // nothing goes on in the next line
            if (const size_t bar = content.find('|'); bar != std::string::npos && content.find_first_not_of("|-: \t") == std::string::npos) content.replace(bar, 1, "&#124;");   // no table
        } else {
            if (!ContentIn(p, place, list, content, anew)) return;
            if (block == Block::Quote && content.compare(0, 2, "[!") == 0 && (content[2] | 32) >= 'a' && (content[2] | 32) <= 'z') {   // no alert's title
                content.insert(0, 1, '\\');
                anew = true;
            }
        }
        if (code && block == Block::Body && i > 0) content = AsText(std::move(content), true);
        for (size_t ghost = content.find(kGhost); ghost != std::string::npos; ghost = content.find(kGhost)) content.erase(ghost, kGhost.size());
        const bool here = source >= p.begin && source <= p.end;
        size_t in = here ? source - p.begin : 0;
        if (here && heading && content == OneLine(Copy(p.begin, p.end))) in = OneLine(Copy(p.begin, source)).size();
        else if (here && (block == Block::Code || anew)) {
            const uint32_t upTo = caret_.part == p.at.part && caret_.paragraph == p.at.paragraph ? caret_.at : p.at.at;
            std::string before;
            if (block == Block::Code) in = AsCode(p, p.at.at, upTo, before) ? before.size() : 0;
            else {
                // A heading has other words for a reference than the page has of it.
                const std::vector<doc::InlineSpan> spans = heading && !p.code && map_->References() ? Spans(p, p.at.at, p.textEnd) : std::vector<doc::InlineSpan>();
                before = std::any_of(spans.begin(), spans.end(), IsReference) ? Shown(OneLine(Copy(p.begin, source)), place) : TextOf(p, p.at.at, upTo);
                in = BehindLetters(content, Letters(before).size(), place, list);
            }
        }
        // Its lines go on in the new container; a heading has only one.
        if (block == Block::Code) {
            std::string lines;
            for (const char c : content) lines += c == '\n' ? "\n" + container : std::string(1, c);
            if (content.find('\n') < in) in += static_cast<size_t>(std::count(content.begin(), content.begin() + static_cast<std::ptrdiff_t>(std::min(in, content.size())), '\n')) * container.size();
            content = std::move(lines);
        } else if (content.find('\n') != std::string::npos) {
            if (heading) {
                in = OneLine(content.substr(0, std::min(in, content.size()))).size();
                content = OneLine(content);
            } else {
                const std::string old = Continuation(p.prefix);
                in = in >= content.size() ? std::string::npos : Relined(std::string_view(content).substr(0, in), old, rest).size();
                content = Relined(content, old, rest);
            }
        }
        if (i > 0) {
            if (block == Block::Code || list || (code && block == Block::Body)) text += "\n";
            else if (block == Block::Quote) text += "\n" + blank + ">\n";
            else text += "\n" + blank + "\n";
        }
        text += container;
        text += marker;
        inside = list ? rest : container;
        if (here) caret = text.size() + std::min(in, content.size());
        text += content;
        if (heading) text += p.label;
    }
    if (block == Block::Code) {
        const std::string fence = FenceFor(text), open = container + fence + "\n";
        text = open + text + "\n" + container + fence;
        caret += open.size();
    }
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
    std::vector<Replacement> edits(1, {from, to - from, text});
    if (final.item) MoveInside(LineEnd(to) + 1, final, inside, edits);
    // A '-' alone would be the next item.
    if (!final.item && inside.size() > container.size()) KeepDash(LineEnd(to), false, edits);
    Apply(std::move(edits), from + std::min(caret, text.size()));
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
    if (Position below; final.caption == Caption::Fence && NextParagraph(final.at, below)) (void)Find(below, final);   // the code it is of
    if (final.code) {   // all of the block with the marks below it
        std::vector<Paragraph> lines(1, final);
        (void)WholeCode(lines);
        last = std::max(last, LineEnd(std::min(LineEnd(lines.back().end) + 1, editor_.Buffer().Size())));
    }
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
    // Behind the last cell: another row like this one, empty; behind the header's, below the line under it.
    size_t line = LineEnd(here.end);
    if (line < editor_.Buffer().Size()) {
        const std::string next = Copy(line + 1, LineEnd(line + 1));
        if (next.find('-') != std::string::npos && next.find_first_not_of("|-: \t>") == std::string::npos) line = LineEnd(line + 1);
    }
    const std::string row = Copy(here.lineStart, LineEnd(here.end));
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
