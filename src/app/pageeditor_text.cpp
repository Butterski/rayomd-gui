// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include "core/dialect.h"
#include "core/inline_trace.h"
#include "core/label.h"
#include "core/markdown_parser.h"
#include "doc/references.h"
#include "ui/markdownnames.h"

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace rgui {

using doc::kNone;
using doc::kNoSource;
using namespace pagemarkdown;

// ---- what Markdown shows ------------------------------------------------------------------------------------

// What a paragraph's or a cell's content shows.
std::string PageEditor::Shown(std::string_view content, doc::InlinePlace place) const {
    const doc::ReferenceWriter* const references = map_ ? map_->References() : nullptr;
    std::string converted;
    if (obsidian_ && TinyPdf::Internal::RewriteObsidian(content, converted)) content = converted;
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
    if (obsidian_ && !p.cell && p.caption == Caption::None) content = content.substr(0, BlockNameOf(content));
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
    const std::string marks = obsidian_ ? DialectMarks(line) : std::string();
    for (size_t at = marks.empty() ? std::string::npos : line.find("[["); at != std::string::npos; at = line.find("[[", at + 2)) {
        // What is a mark elsewhere is a letter in a note's name.
        for (size_t i = marks[at] != 0 ? marks.find('\0', at) : line.size(); i < line.size() && marks[i] == 0; i++) {
            if (line[i] == '*' || line[i] == '_' || line[i] == '^') line[i] = 'x';
        }
    }
    std::string text;
    std::vector<TinyPdf::Internal::InlinePiece> pieces;
    std::unordered_map<std::string, int> notes;   // a reference to one is one thing
    for (size_t at = line.find("[^"); at != std::string::npos; at = line.find("[^", at + 2)) {
        if (obsidian_ && at > 0 && line[at - 1] == '[') continue;   // the name of a note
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
        if (!piece.copied && (source[0] == '$' || IsPicture(source) || (source.size() > 2 && source.compare(0, 2, "\\(") == 0) || IsNote(source))) {
            seen += doc::kObjectBytes;   // one thing of the page
            if (seen >= letters) return piece.from + piece.size;
            continue;
        }
        for (uint32_t i = 0; i < piece.length; i++) {
            if (text[piece.at + i] == ' ' || (piece.copied && !marks.empty() && marks[piece.from + i] != 0) || ++seen < letters) continue;
            size_t behind = piece.copied ? piece.from + i + 1 : piece.from + piece.size;
            while (behind < line.size() && (static_cast<unsigned char>(line[behind]) & 0xC0) == 0x80) behind++;   // never within a letter
            return !marks.empty() && behind < line.size() && marks[behind] != 0 && line[behind] == ']' ? behind + 2 : behind;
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

bool PageEditor::IsNoteLink(const doc::InlineSpan& span) {
    return span.raw && (span.text.compare(0, 2, "[[") == 0 || span.text.compare(0, 3, "![[") == 0);
}

bool PageEditor::IsReference(const doc::InlineSpan& span) {
    if (!span.raw || span.text.size() < 2) return false;
    return span.text[0] == '@' || (span.text[0] == '[' && span.text[1] != '^' && span.text[1] != '[' && span.text.find('@') != std::string::npos);
}

// One of the texts that Placed writes, and what is around it, by which its signs are written.
struct PageEditor::Placing {
    const std::vector<doc::InlineSpan>& spans;
    Caption caption = Caption::None;
    doc::InlinePlace place = doc::InlinePlace::Line;
    bool part = false;          // of a sentence, in the rest of which a mark could end
    size_t k = 0;               // which of the spans
    bool before = false;        // a reference or a picture is behind
    std::string words{};        // it behind what is written before it from the last "{" on, where a name would begin
    size_t start = 0;           // where it begins in `words`
    size_t brace = 0;           // and where the last "{" up to the sign is; npos without one
    std::vector<TinyPdf::Internal::InlinePiece> pieces{};   // it as references are looked for in it
};

std::vector<doc::InlineSpan> PageEditor::Placed(const std::vector<doc::InlineSpan>& all, Caption caption, doc::InlinePlace place, bool part) const {
    std::vector<doc::InlineSpan> spans;   // as long as they look alike, for names that lie in two
    for (const doc::InlineSpan& span : all) {
        if (!spans.empty() && Alike(spans.back(), span)) spans.back().text += span.text;
        else spans.push_back(span);
    }
    const doc::ReferenceWriter* const references = map_ ? map_->References() : nullptr;
    const auto link = std::find_if(spans.rbegin(), spans.rend(), [](const doc::InlineSpan& span) { return IsReference(span) || ShowsPicture(span); });
    const size_t beforeLinks = static_cast<size_t>(spans.rend() - link);   // that many spans, up to the last reference or picture
    std::vector<doc::InlineSpan> out;
    out.reserve(spans.size());
    Placing one{spans, caption, place, part};
    for (size_t k = 0; k < spans.size(); k++) {
        if (spans[k].raw) {
            out.push_back(spans[k]);
            if (IsReference(spans[k])) out.back().text = ReferenceAt(spans, k, place);
            continue;
        }
        const std::string& text = spans[k].text;
        one.k = k;
        one.words.clear();
        for (size_t from = out.size(); from > 0 && one.words.size() < 64;) one.words.insert(0, out[--from].text);
        one.words.erase(0, std::min(one.words.rfind('{'), one.words.size()));
        one.brace = one.words.empty() ? std::string::npos : 0;
        one.start = one.words.size();
        one.words += text;
        one.before = k < beforeLinks;
        one.pieces.clear();
        if (references && text.find('@') != std::string::npos) {
            std::string read = text;
            if (part || one.before || caption == Caption::Figure) std::replace(read.begin(), read.end(), '[', '(');   // which are escaped
            references->Write(read, true, &one.pieces);
        }
        // The signs that need more than the writer gives them go in as Markdown, in the style of what is around them, as "\\@"
        // is read with the name behind it.
        doc::InlineSpan like = spans[k];
        like.text.clear();
        if (caption == Caption::Fence) like.code = false;
        const auto add = [&](std::string written, bool raw) {
            out.push_back(like);
            out.back().raw = raw;
            out.back().text = std::move(written);
        };
        size_t from = 0;
        for (size_t at = 0; at < text.size() && !like.code; at++) {
            if (text[at] == '{') one.brace = one.start + at;
            std::string written = SignAt(one, at);
            if (written.empty()) continue;
            if (at > from) add(text.substr(from, at - from), false);
            add(std::move(written), true);
            from = at + 1;
        }
        if (text.size() > from) add(text.substr(from), false);
    }
    return out;
}

// The reference `spans[k]` as it is written between what is beside it, but for what a link's bracket stands before.
std::string PageEditor::ReferenceAt(const std::vector<doc::InlineSpan>& spans, size_t k, doc::InlinePlace place) {
    const auto edge = [&](size_t i) {
        return i < spans.size() && !IsReference(spans[i]) && (place == doc::InlinePlace::Heading || spans[i].link == spans[k].link) ? spans[i].text : std::string();
    };
    std::string behind = edge(k + 1);
    for (size_t next = k + 2; next < spans.size() && behind.size() < 64; next++) {
        const std::string more = edge(next);
        if (more.empty()) break;
        behind += more;
    }
    return ui::markdown::ReferenceBetween(spans[k].text, k == 0 ? std::string() : IsReference(spans[k - 1]) ? spans[k - 1].text : edge(k - 1), behind);
}

// How the sign at `at` of a text is written where the writer of inline Markdown would not do; empty where it does.
std::string PageEditor::SignAt(const Placing& one, size_t at) const {
    namespace engine = TinyPdf::Internal;
    const std::string& text = one.spans[one.k].text;
    const bool linked = !one.spans[one.k].link.empty(), figure = one.caption == Caption::Figure, closed = at > 0 && text[at - 1] == ']';
    const char c = text[at];
    if (linked && text.compare(at, 2, "[^") == 0) return "&#91;";   // no note
    if (one.part && linked && c == '[') return "&#91;";
    if (one.part && linked && c == ']') return kBracket;
    if (one.part && std::string_view(obsidian_ ? "[]`*_~$<\\^" : "[]`*_~$<\\").find(c) != std::string_view::npos) return Backslashed(c);
    switch (c) {
    case '(': {   // no link's target
        const doc::InlineSpan* const last = at == 0 && one.k > 0 ? &one.spans[one.k - 1] : nullptr;
        return (one.part && closed) || (last && (IsReference(*last) || (last->raw && last->text.compare(0, 2, "[^") == 0))) ? "&#40;" : "";
    }
    case '!':   // nor is the note embedded, for which a backslash is no help
        return at + 1 == text.size() && one.k + 1 < one.spans.size() && IsNoteLink(one.spans[one.k + 1]) ? "&#33;" : "";
    case '[': return one.before || figure ? "\\[" : "";   // the link a reference becomes would begin there
    case ']': return figure && (at + 1 == text.size() || text[at + 1] == '(') ? kBracket : "";
    case ':': return figure && closed ? "&#58;" : "";
    case '\\': return figure ? "\\\\" : "";
    case '"': return one.caption == Caption::Fence ? Backslashed('"') : "";
    case '`': return one.caption == Caption::Fence ? kBacktick : "";
    case '}': {
        const auto names = [&](size_t end) { return engine::LabelAt(std::string_view(one.words).substr(0, one.start + end), one.brace).end == one.start + end; };
        return names(at + 1) || (at > 0 && text[at - 1] == '}' && names(at)) ? std::string(kBrace) : std::string();
    }
    case '@': {
        const auto taken = [&](const engine::InlinePiece& piece) { return !piece.copied && piece.from <= at && at < size_t(piece.from) + piece.size; };
        if (std::none_of(one.pieces.begin(), one.pieces.end(), taken)) return {};
        return std::string(one.place == doc::InlinePlace::Heading ? kHeadingSign : kSign);
    }
    default: return {};
    }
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

// Where a paragraph ends with the marks that end a heading's line, or the line under it.
size_t PageEditor::EndOf(const Paragraph& p) const {
    if (p.style->role != doc::Role::Heading) return p.end;
    const size_t line = LineEnd(p.end);
    if (p.prefix.find('#') != std::string::npos || line >= editor_.Buffer().Size()) return line;
    return LineEnd(line + 1);
}

// The page's own text [from, to) of a paragraph, without what the document does not have; a missing picture as one
// that is there, and each reference to a note as the first.
std::string PageEditor::TextOf(const Paragraph& p, uint32_t from, uint32_t to) const {
    std::string out;
    const doc::Chunk& chunk = map_->ChunkOf(p.at);
    const doc::Paragraph& paragraph = map_->ParagraphOf(p.at);
    for (uint32_t i = paragraph.pieceBegin; i < paragraph.pieceEnd; i++) {
        const doc::Piece& piece = chunk.pieces[i];
        const uint32_t begin = std::max(piece.begin, from), end = std::min(piece.end, to);
        if (begin >= end) continue;
        const bool same = i > paragraph.pieceBegin && !piece.copied && !chunk.pieces[i - 1].copied && chunk.pieces[i - 1].source == piece.source;
        if (const std::string source = PieceSource(p, piece); IsPicture(source) || IsFormula(source) || IsNote(source)) out.append(doc::kObject, same ? 0 : doc::kObjectBytes);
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

// What lies between the pieces of a paragraph's text in its Markdown, each vector by piece.
struct PageEditor::Gaps {
    // A link to a note, "[[note|words]]", as it is written and its words on the page: it is one with those.
    struct Note {
        size_t begin = 0, end = 0;
        uint32_t from = 0, to = 0;
    };
    std::vector<std::string> links;     // the targets of links as they are written, which the page has only of those that lead somewhere
    std::vector<std::vector<doc::InlineSpan>> hidden;   // what shows nothing before each, and behind the last one
    std::vector<Note> notes;            // the first is none
    std::vector<size_t> note;           // which of them
};

// `marks`: as Spans has it.
PageEditor::Gaps PageEditor::ReadGaps(const Paragraph& p, bool marks) const {
    const doc::Chunk& chunk = map_->ChunkOf(p.at);
    const doc::Paragraph& paragraph = map_->ParagraphOf(p.at);
    const uint32_t pieces = paragraph.pieceEnd - paragraph.pieceBegin;
    Gaps gaps;
    gaps.links.resize(pieces);
    gaps.hidden.resize(pieces + 1);
    gaps.notes.resize(1);
    gaps.note.resize(pieces, 0);
    int anchors = 0;
    size_t open = std::string::npos, last = p.begin;   // the piece a link's bracket is before, and the end of the last one
    for (uint32_t k = 0; k <= pieces; k++) {
        size_t begin = p.end, end = p.end;
        if (k < pieces) {
            const doc::Piece& piece = chunk.pieces[paragraph.pieceBegin + k];
            if (!map_->SourceRange({p.at.part, p.at.paragraph, piece.begin}, piece.end, begin, end)) continue;
        }
        std::string gap = Copy(last, std::max(last, begin));
        last = end;
        if (marks) {
            if (!AllBlank(gap)) gaps.hidden[k].push_back(RawSpan(std::move(gap)));
            continue;
        }
        if (obsidian_ && k < pieces) FindNote(p, k, gap, begin, gaps);
        gaps.hidden[k] = Hidden(gap, anchors);
        if (obsidian_) HideDialect(gap, k == pieces, gaps.hidden[k]);
        // "[" and "](target)" lie around the pieces of a link's text.
        const size_t close = gap.find("](");
        if (close != std::string::npos && open != std::string::npos) {
            int depth = 1;
            size_t stop = close + 2;
            for (; stop < gap.size() && depth > 0; stop++) depth += gap[stop] == '(' ? 1 : gap[stop] == ')' ? -1 : 0;
            if (depth == 0) {
                for (size_t i = open; i < k; i++) gaps.links[i] = gap.substr(close + 2, stop - close - 3);
            }
            open = std::string::npos;
        }
        const size_t bracket = gap.find('[', close == std::string::npos ? 0 : close + 2);
        if (bracket != std::string::npos && (bracket == 0 || gap[bracket - 1] != '!')) open = k;
    }
    return gaps;
}

// Which link to a note piece `k` of a paragraph is in, which is written at `begin` behind `gap`.
void PageEditor::FindNote(const Paragraph& p, uint32_t k, const std::string& gap, size_t begin, Gaps& gaps) const {
    const doc::Chunk& chunk = map_->ChunkOf(p.at);
    const doc::Piece& piece = chunk.pieces[map_->ParagraphOf(p.at).pieceBegin + k];
    if (const size_t mark = gap.rfind("[["); mark != std::string::npos && gap.find("]]", mark) == std::string::npos) {
        const bool embeds = mark > 0 && gap[mark - 1] == '!' && (mark == 1 || gap[mark - 2] != '\\');
        const std::string rest = Copy(begin, LineEnd(begin));
        if (const size_t close = rest.find("]]"); close != std::string::npos) gaps.notes.push_back({begin - gap.size() + mark - (embeds ? 1 : 0), begin + close + 2, piece.begin, piece.end});
    }
    Gaps::Note& note = gaps.notes.back();
    if (begin >= note.end) return;
    gaps.note[k] = gaps.notes.size() - 1;
    constexpr uint32_t ghost = kGhost.size();   // no word of it
    note.to = piece.end - (piece.end - piece.begin >= ghost && chunk.Text(piece.end - ghost, piece.end) == kGhost ? ghost : 0);
}

// Takes from `gap` into `hidden` what shows nothing in Obsidian's dialect: words between "%%", and the name a paragraph ends with.
void PageEditor::HideDialect(std::string& gap, bool last, std::vector<doc::InlineSpan>& hidden) {
    const auto keep = [&](size_t mark, size_t until) {
        hidden.push_back(RawSpan(gap.substr(mark, until - mark)));
        gap.erase(mark, until - mark);
    };
    for (size_t mark = gap.find("%%"), close; mark != std::string::npos && (close = gap.find("%%", mark + 2)) != std::string::npos; mark = gap.find("%%", mark)) keep(mark, close + 2);
    if (const size_t name = gap.rfind(" ^"); last && name != std::string::npos) keep(name, gap.size());
}

// The target of a run's link that is not written around it: one by a reference; an address that stands for itself links
// itself again, and one within the document is a reference's, which the engine made.
std::string_view PageEditor::TargetOf(const doc::Chunk& chunk, const doc::Run& run) {
    if (run.link == kNone) return {};
    const doc::Link& link = chunk.links[run.link];
    const std::string_view target = chunk.Text(link.begin, link.end);
    return target.substr(0, 1) != "#" && target.find(chunk.Text(run.begin, run.end)) == std::string_view::npos ? target : std::string_view();
}

// Whether nothing but blanks are written between `end` and piece `k` of a paragraph: behind a display formula the page leaves
// them out.
bool PageEditor::BlanksUpTo(const Paragraph& p, uint32_t k, size_t end) const {
    const doc::Piece& piece = map_->ChunkOf(p.at).pieces[k];
    size_t next = 0, nextEnd = 0;
    return map_->SourceRange({p.at.part, p.at.paragraph, piece.begin}, piece.end, next, nextEnd) && next > end && AllBlank(Copy(end, next));
}

// The text [from, to) of a paragraph in spans of one style, what is no text as it is written; `behind`: with what stands
// behind the last of it and shows nothing; `marks`: with those of styles where none show, in a heading or an alert's title.
std::vector<doc::InlineSpan> PageEditor::Spans(const Paragraph& p, uint32_t from, uint32_t to, bool behind, bool marks) const {
    std::vector<doc::InlineSpan> spans;
    const doc::Chunk& chunk = map_->ChunkOf(p.at);
    const doc::Paragraph& paragraph = map_->ParagraphOf(p.at);
    const doc::CharStyle base = Base(p);
    const Gaps gaps = ReadGaps(p, marks);
    size_t thing = kNoSource;   // where the last reference or picture is written, whose other texts are the same one
    uint32_t first = paragraph.pieceBegin;   // of a run's pieces: both are in the order of the text
    for (uint32_t i = paragraph.runBegin; i < paragraph.runEnd; i++) {
        const doc::Run& run = chunk.runs[i];
        const doc::InlineSpan like = LookOf(run, base);
        while (first < paragraph.pieceEnd && chunk.pieces[first].end <= run.begin) first++;
        for (uint32_t k = first; k < paragraph.pieceEnd && chunk.pieces[k].begin < run.end; k++) {
            const doc::Piece& piece = chunk.pieces[k];
            const uint32_t a = std::max({piece.begin, run.begin, from}), b = std::min({piece.end, run.end, to});
            if (a >= b) continue;
            const uint32_t of = k - paragraph.pieceBegin;
            if (a == piece.begin) spans.insert(spans.end(), gaps.hidden[of].begin(), gaps.hidden[of].end());
            if (const Gaps::Note& note = gaps.notes[gaps.note[of]]; note.end > 0 && note.from >= from && note.to <= to) {
                if (note.begin != thing) spans.push_back(RawSpan(Copy(note.begin, note.end)));
                thing = note.begin;
                continue;
            }
            size_t begin = 0, end = 0;
            const bool known = map_->SourceRange({p.at.part, p.at.paragraph, a}, b, begin, end);
            doc::InlineSpan whole = RawSpan(known && !piece.copied ? Copy(begin, end) : std::string());
            if (whole.text.size() > 1 && (IsPicture(whole.text) || IsFormula(whole.text) || IsNote(whole.text) || (map_->References() && IsReference(whole)))) {
                const bool picture = IsPicture(whole.text) && whole.text[0] != '[' && whole.text[1] != 'a';   // without the link it may be in
                if (picture || IsReference(whole)) whole.link = gaps.links[of];
                if (picture && !marks && whole.link.empty() && run.link != kNone) whole.link = chunk.Text(chunk.links[run.link].begin, chunk.links[run.link].end);
                if (begin != thing) spans.push_back(std::move(whole));
                thing = begin;
                continue;
            }
            if (run.kind != doc::Run::Kind::Text || whole.text.find('\n') != std::string::npos) {
                if (!known) whole.text = " ";
                else if (piece.copied) whole.text = Copy(begin, end);
                if (known && run.object != kNone && b == run.end && b < to && k + 1 < paragraph.pieceEnd && BlanksUpTo(p, k + 1, end)) whole.text += ' ';
                spans.push_back(std::move(whole));
                continue;
            }
            doc::InlineSpan span = like;
            span.text = chunk.Text(a, b);
            EraseEach(span.text, kGhost);
            if (span.text.empty()) continue;
            span.link = gaps.links[of];
            if (span.link.empty() && !marks) span.link = TargetOf(chunk, run);
            if (!spans.empty() && Alike(spans.back(), span)) spans.back().text += span.text;
            else spans.push_back(std::move(span));
        }
    }
    if (behind && to == paragraph.textEnd) spans.insert(spans.end(), gaps.hidden.back().begin(), gaps.hidden.back().end());
    return spans;
}

// The styles of a run that are not its paragraph's own.
doc::InlineSpan PageEditor::LookOf(const doc::Run& run, const doc::CharStyle& base) const {
    const doc::CharStyle& look = map_->Of().flow->styles->chars[run.style];
    doc::InlineSpan like;
    like.bold = look.bold && !base.bold;
    like.italic = look.italic && !base.italic;
    like.strike = look.strike;
    like.underline = look.underline && run.link == kNone;
    like.code = look.code;
    like.mark = look.mark;
    like.script = look.script;
    return like;
}

std::string PageEditor::Written(const std::vector<doc::InlineSpan>& spans, Caption caption, doc::InlinePlace place, bool part) const {
    const auto thing = [](const doc::InlineSpan& span) { return ShowsPicture(span) || IsNoteLink(span); };
    const bool placed = map_->References() || part || std::any_of(spans.begin(), spans.end(), thing);
    std::string text = placed ? doc::InlineMarkdown(Placed(spans, caption, place, part), place, obsidian_) : doc::InlineMarkdown(spans, place, obsidian_);
    if (place == doc::InlinePlace::Line && caption == Caption::None) text = NoInnerMarks(std::move(text));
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
    if (p.cell && Ambiguous(content) && !Ambiguous(Copy(p.begin, p.end))) return false;
    if (p.cell || p.caption != Caption::None) return true;
    if ((p.led || p.followed) && !InSentence(p, content)) return false;
    if (p.style->role == doc::Role::Heading) return p.prefix.find('#') == std::string::npos ? !StartsBlock(content) && NameOf(content) == std::string::npos : !ClosesHeading(content) && NameOf(content) == std::string::npos;
    if (wanted.empty()) return true;   // a comment may be left
    if (content.compare(std::min(content.find_first_not_of(' '), content.size()), 4, "<!--") == 0 && content.find('\n') != std::string::npos && Copy(p.begin, std::min(p.begin + 4, p.end)) != "<!--") return false;   // which has its line for itself
    if (p.item && IsRule(Marker(p) + content)) return false;
    if ((LoneDash(content) && BelowItem(p)) || ((p.followed || LineEnd(p.end) > p.end) && NoLastMark(content) != content)) return false;
    if (Parts(content) && !Parts(Copy(p.begin, p.end))) return false;
    const std::string had = Copy(p.begin, p.end);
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

// The same with the marks of styles that do not show as they are written (`marks`), or without them.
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
    // Nor does an embedded note or a formula go that has no place on the page.
    const size_t note = obsidian_ ? had.find("[[") : std::string::npos;
    if (from == to && ((note != std::string::npos && DialectMarks(had)[note] != 0 && out.text.find("[[") == std::string::npos) ||
                       (had.find("$$") != std::string::npos && out.text.find('$') == std::string::npos))) return false;
    for (size_t at = had.find("<!--"); at != std::string::npos; at = had.find("<!--", at + 1)) {
        const size_t end = had.find("-->", at);
        if (end == std::string::npos) break;
        const bool goes = out.begin + at >= map_->SourceOf({p.at.part, p.at.paragraph, from}) && out.begin + at < map_->SourceOf({p.at.part, p.at.paragraph, to});
        if (!goes && out.text.find(had.substr(at, end - at)) == std::string::npos) return false;
    }
    return true;
}

} // namespace rgui
