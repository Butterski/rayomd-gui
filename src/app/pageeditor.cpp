// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include "core/inline_trace.h"
#include "core/label.h"
#include "doc/references.h"
#include "ui/markdownedit.h"
#include "ui/markdownnames.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace rgui {
namespace {

using doc::kNoSource;
using doc::kNone;

// What keeps "@fig:rig" from being a reference, in a heading too, where the engine looks for them in the text it shows;
// and "{#fig:rig}" from being a name.
constexpr std::string_view kSign = "\\@", kHeadingSign = "\\\\@", kBrace = "&#125;";
constexpr const char* kBacktick = "&#96;";   // in the line that opens a fence
constexpr size_t kMaxLabel = 4096;   // the braces of a name are no longer
constexpr std::string_view kStand = "\xEE\x80\x80";   // U+E000, which stands for typed text in a trial reading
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

std::vector<doc::InlineSpan> OnOneLine(std::vector<doc::InlineSpan> spans) {
    for (doc::InlineSpan& span : spans) {
        if (span.raw) span.text = OneLine(span.text);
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
    if (std::string_view("\\`*_{}[]()#+-.!$").find(c) != std::string_view::npos) return std::string("\\") + c;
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
            else if (!Blank(c)) return false;
        }
        return marks >= 3 && line[0] != '+';
    }
    case '=': return below && AllBlank(line.substr(run('=')));
    case '<': {
        // An element of its own starts a block of HTML; one that stands in text does not.
        size_t name = 1;
        if (name < line.size() && line[name] == '/') name++;
        size_t end = name;
        while (end < line.size() && ((line[end] | 32) >= 'a' && (line[end] | 32) <= 'z')) end++;
        const std::string_view tag = line.substr(name, end - name);
        for (const std::string_view inl : {"u", "mark", "sup", "sub", "b", "i", "s", "a", "br", "em", "strong", "del", "ins", "code", "kbd", "span", "img", "small", "q", "var", "samp"}) {
            if (tag == inl) return false;
        }
        return line.size() > 1 && (line[1] == '!' || line[1] == '?' || !tag.empty());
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
    if (!Digit(line[0])) return false;
    size_t digits = 0;
    while (digits < line.size() && Digit(line[digits])) digits++;
    return digits <= 9 && digits < line.size() && (line[digits] == '.' || line[digits] == ')') && ends(digits + 1) && digits + 1 < line.size();
}

// Whether a line would give the listing next to it its words.
bool IsCaption(std::string_view line) {
    const size_t colon = line.substr(0, 1) == ":" ? 0 : line.substr(0, 8) == "Listing:" ? 7 : std::string_view::npos;
    return colon != std::string_view::npos && colon + 1 < line.size() && Blank(line[colon + 1]);
}

bool LoneDash(std::string_view line) {
    const size_t dash = line.find('-');
    return dash != std::string_view::npos && AllBlank(line.substr(0, dash)) && AllBlank(line.substr(dash + 1));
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

// Whether what is written so is a picture, which one that is missing shows as words.
bool IsPicture(std::string_view source) {
    return source.substr(0, 2) == "![" || source.substr(0, 3) == "[![" || source.substr(0, 4) == "<img";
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
    if (place == doc::InlinePlace::Cell && content.find('|') != std::string_view::npos) return doc::InlineText(Unbarred(content), references);
    return doc::InlineText(content, references, place == doc::InlinePlace::Heading);
}

// Where in a paragraph's content the first `letters` bytes of what it shows end, spaces not counted; its size
// when it shows fewer.
size_t PageEditor::BehindLetters(std::string_view content, size_t letters, doc::InlinePlace place) const {
    if (letters == 0) return 0;
    if (place == doc::InlinePlace::Cell && content.find("\\|") != std::string_view::npos) {
        const size_t read = BehindLetters(Unbarred(content), letters, doc::InlinePlace::Line);
        size_t at = 0;
        for (size_t i = 0; i < read && at < content.size(); i++) at += content.compare(at, 2, "\\|") == 0 ? 2 : 1;
        return at;
    }
    std::string line(content);
    for (size_t i = 0; i < line.size(); i++) {
        if (line[i] != '\n') continue;
        line[i] = ' ';
        while (i + 1 < line.size() && (Blank(line[i + 1]) || line[i + 1] == '>')) line[++i] = ' ';
    }
    std::string text;
    std::vector<TinyPdf::Internal::InlinePiece> pieces;
    if (map_ && map_->References() && line.find('@') != std::string::npos) {
        text = map_->References()->Trace(line, place == doc::InlinePlace::Heading, pieces);
    } else {
        TinyPdf::Internal::InlineRuns runs;
        TinyPdf::Internal::TraceInlineRuns(line, runs, pieces);
        text = std::move(runs.text);
    }
    size_t seen = 0;
    for (const TinyPdf::Internal::InlinePiece& piece : pieces) {
        const std::string_view source = std::string_view(line).substr(piece.from, piece.size);
        if (!piece.copied && (source[0] == '$' || source[0] == '!' || source.compare(0, 2, "\\(") == 0 || source.compare(0, 2, "[^") == 0)) {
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
    if (caption == Caption::Line) return content.find("\n\n") == std::string_view::npos;
    if (caption == Caption::None) return true;
    // Its brackets are closed in it, and its end closes the figure's.
    return ClosingBracket(std::string(content) + "]", 0) == content.size();
}

bool PageEditor::IsReference(const doc::InlineSpan& span) {
    if (!span.raw || span.text.size() < 2) return false;
    return span.text[0] == '@' || (span.text[0] == '[' && span.text[1] != '^' && span.text.find('@') != std::string::npos);
}

std::vector<doc::InlineSpan> PageEditor::Placed(const std::vector<doc::InlineSpan>& spans, Caption caption, doc::InlinePlace place) const {
    namespace engine = TinyPdf::Internal;
    const doc::ReferenceWriter* const references = map_ ? map_->References() : nullptr;
    const auto edge = [&](size_t k) { return k < spans.size() && !spans[k].raw ? std::string_view(spans[k].text) : std::string_view(); };
    std::vector<doc::InlineSpan> out;
    std::vector<engine::InlinePiece> pieces;
    out.reserve(spans.size());
    for (size_t k = 0; k < spans.size(); k++) {
        if (spans[k].raw) {
            out.push_back(spans[k]);
            if (IsReference(spans[k])) out.back().text = ui::markdown::ReferenceBetween(spans[k].text, k > 0 ? edge(k - 1) : std::string_view(), edge(k + 1));
            continue;
        }
        doc::InlineSpan like = spans[k];
        like.text.clear();
        if (caption == Caption::Fence) like.code = false;
        // The characters that need more than the writer gives them go in as Markdown.
        const std::string& text = spans[k].text;
        const bool before = std::any_of(spans.begin() + static_cast<std::ptrdiff_t>(k), spans.end(), IsReference);
        pieces.clear();
        if (references && text.find('@') != std::string::npos) references->Write(text, true, &pieces);
        const auto markdown = [&](size_t at) -> std::string {
            switch (text[at]) {
            case '[': return before || caption == Caption::Figure ? "\\[" : "";   // the link a reference becomes would begin there
            case ']': case '\\': return caption == Caption::Figure ? std::string("\\") + text[at] : "";
            case '"': case '`': return caption != Caption::Fence ? "" : text[at] == '`' ? kBacktick : Backslashed('"');
            case '}': return engine::LabelEnds(std::string_view(text).substr(0, at + 1)).kind != engine::Label::None ? std::string(kBrace) : "";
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
        const bool text = before > start && buffer.At(before - 1) != '|';
        if (inCell_) return text && next < end && buffer.At(next) == '|' ? here() : ghost;
        const std::string head = Copy(start, std::min(before, start + ui::markdown::kLinePrefixBytes));
        if (text && next == end && before - start > ui::markdown::ParseLinePrefix(head + " ").markerEnd &&
            head.find_first_not_of(" \t#") != std::string::npos && (end >= buffer.Size() || blankAt(end + 1))) {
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
    if (const size_t label = TinyPdf::Internal::SectionLabel(line); label != std::string::npos && start + label >= at) line.resize(label);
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
    std::sort(replacements.begin(), replacements.end(), [](const Replacement& a, const Replacement& b) { return a.pos < b.pos; });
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
        if (const size_t label = TinyPdf::Internal::SectionLabel(tail); label != std::string::npos) out.label = tail.substr(0, tail.find('}', label) + 1);
        return true;
    }
    if (FirstAt(p) <= paragraph.textBegin || paragraph.task || out.cell) return true;
    // Behind the "Figure 1: " that is the engine's.
    const std::string head = TrimmedEnd(out.prefix);
    const auto ends = [&](std::string_view with) { return head.size() >= with.size() && head.compare(head.size() - with.size(), with.size(), with) == 0; };
    if (ends("caption=") || ends("caption='")) return false;   // the engine reads those with less in them
    out.caption = ends("![") ? Caption::Figure : ends("caption=\"") ? Caption::Fence : Caption::Line;
    return true;
}

bool PageEditor::Find(const Position& p, Paragraph& out) const {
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
    out.style = &map_->Of().flow->styles->paragraphs[paragraph.style];
    // The frame of a quote is a table of the page too; a cell of the Markdown's has its bars.
    out.cell = out.style->role == doc::Role::Cell &&
               (out.prefix.find('|') != std::string::npos || Copy(out.end, LineEnd(out.end)).find('|') != std::string::npos);
    out.code = out.style->role == doc::Role::Code || out.style->role == doc::Role::MathSource;
    if (map_->References() && !FindCaption(p, out)) return false;
    out.item = paragraph.item || paragraph.task;
    const std::string_view text = chunk.Text(paragraph);
    out.empty = out.code ? text.empty() || text == kGhost : Plain(text).empty();
    // Nothing but a picture or a formula that is a block of its own.
    out.whole = out.style->role == doc::Role::Rule || out.style->role == doc::Role::Figure;
    if (!out.whole && !out.cell) {
        const std::string first = Copy(out.begin, std::min(out.end, out.begin + 4));
        const bool object = Plain(chunk.Text(paragraph)) == std::string_view(doc::kObject, doc::kObjectBytes);
        out.whole = (object && first.find_first_of("$!`\\[<") == 0) ||
                    (IsPicture(first) && paragraph.pieceEnd - paragraph.pieceBegin == 1 && !chunk.pieces[paragraph.pieceBegin].copied);
    }
    if (out.whole && out.end > out.begin && editor_.Buffer().At(out.end - 1) == '}') {
        const std::string tail = Copy(std::max(out.begin, out.end - std::min(out.end, kMaxLabel)), out.end);
        out.named = TinyPdf::Internal::LabelEnds(tail).kind != TinyPdf::Internal::Label::None;
    }
    if (out.item && !out.named && out.style->role != doc::Role::Rule && out.style->role != doc::Role::Figure) out.whole = false;   // text goes into the item
    if (map_->References() && !out.cell && !out.code && out.caption == Caption::None && out.style->role != doc::Role::Heading) {
        out.led = !AllBlank(std::string_view(out.prefix).substr(std::min(ui::markdown::ParseLinePrefix(out.prefix).markerEnd, out.prefix.size())));
        out.followed = !AllBlank(Copy(out.end, LineEnd(out.end)));
    }
    out.styled = !out.code && !out.named && out.style->role != doc::Role::Heading;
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

// Whether what is above the paragraph may be an item or in one.
bool PageEditor::BelowItem(const Paragraph& p) const {
    Position above;
    if (p.item || !PreviousParagraph(p.at, above)) return false;
    const doc::Paragraph& paragraph = map_->ParagraphOf(above);
    return paragraph.item || paragraph.task || paragraph.list != doc::kNone || map_->Of().flow->styles->paragraphs[paragraph.style].left > 0;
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
    return paragraph.task || (paragraph.sourced && paragraph.source == paragraph.sourceEnd) ? paragraph.textEnd : paragraph.textBegin;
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
    if (element != std::string_view::npos && (mark == std::string_view::npos || mark < element)) return std::none_of(text.begin(), text.end(), Punctuation);
    if (text.find('`') != std::string_view::npos || before.empty() || after.empty()) return false;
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
    } else if (inCaption_ == Caption::Figure || inCaption_ == Caption::Fence) {
        // Brackets end a figure's, quotation marks a listing's.
        written.clear();
        for (const char c : text) written += std::string_view(inCaption_ == Caption::Figure ? "[]" : "\"`").find(c) != std::string_view::npos ? Escaped(c) : std::string(1, c);
    }
    const std::string typed = written;
    size_t lineBegin = 0, lineEnd = 0;
    Around(at, lineBegin, lineEnd);
    if (lineBegin > at || lineEnd - lineBegin > kMaxChecked) return true;
    const std::string lineBefore = Copy(lineBegin, at), lineAfter = Copy(at, lineEnd);
    if (inCode_ && CertainCode(text, lineBefore, lineAfter)) return true;
    if (obsidian_ && text.size() == 1 && !lineBefore.empty() && lineBefore.back() == text[0] && (text[0] == '=' || text[0] == '%' || text[0] == '[')) {
        written = Escaped(text[0]);
        return true;
    }
    if (!inCode_ && typed == text && Certain(text, lineBefore, lineAfter) && !Refers(lineBefore, text, lineAfter)) return true;
    if (!Current()) return false;

    // What the paragraph shows with the text is known from the page.
    Paragraph p;
    const bool known = Find(caret_, p) && at >= p.begin && at <= p.end && p.end - p.begin <= kMaxChecked;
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
        if (piece == "\\" && after.substr(0, 1) == "@") return false;   // which keeps a reference from being one, and does not show
        if (beside && IsCaption(head.substr(std::min(line, head.size())) + piece + lineAfter)) return false;
        if (!block && IsRule(markers.substr(std::min(markers.find_first_not_of(" \t>"), markers.size())) + head.substr(std::min(line, head.size())) + piece + lineAfter)) return false;
        if (inCell_ && after.empty() && !piece.empty() && piece.back() == '\\') return false;
        if (atx && ClosesHeading(head + piece + after)) return false;
        if (!Holds(inCaption_, head + piece + after)) return false;
        return Plain(Shown(OneLine(head) + piece + after, Here())) == wanted &&
               (block || !starts(head.substr(std::min(line, head.size())) + piece + lineAfter));
    };
    // Behind the text: the engine may take what follows it for a part of it, or it for a part of that.
    const auto place = [&](const std::string& head, const std::string& piece) {
        const std::string all = head + piece + (known ? Copy(at, p.end) : lineAfter);
        const size_t letters = Letters(known ? TextOf(p, p.at.at, caret_.at) : Shown(before, Here())).size() + Letters(text).size();
        const size_t found = BehindLetters(all, letters, Here());
        if (found > head.size() + piece.size()) behind = found - head.size() - piece.size();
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
        if (previous.part == caret_.part && previous.paragraph == caret_.paragraph && map_->SourceRange(previous, caret_.at, from, to) && to == at &&
            editor_.Buffer().At(from) == '@') {
            const std::string set = "[" + Copy(from, to) + "]";
            for (const std::string* const piece : pieces) {
                if (!shows(before.substr(0, before.size() - (to - from)) + set, *piece)) continue;
                back = to - from;
                written = set + *piece;
                return true;
            }
        }
        if (next.part == caret_.part && next.paragraph == caret_.paragraph && map_->SourceRange(caret_, next.at, from, to) && from == at &&
            editor_.Buffer().At(from) == '@') {
            const std::string set = "[" + Copy(from, to) + "]", rest = OneLine(Copy(to, p.end));
            for (const std::string* const piece : pieces) {
                if (Plain(Shown(before + *piece + set + rest, Here())) != wanted || !Holds(inCaption_, before + *piece + set + rest)) continue;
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
        // The paragraph written anew, the text in the style of what is before it.
        std::vector<doc::InlineSpan> spans;
        if (!p.empty) spans = Spans(p, p.at.at, caret_.at);
        doc::InlineSpan span;
        if (!spans.empty() && !spans.back().raw) span = spans.back();
        span.text = std::string(text);
        spans.push_back(std::move(span));
        size_t caret = 0;
        const std::string all = Written(std::move(spans), p.empty ? std::vector<doc::InlineSpan>() : Spans(p, caret_.at, p.textEnd), p, caret);
        written.clear();
        // In a heading some text beside a reference cannot be written: it is not taken.
        if (map_->References() && inHeading_ && all.find('@') != std::string::npos && Plain(Shown(all, Here())) != wanted) return true;
        Apply({{p.begin, p.end - p.begin, all}}, p.begin + caret);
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
    if (Current() && Find(caret_, p) && p.style->role == doc::Role::Heading) return false;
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
    Apply({{from, at - from, block}}, from + block.size());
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
        const bool under = !ui::markdown::ParseLinePrefix(p.prefix).list && GoesOn(p.lineStart);
        const std::string lead = p.led || under ? blank : std::string();
        Apply({{p.begin, 0, lead + text + blank}}, p.begin + lead.size() + text.size());
        return;
    }
    const size_t at = p.followed ? p.end : LineEnd(p.end), next = LineEnd(at);
    text.insert(0, blank);
    const size_t caret = at + text.size();
    if (p.followed) text += blank;
    else if (next < editor_.Buffer().Size() && !AllBlank(Copy(next + 1, LineEnd(next + 1)))) text += "\n" + TrimmedEnd(container);
    Apply({{at, p.followed ? blanks(at) : 0, std::move(text)}}, caret);
}

// Whether a paragraph is a code block without a line: its place is where its closing fence begins.
bool PageEditor::AtFence(const Paragraph& p, size_t& mark) const {
    if (!p.code || p.begin != p.end) return false;
    const std::string line = Copy(LineStart(p.begin), LineEnd(p.begin));
    mark = std::min(line.find_first_not_of(" \t>"), line.size());
    return line.compare(mark, 3, "```") == 0 || line.compare(mark, 3, "~~~") == 0;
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

void PageEditor::TypeNow(std::string_view text) {
    if (editor_.HasSelection() && (!Current() || EraseSelection())) {
        Again(std::string(text), Event::Kind::Text);
        return;
    }
    const size_t at = editor_.Caret();
    const bool spaces = AllBlank(text);
    Paragraph here;
    if (Current() && Find(caret_, here) && here.whole && at >= here.begin && at <= here.end) {
        if (spaces) return;
        std::vector<doc::InlineSpan> span(1);
        span[0].text = std::string(text);
        TypeBeside(here, doc::InlineMarkdown(span, doc::InlinePlace::Line, obsidian_));
        return;
    }
    if (OpenCode()) {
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
            const auto delimiter = [](char c) { return c == '*' || c == '_' || c == '~'; };
            size_t closing = 0, opening = 0;
            while (closing < after.size() && delimiter(after[closing])) closing++;
            while (opening < before.size() && delimiter(before[before.size() - 1 - opening])) opening++;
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
        const std::string head = OneLine(Copy(p.begin, target)), tail = OneLine(Copy(target, p.end));
        const std::string wanted = Letters(TextOf(p, p.at.at, caret_.at)) + Letters(text) + Letters(TextOf(p, caret_.at, p.textEnd));
        if (Letters(Shown(head + open + escaped + close + tail, p.Place())) != wanted || !Holds(p.caption, head + open + escaped + close + tail)) {
            // Delimiters that would not be read as such here: the paragraph written anew.
            std::vector<doc::InlineSpan> spans = p.empty ? std::vector<doc::InlineSpan>() : Spans(p, p.at.at, caret_.at);
            doc::InlineSpan typed;
            if (!spans.empty() && !spans.back().raw) typed = spans.back();
            typed.text = std::string(text);
            for (int i = 0; i < 5; i++) {
                if (styled[i]) Flag(typed, static_cast<Style>(i)) = !Styled(caret_, caret_.at, static_cast<Style>(i));
            }
            spans.push_back(std::move(typed));
            size_t caret = 0;
            const std::string line = Written(std::move(spans), p.empty ? std::vector<doc::InlineSpan>() : Spans(p, caret_.at, p.textEnd), p, caret);
            Apply({{p.begin, p.end - p.begin, line}}, p.begin + caret);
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

// How a piece of the page that is one thing is written; empty for text copied.
std::string PageEditor::PieceSource(const Paragraph& p, const doc::Piece& piece) const {
    size_t begin = 0, end = 0;
    return !piece.copied && map_->SourceRange({p.at.part, p.at.paragraph, piece.begin}, piece.end, begin, end) ? Copy(begin, end) : std::string();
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
            doc::InlineSpan span = like;
            const std::string_view text = chunk.Text(a, b);
            span.link = links[k - paragraph.pieceBegin];
            if (span.link.empty() && run.link != kNone) {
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
                if (IsPicture(whole.text) || (map_->References() && IsReference(whole))) {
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
                    const doc::Piece& behind = chunk.pieces[k + 1];
                    if (map_->SourceRange({p.at.part, p.at.paragraph, behind.begin}, behind.end, next, nextEnd) && next > end && AllBlank(Copy(end, next))) span.text += ' ';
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
    return spans;
}

std::string PageEditor::Written(const std::vector<doc::InlineSpan>& spans, Caption caption, doc::InlinePlace place) const {
    return doc::InlineMarkdown(map_->References() ? Placed(spans, caption, place) : spans, place, obsidian_);
}

std::string PageEditor::Written(const std::vector<doc::InlineSpan>& spans, const Paragraph& p) const {
    std::string text = Written(spans, p.caption, p.Place());
    return p.Place() == doc::InlinePlace::Line ? NoCaption(std::move(text), p) : text;
}

// A paragraph's text beside a listing, kept from being its caption.
std::string PageEditor::NoCaption(std::string text, const Paragraph& p) const {
    if (IsCaption(text) && BesideCode(p)) text.replace(text.find(':'), 1, Backslashed(':'));
    return text;
}

// `before` and `after` as a paragraph's content; `caret` gets the place between them where text goes that is
// to look as what is before it.
std::string PageEditor::Written(std::vector<doc::InlineSpan> before, std::vector<doc::InlineSpan> after, const Paragraph& p, size_t& caret) const {
    size_t letters = 0;
    bool space = false;
    for (const doc::InlineSpan& span : before) {
        const bool object = span.raw && !span.text.empty() && span.text.find_first_not_of(" \t\n>") != std::string::npos && span.text.compare(0, 3, "<br") != 0;
        letters += IsReference(span) ? Letters(Shown(span.text, doc::InlinePlace::Line)).size() : object ? doc::kObjectBytes : span.raw ? 0 : Letters(span.text).size();
        space = !span.text.empty() && !object && Blank(span.text.back());
    }
    before.insert(before.end(), std::make_move_iterator(after.begin()), std::make_move_iterator(after.end()));
    const std::string text = Written(before, p);
    caret = BehindLetters(text, letters, p.Place());
    if (space) {
        // Behind the space too, which stands outside the delimiters.
        const size_t blank = text.find(' ', caret);
        if (blank != std::string::npos && text.find_first_not_of("*_~`</>umarksp", caret) >= blank) caret = blank + 1;
    }
    return text;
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
        if (IsPicture(PieceSource(p, piece))) out.append(doc::kObject, doc::kObjectBytes);
        else out += chunk.Text(begin, end);
    }
    return out;
}

// Whether `text` in place of a paragraph's content would start another block, with what stands behind it on its line, or
// be a caption; or a line in it would.
bool PageEditor::Blocks(const Paragraph& p, std::string_view text) const {
    if (text.empty()) return false;
    if (StartsBlock(p.followed ? std::string(text) + Copy(p.end, LineEnd(p.end)) : std::string(text)) || (IsCaption(text) && BesideCode(p))) return true;
    const std::string container = text.find('\n') != std::string_view::npos ? Continuation(p.prefix) : std::string();
    for (size_t at = text.find('\n'); at != std::string_view::npos; at = text.find('\n', at + 1)) {
        std::string_view line = text.substr(at + 1, text.find('\n', at + 1) - at - 1);
        line.remove_prefix(static_cast<size_t>(std::mismatch(line.begin(), line.end(), container.begin(), container.end()).first - line.begin()));
        if (StartsBlock(line, true)) return true;
    }
    return false;
}

// Splits a paragraph at the caret with `between`, styles and links ended before it and taken up again after it;
// `edits` are made with it.
void PageEditor::SplitAt(const Paragraph& p, const std::string& between, std::vector<Replacement> edits) {
    const size_t at = std::clamp(editor_.Caret(), p.begin, p.end);
    if (p.code) {
        edits.push_back({at, 0, between});
        Apply(std::move(edits), at + between.size());
        return;
    }
    const doc::Chunk& chunk = map_->ChunkOf(caret_);
    const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
    const doc::CharStyle& base = map_->Of().flow->styles->chars[p.style->mark];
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
    const std::string markers = p.prefix.substr(std::min(p.prefix.find_first_not_of(" \t>"), p.prefix.size()));
    const auto turns = [&](const std::string& head) {
        const size_t line = head.rfind('\n');
        if (line == std::string::npos) return !p.cell && p.item && IsRule(markers + head);
        const size_t text = head.find_first_not_of(" \t>", line + 1);
        return text != std::string::npos && StartsBlock(std::string_view(head).substr(text), true);
    };
    // What is behind a heading's split is a paragraph.
    const bool heading = p.style->role == doc::Role::Heading;
    const doc::InlinePlace tailPlace = heading && between != "<br>" ? doc::InlinePlace::Line : p.Place();
    const std::string wantedHead = Plain(TextOf(p, p.at.at, caret_.at)), wantedTail = Plain(TextOf(p, caret_.at, p.textEnd));
    const bool block = p.empty || StartsBlock(OneLine(Copy(p.begin, p.end)));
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
            const std::string head = OneLine(Copy(p.begin, stop)), tail = OneLine(Copy(start, p.end));
            if (heading && p.prefix.find('#') != std::string::npos && ClosesHeading(head)) continue;
            if (between == "<br>" && Plain(Shown(head + between + tail, p.Place())) != Plain(wantedHead + " " + wantedTail)) continue;
            if (!Balanced(head) || Plain(Shown(head, p.Place())) != wantedHead || Plain(Shown(tail, tailPlace)) != wantedTail) continue;
            if (!p.cell && ((!block && (StartsBlock(head) || (LoneDash(head) && BelowItem(p)))) || (!head.empty() && Blocks(p, Copy(start, p.end))) || turns(Copy(p.begin, stop)))) break;
            edits.push_back({stop, start - stop, between});
            const size_t caret = stop + between.size();
            Apply(std::move(edits), caret);
            return;
        }
    }
    if (between == "<br>") {
        std::vector<doc::InlineSpan> before = Spans(p, p.at.at, caret_.at), after = Spans(p, caret_.at, p.textEnd);
        doc::InlineSpan line;
        line.text = between;
        line.raw = true;
        before.push_back(std::move(line));
        size_t caret = 0;
        const std::string text = Written(std::move(before), std::move(after), p, caret);
        const size_t behind = text.find(between, caret);
        Apply({{p.begin, p.end - p.begin, text}}, p.begin + (behind != std::string::npos ? behind + between.size() : caret));
        return;
    }
    const std::vector<doc::InlineSpan> rest = Spans(p, caret_.at, p.textEnd);
    std::string head = Written(Spans(p, p.at.at, caret_.at), p), tail = Written(rest, p.caption, tailPlace);
    if (!p.cell && tail.find('\n') != std::string::npos && Blocks(p, tail)) tail = Written(OnOneLine(rest), p.caption, tailPlace);
    if (!p.cell) {
        head = TrimmedEnd(std::move(head));
        if (turns(head)) head = head.find('\n') != std::string::npos ? OneLine(head) : "\\" + head;
        tail = NoCaption(tail.substr(std::min(tail.find_first_not_of(' '), tail.size())), p);
        if (p.followed && Blocks(p, tail) && Punctuation(tail[0])) tail.insert(0, "\\");
    }
    const size_t caret = p.begin + head.size() + between.size();
    edits.push_back({p.begin, p.end - p.begin, head + between + tail});
    Apply(std::move(edits), caret);
}

void PageEditor::EnterNow(bool soft) {
    if (editor_.HasSelection() && EraseSelection()) {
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
    if (p.caption != Caption::None) {
        // One paragraph; below a figure's the text goes on.
        if (p.caption != Caption::Figure || caret_.at != p.textEnd) return;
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
        // At the start of its text the new item comes above it.
        const bool above = !p.led && caret_.at <= FirstAt(caret_);
        const std::string lead = p.prefix.substr(0, prefix.quoteEnd + prefix.indent);
        std::string marker = lead;
        if (prefix.ordered) marker += std::to_string(prefix.number + (above ? 0 : 1));
        marker += prefix.bullet;
        marker += ' ';
        if (prefix.task) marker += "[ ] ";
        marker = above ? marker + "\n" : "\n" + marker;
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
    if (heading && caret_.at == p.at.at) {
        // Above it.
        Apply({{p.lineStart, 0, continuation + "\n" + TrimmedEnd(continuation) + "\n"}}, p.begin + 2 * continuation.size() + 2 - (continuation.size() - TrimmedEnd(continuation).size()));
        return;
    }
    if (heading) {
        // What is behind the caret becomes a paragraph: the marks that end the heading's line, or the line under
        // it, go with the text before it.
        const size_t line = LineEnd(p.end);
        std::vector<Replacement> edits;
        if (p.prefix.find('#') != std::string::npos) {
            // Set off from a line right below, which went for itself under a heading.
            const bool below = line < editor_.Buffer().Size() && !AllBlank(Copy(line + 1, LineEnd(line + 1)));
            if (line > p.end || below) edits.push_back({p.end, line - p.end, below ? "\n" + TrimmedEnd(continuation) : std::string()});
        } else if (line < editor_.Buffer().Size()) {
            const size_t under = LineEnd(line + 1);
            between = Copy(line, under) + between;
            edits.push_back({p.end, under - p.end, ""});
        }
        between.insert(0, p.label);   // its name stays with it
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
// references are read otherwise. `anew`: whether it is not what stands there.
std::string PageEditor::ContentIn(const Paragraph& p, doc::InlinePlace place, bool& anew) const {
    std::string content = Copy(p.begin, p.end);
    anew = p.Place() != place && ((place == doc::InlinePlace::Line && StartsBlock(content)) ||
                                  Plain(Shown(OneLine(content), place)) != Plain(TextOf(p, p.at.at, p.textEnd)));
    return anew ? Written(Spans(p, p.at.at, p.textEnd), Caption::None, place) : content;
}

// Takes the list marker, the heading's or a quote's off a paragraph; false when it has none.
bool PageEditor::RemoveMarker(const Paragraph& p) {
    if (p.led) return false;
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
        std::string content = ContentIn(p, doc::InlinePlace::Line, anew);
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
    const bool names = first.named || second.named || first.caption != Caption::None || second.caption != Caption::None;
    if (first.cell || second.cell || first.code != second.code || role == doc::Role::Figure || second.style->role == doc::Role::Figure || names) {
        // An empty paragraph beside them goes, else the caret only moves over.
        if (second.empty && !second.cell && !second.code && second.caption == Caption::None) {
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
    if (!first.code && Plain(Shown(OneLine(head + tail), first.Place())) != Plain(Shown(OneLine(head), first.Place()) + Shown(OneLine(tail), second.Place()))) {
        size_t caret = 0;
        std::string text = Written(Spans(first, first.at.at, first.textEnd), Spans(second, second.at.at, second.textEnd), first, caret);
        if (role == doc::Role::Heading) text = OneLine(text);
        const size_t shift = edits.empty() ? 0 : edits[0].text.size();
        edits.push_back({first.begin, EndOf(second) - first.begin, text + first.label});
        Apply(std::move(edits), first.begin + shift + std::min(caret, text.size()));
        return;
    }
    const size_t shift = edits.empty() ? 0 : edits[0].text.size();
    edits.push_back({first.end, EndOf(second) - first.end, tail + first.label});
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
        if (at > from && Blank(editor_.Buffer().At(at - 1))) {
            Apply({{at - 1, 1, ""}}, at - 1);
            return;
        }
    }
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
    if (p.caption == Caption::None && RemoveMarker(p)) return;
    if (!PreviousParagraph(caret_, other) || !Find(other, q)) return;
    Join(q, p);
}

// Takes the selected text out before something takes its place; false when nothing was to take, and the
// selection ends at the caret.
bool PageEditor::EraseSelection() {
    Position begin, end;
    if (Selection(begin, end)) EraseRange(begin, end);
    if (!Current()) return true;
    editor_.Select(editor_.Caret(), editor_.Caret());
    Take();
    return false;
}

// Takes [from, to) of the page's text out of the document.
void PageEditor::EraseRange(const Position& from, const Position& to) {
    Paragraph a, b;
    if (!Find(from, a) || !Find(to, b)) return;
    if (from.part == to.part && from.paragraph == to.paragraph) {
        size_t begin = 0, end = 0;
        if (!map_->SourceRange(from, to.at, begin, end)) return;
        if (a.code) {
            Apply({{begin, end - begin, ""}}, begin);
            return;
        }
        const std::string wanted = Plain(TextOf(a, a.at.at, from.at) + TextOf(a, to.at, a.textEnd));
        // The simplest edit that shows it: the text alone, with the delimiters that would be left without text,
        // or the paragraph written anew.
        const bool startedBlock = StartsBlock(OneLine(Copy(a.begin, a.end)));
        // A '-' that is left alone is an item with a space behind it, or below another item.
        const bool plain = !a.cell && a.caption == Caption::None && a.style->role != doc::Role::Heading;
        const auto dash = [&](std::string_view line) { return plain && LoneDash(line) && (BelowItem(a) || a.end < LineEnd(a.end)); };
        if (wanted.empty() && begin > a.begin) {
            // Nothing is left to show: no delimiters stay either.
            const std::string rest = Copy(a.begin, begin) + Copy(end, a.end);
            if (rest.find('$') == std::string::npos && rest.find("![") == std::string::npos) {
                begin = a.begin;
                end = a.end;
            }
        }
        for (int widen = 0; widen < 8; widen++) {
            const std::string head = Copy(a.begin, begin), tail = Copy(end, a.end);
            const std::string line = OneLine(head + tail);
            // A link or an element left without text shows nothing, but is there.
            const bool hollow = !head.empty() && ((head.back() == '[' && tail.compare(0, 2, "](") == 0) || (head.back() == '>' && tail.compare(0, 2, "</") == 0));
            const bool stands = Holds(a.caption, line) && (startedBlock || a.cell || a.caption != Caption::None || (!Blocks(a, head + tail) && !dash(line)));
            if (!hollow && Balanced(Copy(begin, end)) && Plain(Shown(line, a.Place())) == wanted && stands) {
                // An emptied heading's closing marks, or the line under it, would be text.
                if (a.style->role == doc::Role::Heading && AllBlank(line) && a.label.empty()) end = std::max(end, EndOf(a));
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
        size_t caret = 0;
        std::vector<doc::InlineSpan> before = Spans(a, a.at.at, from.at), after = Spans(a, to.at, a.textEnd);
        std::string text = Written(before, after, a, caret);
        if (text.find('\n') != std::string::npos && Blocks(a, text)) text = Written(OnOneLine(std::move(before)), OnOneLine(std::move(after)), a, caret);
        if (dash(text) || (a.followed && Blocks(a, text) && Punctuation(text[0]))) {
            text.insert(0, "\\");
            caret++;
        }
        Apply({{a.begin, a.end - a.begin, text}}, a.begin + caret);
        return;
    }

    // From a paragraph's start on: the lines before the last one go, and that stays what it is.
    const auto stays = [](const Paragraph& p) { return p.cell || p.code || p.named || p.led || p.followed || p.caption != Caption::None; };
    const bool apart = stays(a) || stays(b);
    if (!apart && from.at <= FirstAt(from) && b.lineStart >= a.lineStart) {
        if (to.at <= FirstAt(to)) {
            Apply({{a.lineStart, b.lineStart - a.lineStart, ""}}, a.lineStart + b.prefix.size());
            return;
        }
        const std::string wanted = Plain(TextOf(b, to.at, b.textEnd));
        if (wanted.empty()) {
            Apply({{a.lineStart, EndOf(b) - a.lineStart, ""}}, a.lineStart);
            return;
        }
        size_t tailAt = b.end, tailEnd = b.end;
        map_->SourceRange(to, b.textEnd, tailAt, tailEnd);
        std::string tail = Copy(tailAt, b.end);
        if (!Balanced(tail) || Plain(Shown(OneLine(tail), b.Place())) != wanted || StartsBlock(tail)) tail = Written(Spans(b, to.at, b.textEnd), b);
        Apply({{a.lineStart, b.end - a.lineStart, b.prefix + tail}}, a.lineStart + b.prefix.size());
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
            const bool any = map_->SourceRange(at, stop, begin, end) && !TakesPicture(at, to);
            const bool whole = at.at == p.at.at && !last && !p.cell && !p.code && !p.led && !p.followed && !(at == from) &&
                               (p.caption == Caption::None || p.caption == Caption::Line) &&
                               (any || p.style->role != doc::Role::Figure);
            if (whole) {
                begin = p.lineStart;
                end = std::min(LineEnd(p.end) + 1, editor_.Buffer().Size());
            } else if (size_t mark = 0; p.code && !last && !(at == from) && !AtFence(p, mark)) {
                begin = p.lineStart;   // a line of code with its end
                end = std::min(LineEnd(p.end) + 1, editor_.Buffer().Size());
            }
            std::string left;
            if (any && !whole && !p.code) {
                // What stays of it, read as the page has it.
                const std::string wanted = Plain(TextOf(p, p.at.at, at.at) + TextOf(p, stop, p.textEnd));
                const std::string line = Copy(p.begin, begin) + Copy(end, p.end);
                if (wanted.empty() || !Balanced(Copy(begin, end)) || Plain(Shown(OneLine(line), p.Place())) != wanted || !Holds(p.caption, line)) {
                    size_t split = 0;
                    if (!wanted.empty()) left = Written(Spans(p, p.at.at, at.at), Spans(p, stop, p.textEnd), p, split);
                    begin = p.begin;
                    end = p.end;
                    if (at == from) {
                        caret = begin;
                        into = split;
                    }
                }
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
    std::string tail = Copy(tailAt, b.end);
    const bool flat = a.style->role == doc::Role::Heading;
    if (flat) tail = OneLine(tail);
    const std::string wanted = Plain(TextOf(a, a.at.at, from.at) + TextOf(b, to.at, b.textEnd));
    const std::string line = OneLine(head + tail);
    if (Balanced(line) && Plain(Shown(line, a.Place())) == wanted && !StartsBlock(line)) {
        const size_t begin = a.begin + head.size();
        Apply({{begin, EndOf(b) - begin, tail + a.label}}, begin);
        return;
    }
    size_t caret = 0;
    std::string text = Written(Spans(a, a.at.at, from.at), Spans(b, to.at, b.textEnd), a, caret);
    if (flat) text = OneLine(text);
    Apply({{a.begin, EndOf(b) - a.begin, text + a.label}}, a.begin + std::min(caret, text.size()));
}

// Whether taking what is selected up to `to` would take the words of a caption with its picture, though some of
// them are not selected.
bool PageEditor::TakesPicture(const Position& picture, const Position& to) const {
    Position next;
    Paragraph caption;
    if (map_->Of().flow->styles->paragraphs[map_->ParagraphOf(picture).style].role != doc::Role::Figure) return false;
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
        const bool found = Find(at, p), inCell = found && p.cell;
        if (!first) text += cell && inCell ? '\t' : '\n';
        // Text without a place, of HTML, may go; what the engine made of names, a no-break space in it, may not.
        const std::string shown(map_->ChunkOf(at).Text(at.at, last ? end.at : paragraph.textEnd));
        if (found || (!shown.empty() && shown.find("\xC2\xA0") == std::string::npos)) {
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
    if (editor_.HasSelection() && EraseSelection()) {
        Again(std::move(text), Event::Kind::Paste);
        return;
    }
    Paragraph p;
    if (!Find(caret_, p)) return;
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
        const std::string pasted = lines("\n" + (AllBlank(p.prefix) || p.prefix.find('>') != std::string::npos ? p.prefix : std::string()));
        Apply({{at, 0, pasted}}, at + pasted.size());
        return;
    }
    if (own && !copiedCode_ && (copiedMarkdown_.empty() || p.cell || p.caption != Caption::None)) {
        if (!copiedSpans_.empty()) PasteSpans(p, copiedSpans_);
        return;
    }
    if (p.caption != Caption::None || (inCode_ && text.find('\n') == std::string::npos)) {
        // As it is: within a word of code it is code, in a caption one line.
        std::replace(text.begin(), text.end(), '\n', ' ');
        std::vector<doc::InlineSpan> plain(1);
        plain[0].text = std::move(text);
        PasteSpans(p, std::move(plain));
        return;
    }
    if (p.cell) {
        // One line of it, its bars as text.
        text = lines("<br>");
        for (size_t bar = text.find('|'); bar != std::string::npos; bar = text.find('|', bar + 2)) {
            if (bar == 0 || text[bar - 1] != '\\') text.insert(bar, "\\");
        }
        Apply({{at, 0, text}}, at + text.size());
        return;
    }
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
    if (text.find('\n') == std::string::npos) {
        Apply({{at, 0, text}}, at + text.size());
        return;
    }
    PasteBlocks(p, text);
}

// Text in its styles at the caret: as it is where that shows it, else with the paragraph written anew.
void PageEditor::PasteSpans(const Paragraph& p, std::vector<doc::InlineSpan> copied) {
    const size_t at = std::clamp(editor_.Caret(), p.begin, p.end);
    if (inCode_) {
        for (doc::InlineSpan& span : copied) span.code = !span.raw;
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
    const std::string pasted = doc::InlineMarkdown(Placed(copied, p.caption, within), within, obsidian_);
    const std::string before = OneLine(Copy(p.begin, at)), after = OneLine(Copy(at, p.end));
    if (!pasted.empty() && !p.empty && !inCode_ && !StartsBlock(before + pasted + after) && Holds(p.caption, before + pasted + after)) {
        std::string wanted = Shown(before + std::string(kStand) + after, p.Place());
        const size_t stand = wanted.find(kStand);
        if (stand != std::string::npos) wanted.replace(stand, kStand.size(), Shown(pasted, p.Place()));
        if (stand != std::string::npos && Shown(before + pasted + after, p.Place()) == wanted) {
            Apply({{at, 0, pasted}}, at + pasted.size());
            return;
        }
    }
    std::vector<doc::InlineSpan> spans, rest;
    if (!p.empty) {
        spans = Spans(p, p.at.at, caret_.at);
        rest = Spans(p, caret_.at, p.textEnd);
    }
    spans.insert(spans.end(), copied.begin(), copied.end());
    size_t caret = 0;
    const std::string text = Written(std::move(spans), std::move(rest), p, caret);
    Apply({{p.begin, p.end - p.begin, text}}, p.begin + caret);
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
    const bool atStart = caret_.at == p.at.at, atEnd = caret_.at == p.textEnd;
    bool fence = false;
    for (const std::string_view line : lines) {
        const size_t mark = line.find_first_not_of(" \t");
        if (mark != std::string_view::npos && (line.compare(mark, 3, "```") == 0 || line.compare(mark, 3, "~~~") == 0)) fence = !fence;
    }
    // The last line takes the text after it when it ends in text of its own.
    const std::string_view last = lines.back();
    const ui::markdown::LinePrefix lastPrefix = ui::markdown::ParseLinePrefix(last);
    const std::string_view lastText = last.substr(lastPrefix.markerEnd);
    const bool open = !fence && (lastPrefix.list || lastPrefix.quote || !StartsBlock(lastText) || lastText[0] == '#');

    const auto joined = [&](const std::string& lead) {
        std::string all;
        for (size_t i = 0; i < lines.size(); i++) {
            if (i > 0) all += '\n';
            all += AllBlank(lines[i]) ? TrimmedEnd(lead) : lead + std::string(lines[i]);
        }
        return all;
    };
    if (atStart && !p.empty) {
        // Above the paragraph, which goes on behind the last line of text, in that one's block if it has one.
        // A last line that is an item takes the place of the paragraph's own marker: as deep in the text as that is here.
        const size_t deep = open && lines.size() > 1 && lastPrefix.list ? lastPrefix.indent : 0;
        const std::string lead = p.prefix.substr(0, prefix.quoteEnd) + std::string(prefix.list ? prefix.indent - std::min(prefix.indent, deep) : 0, ' ');
        std::string above;
        size_t caret = 0;
        if (open && lines.size() > 1) {
            const std::string end(lines.back());
            lines.pop_back();
            const bool marked = lastPrefix.list || lastPrefix.quote || StartsBlock(lastText);
            above = joined(lead) + "\n" + (marked ? lead : p.prefix) + end;
            caret = above.size();
        } else {
            above = joined(lead) + "\n" + TrimmedEnd(lead) + "\n" + p.prefix;
            caret = above.size();
        }
        Apply({{p.lineStart, p.begin - p.lineStart, above}}, p.lineStart + caret);
        return;
    }

    std::string between;
    std::string_view first = lines.front();
    if (p.empty) {
        // In an item or a heading there is a marker already.
        const ui::markdown::LinePrefix own = ui::markdown::ParseLinePrefix(first);
        if (prefix.list && own.list) first.remove_prefix(own.markerEnd);
        between += first;
    } else if (StartsBlock(first)) {
        between += blank + container + std::string(first);
    } else {
        between += first;
    }
    for (size_t i = 1; i < lines.size(); i++) {
        between += '\n';
        between += AllBlank(lines[i]) ? TrimmedEnd(container) : container + std::string(lines[i]);
    }
    if (!atEnd && !p.empty && !open) between += blank + container;
    const size_t line = LineEnd(p.end);
    if (atEnd && !open && line < editor_.Buffer().Size() && !AllBlank(Copy(line + 1, LineEnd(line + 1)))) between += "\n" + TrimmedEnd(container);
    SplitAt(p, between);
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
    };
    std::vector<Part> parts;
    for (Position at = begin;;) {
        Paragraph p;
        const bool last = at.part == end.part && at.paragraph == end.paragraph;
        if (Find(at, p) && p.styled) {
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
        const std::string shown = Plain(Shown(OneLine(head + middle + tail), part.p.Place()));
        const std::string open = Delimiter(style, false), close = Delimiter(style, true);
        std::vector<Replacement> made;
        size_t first = 0, last = 0;   // the text's new place
        // Around it, when it has no styles of its own there; off again when the delimiters lie around it.
        const bool bare = middle.find_first_of("*_~`<[") == std::string::npos;
        const auto keeps = [&](const std::string& line) { return Plain(Shown(OneLine(line), part.p.Place())) == shown && Holds(part.p.caption, line); };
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

void PageEditor::SetNow(Block block) {
    Position begin, end;
    if (!Selection(begin, end)) begin = end = caret_;
    if (!begin.Valid()) return;
    std::vector<Paragraph> paragraphs;
    for (Position at = begin;;) {
        Paragraph p;
        const bool last = at.part == end.part && at.paragraph == end.paragraph;
        if (!Find(at, p) || p.led || p.followed || p.caption != Caption::None) return;   // a caption stays with what it belongs to
        if (p.named && (block == Block::Code || (block >= Block::Heading1 && block <= Block::Heading6))) return;
        if (!p.cell && p.style->role != doc::Role::Rule && p.style->role != doc::Role::Figure) paragraphs.push_back(std::move(p));
        Position next;
        if (last || !NextParagraph(at, next) || end < next) break;
        at = next;
    }
    if (paragraphs.empty()) return;
    // What lies between them and is none of them, a table, a picture, a page break, is not to go.
    for (size_t i = 1; i < paragraphs.size(); i++) {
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
        const bool heading = block >= Block::Heading1 && block <= Block::Heading6;
        const doc::InlinePlace place = heading ? doc::InlinePlace::Heading : doc::InlinePlace::Line;
        bool anew = code;
        if (block == Block::Code) {
            content = std::string(map_->ChunkOf(p.at).Text(p.at.at, p.textEnd));
        } else if (code) {
            std::vector<doc::InlineSpan> spans(1);
            spans[0].text = std::string(map_->ChunkOf(p.at).Text(p.at.at, p.textEnd));
            content = Written(spans, p);
        } else {
            content = ContentIn(p, place, anew);
            if (!heading && LoneDash(content)) {
                content = "\\-";   // no item
                anew = true;
            }
        }
        for (size_t ghost = content.find(kGhost); ghost != std::string::npos; ghost = content.find(kGhost)) content.erase(ghost, kGhost.size());
        const bool here = source >= p.begin && source <= p.end;
        size_t in = here ? source - p.begin : 0;
        if (here && (block == Block::Code || anew)) {
            const size_t shown = caret_.part == p.at.part && caret_.paragraph == p.at.paragraph ? caret_.at - p.at.at : 0;
            in = block == Block::Code ? shown : BehindLetters(content, Letters(map_->ChunkOf(p.at).Text(p.at.at, p.at.at + static_cast<uint32_t>(shown))).size(), doc::InlinePlace::Line);
        }
        // Its lines go on in the new container; a heading has only one.
        if (content.find('\n') != std::string::npos) {
            if (heading) {
                in = OneLine(content.substr(0, std::min(in, content.size()))).size();
                content = OneLine(content);
            } else {
                std::string lines;
                const size_t old = Continuation(p.prefix).size(), was = in;
                for (size_t at = 0; at < content.size(); at++) {
                    if (at <= was) in = lines.size();
                    lines += content[at];
                    if (content[at] != '\n') continue;
                    lines += rest;
                    size_t skip = 0;
                    while (skip < old && at + 1 < content.size() && (Blank(content[at + 1]) || content[at + 1] == '>')) {
                        at++;
                        skip++;
                    }
                }
                if (was >= content.size()) in = lines.size();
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
        if (here) caret = text.size() + std::min(in, content.size());
        text += content;
        if (heading) text += p.label;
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
