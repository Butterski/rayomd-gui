// SPDX-License-Identifier: Apache-2.0
// What the editor of a page (pageeditor.h) asks of a line or a paragraph of Markdown, and how it writes one: what
// starts a block, a caption or a picture, marks, comments and code taken out, line starts of a container, and the
// spans of a text on one line, with delimiters in pairs or only what of them shows nothing.
#pragma once

#include "doc/markdown_inline.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rgui::pagemarkdown {

// ZERO WIDTH SPACE, which gives a paragraph without text a place on the page (PageEditor::GhostOf).
constexpr std::string_view kGhost = "\xE2\x80\x8B";

// The styles a key gives to text.
enum class Style : uint8_t { Bold, Italic, Underline, Strike, Code };

// What keeps "@fig:rig" from being a reference, in a heading too, where the engine looks for them in the text it shows;
// and "{#fig:rig}" from being a name.
constexpr std::string_view kSign = "\\@", kHeadingSign = "\\\\@", kBrace = "&#125;";
constexpr const char* kBracket = "&#93;";    // before a "(" in a picture's words, which would end one that is a link
constexpr const char* kBacktick = "&#96;";   // in the line that opens a fence
constexpr size_t kMaxLabel = 4096;   // the braces of a name are no longer
constexpr size_t kMaxChecked = 16 * 1024;             // longer lines are not read again on a key press

inline bool Blank(char c) { return c == ' ' || c == '\t'; }
inline bool Digit(char c) { return c >= '0' && c <= '9'; }
bool Punctuation(char c);

inline bool AllBlank(std::string_view text) { return std::all_of(text.begin(), text.end(), Blank); }

inline bool Has(std::string_view text, char c) { return text.find(c) != std::string_view::npos; }
inline bool Has(std::string_view text, std::string_view what) { return text.find(what) != std::string_view::npos; }
inline bool Begins(std::string_view text, std::string_view with) { return text.substr(0, with.size()) == with; }
inline bool Ends(std::string_view text, std::string_view with) {
    return text.size() >= with.size() && text.substr(text.size() - with.size()) == with;
}
inline bool OnlyOf(std::string_view text, std::string_view signs) { return text.find_first_not_of(signs) == std::string_view::npos; }

// Whether `line` begins with the blanks that make code of it.
inline bool Indented(std::string_view line) {
    const std::string_view blanks = line.substr(0, line.find_first_not_of(" \t"));
    return blanks.size() >= 4 || Has(blanks, '\t');
}

// Where the comment ends that `text` begins with; 0 for none.
inline size_t CommentEnd(std::string_view text) {
    const size_t end = Begins(text, "<!--") ? text.find("-->") : std::string_view::npos;
    return end == std::string_view::npos ? 0 : end + 3;
}

// What a comparison of texts looks at: spaces and line ends of any number as one space, none at the ends,
// no ghosts, none behind a formula or picture either: behind a display formula in a sentence the page shows none.
std::string Plain(std::string_view text);

// Whether `text` shows nothing, and whether it shows one object and nothing else: what Plain would tell, without the copy.
bool ShowsNothing(std::string_view text);
bool IsObject(std::string_view text);

// `text` without its spaces, line ends and ghosts.
std::string Letters(std::string_view text);

// A paragraph's source as one line: line ends, with the quote markers and indentation after them, as spaces.
std::string OneLine(std::string_view source);

// The same as it is read: a line break stays one.
std::string AsRead(std::string_view source);

std::vector<doc::InlineSpan> OnOneLine(std::vector<doc::InlineSpan> spans);

// Markdown among the spans of a text, to stay as it is written.
doc::InlineSpan RawSpan(std::string markdown);

// Text without a style.
doc::InlineSpan TextSpan(std::string text);

// A text of one span.
std::vector<doc::InlineSpan> OneSpan(doc::InlineSpan span);

// Whether two spans of text look alike, and can be one.
bool Alike(const doc::InlineSpan& a, const doc::InlineSpan& b);

// Takes each `gone` out of `text`.
void EraseEach(std::string& text, std::string_view gone);

// `text` with `with` in place of each `c`.
std::string Replaced(std::string_view text, char c, std::string_view with);

// The lines of a text, without the blank ones it begins and ends with.
std::vector<std::string_view> LinesOf(std::string_view text);

// A character of syntax as text: behind a backslash where the engine takes one, else by its number.
std::string Backslashed(char c);

// Whether a line of content (after its container's markers) starts another block than a paragraph; `below`:
// under a line of the paragraph it would be in, which it may turn into a heading.
bool StartsBlock(std::string_view line, bool below = false);

inline std::string NoIndent(std::string line) { return line.erase(0, line.find_first_not_of(" \t")); }

// A line of a paragraph's text with what would start another block (StartsBlock) as text.
std::string AsText(std::string line, bool below);

// A line from what is behind the comments it begins with.
std::string_view BehindComments(std::string_view line);

// The marks around a block of code that none of its lines ends.
std::string FenceFor(std::string_view code);

inline bool IsFence(std::string_view line) { return line.substr(0, 3) == "```" || line.substr(0, 3) == "~~~"; }

// What a line begins with behind its blanks, and behind the marks of quotes too.
inline std::string_view SkipBlanks(std::string_view line) { return line.substr(std::min(line.find_first_not_of(" \t"), line.size())); }
inline std::string_view SkipQuotes(std::string_view line) { return line.substr(std::min(line.find_first_not_of(" \t>"), line.size())); }

// Whether a line would give the listing next to it its words.
bool IsCaption(std::string_view line);

// Whether a paragraph's text would be the caption of a table or a listing by the name behind it.
bool NamesCaption(std::string_view text);

bool LoneDash(std::string_view line);

// Whether a line but the first is a '-' alone, which is an item in one.
bool HasDash(std::string_view text);

// `line` with a mark that has nothing behind it, "1." or "+", as text: with a space there it would begin an item.
std::string NoMark(std::string line);

// A paragraph's lines with the first as text (AsText, NoMark).
std::string NoFirstMark(std::string content);

// Lines of a paragraph with each mark that has nothing behind it, between the first and the last one, as text (NoMark).
std::string NoInnerMarks(std::string content);

// Lines of a paragraph with a last one that may have a space behind it (NoMark).
std::string NoLastMark(std::string content);

// Whether a whole line, its markers too, is a rule: "- --".
bool IsRule(std::string_view line);

// Where the word begins that is a block's name in Obsidian's dialect, "^name" at the end of a paragraph, which does not show;
// npos for none.
size_t BlockNameOf(std::string_view content);

// Whether a heading's content ends in marks that would be read as its line's end.
bool ClosesHeading(std::string_view content);

// Whether a heading's line up to somewhere has text behind its marks.
bool HeadingText(std::string_view line);

// Where the name in a heading's line begins, before the marks that may end it; npos for none.
size_t NameOf(std::string_view line);

// Whether every inline element of a stretch of Markdown begins and ends in it.
bool Balanced(std::string_view text);

// The markers of a line up to its content: what the next line of the same paragraph starts with, quotes
// kept, list markers and headings as spaces.
std::string Continuation(std::string_view prefix);

// Lines of `from`'s content as those of `to`'s, in its quote or item.
std::string Relined(std::string_view content, std::string_view from, const std::string& to);

std::string NoComments(std::string text);

// Where the text of a line begins behind words between "%%", which Obsidian's dialect hides; 0 for a line that begins with none.
size_t BehindHidden(std::string_view line);

// Which bytes of a line are marks that only Obsidian's dialect takes for some, each 1: "[[note|" and "]]" of a link to a note,
// "==" around marked text, "%%words%%".
std::string DialectMarks(std::string_view line);

// `text` without its inline code, for what brackets in it do.
std::string NoCode(std::string text);

std::string TrimmedEnd(std::string text);

// A cell's content as it is read: "\\|" is a bar, and one that is not behind a backslash ends the cell.
std::string Unbarred(std::string_view content);

// The ']' that closes a bracket opened before `from`; npos for none.
size_t ClosingBracket(std::string_view line, size_t from);

// Whether more pictures are read in a paragraph's content than it `shows`: they are looked for before references.
bool MadePicture(std::string_view content, std::string_view shows);

// Whether what is written so is a formula, which a title shows as text.
inline bool IsFormula(std::string_view source) { return source.size() > 2 && source[0] == '$'; }

// Whether what is written so stands for a note, "[^1]", of which the page has the number alone where it is not the first.
inline bool IsNote(std::string_view source) { return source.substr(0, 2) == "[^"; }

// Whether what is written so is a picture, which one that is missing shows as words.
bool IsPicture(std::string_view source);

// Behind the address in parentheses, which may have some too, that begins at `at`; the line's end when it has none.
inline size_t LinkEnd(std::string_view line, size_t at) {
    for (size_t depth = 0; at < line.size(); at++) {
        if (line[at] == '\\') at++;
        else if (line[at] == '(') depth++;
        else if (line[at] == ')' && --depth == 0) return at + 1;
    }
    return line.size();
}

// `at`, or behind the link that ends there with the picture before it.
inline size_t BehindLink(std::string_view line, size_t at) {
    const std::string_view rest = line.substr(at);
    if (Begins(rest, "</a>")) return at + 4;
    return Begins(rest, "](") ? LinkEnd(line, at + 1) : at;
}

// Behind the marks and the ends of links and elements that `line` begins with.
inline size_t MarksEnd(std::string_view line) {
    size_t at = 0;
    while (at < line.size()) {
        if (Has("*_~=`>", line[at])) at++;   // '>' of an address between '<' and '>'
        else if (line.compare(at, 2, "](") == 0) at = LinkEnd(line, at + 1);
        else if (line.compare(at, 2, "</") == 0) at = std::min(line.find('>', at), line.size() - 1) + 1;
        else break;
    }
    return at;
}

// Whether a blank, or the line's end, is there.
inline bool BlankBehindMarks(std::string_view line) {
    const size_t at = MarksEnd(line);
    return at == line.size() || Blank(line[at]);
}

// Where the inline code begins, behind its marks, that `line` has no end of; npos without one.
size_t CodeBegin(std::string_view line);

// Whether what is written so is one thing of the page, not letters.
inline bool IsThing(std::string_view source) { return IsPicture(source) || IsFormula(source) || IsNote(source); }

// `spans` without tags whose other end is not among them.
std::vector<doc::InlineSpan> Paired(std::vector<doc::InlineSpan> spans);

// Whether a line below a paragraph may be none of it, though it need not be.
inline bool EndsText(const std::string& line) {
    return StartsBlock(line + " ") || Begins(line, "<!--") || IsPicture(line) || Has(line, '|');
}

// What of the Markdown between two texts of a paragraph shows nothing and is no mark of a style or a link, each as it is
// written: comments, tags that no style has, pictures without words. `anchors`: how many <a> without a target are open. The
// rest of it stays in `gap`.
std::vector<doc::InlineSpan> Hidden(std::string& gap, int& anchors);

const char* Delimiter(Style style, bool close);

bool& Flag(doc::InlineSpan& span, Style style);

} // namespace rgui::pagemarkdown
