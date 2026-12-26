// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include "core/dialect.h"
#include "core/inline_trace.h"
#include "core/label.h"
#include "core/markdown_parser.h"
#include "doc/references.h"
#include "ui/markdownedit.h"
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
        if (!piece.copied && (source[0] == '$' || source.compare(0, 2, "![") == 0 || (source.size() > 2 && source.compare(0, 2, "\\(") == 0) || source.compare(0, 2, "[^") == 0)) {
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
            if (IsReference(spans[k])) out.back().text = ui::markdown::ReferenceBetween(spans[k].text, k == 0 ? std::string() : IsReference(spans[k - 1]) ? spans[k - 1].text : edge(k - 1, k), behind(k));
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
            if (part && std::string_view(obsidian_ ? "[]`*_~$<\\^" : "[]`*_~$<\\").find(text[at]) != std::string_view::npos) return Backslashed(text[at]);
            switch (text[at]) {
            case '(': if (part && at > 0 && text[at - 1] == ']') return "&#40;";
                return at == 0 && k > 0 && IsReference(spans[k - 1]) ? "&#40;" : at == 0 && k > 0 && spans[k - 1].raw && spans[k - 1].text.compare(0, 2, "[^") == 0 ? "&#40;" : "";   // no link's target
            case '!': return at + 1 == text.size() && k + 1 < spans.size() && IsNoteLink(spans[k + 1]) ? "&#33;" : "";   // nor is the note embedded, for which a backslash is no help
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
    // A link to a note, "[[note|words]]", is one with its words.
    struct Note {
        size_t begin = 0, end = 0;   // as it is written
        uint32_t from = 0, to = 0;   // its words
    };
    std::vector<Note> notes(1);
    std::vector<size_t> note(links.size(), 0);   // that of each piece; the first is none
    int anchors = 0;
    size_t open = std::string::npos, last = p.begin;
    for (uint32_t k = 0; k <= links.size(); k++) {
        size_t begin = p.end, end = p.end;
        if (k < links.size()) {
            const doc::Piece& piece = chunk.pieces[paragraph.pieceBegin + k];
            if (!map_->SourceRange({p.at.part, p.at.paragraph, piece.begin}, piece.end, begin, end)) continue;
        }
        std::string gap = Copy(last, std::max(last, begin));
        if (obsidian_ && !marks && k < links.size()) {
            const doc::Piece& piece = chunk.pieces[paragraph.pieceBegin + k];
            if (const size_t mark = gap.rfind("[["); mark != std::string::npos && gap.find("]]", mark) == std::string::npos) {
                const std::string rest = Copy(begin, LineEnd(begin));
                if (const size_t close = rest.find("]]"); close != std::string::npos) notes.push_back({last + mark - (mark > 0 && gap[mark - 1] == '!' && (mark == 1 || gap[mark - 2] != '\\') ? 1 : 0), begin + close + 2, piece.begin, piece.end});
            }
            if (begin < notes.back().end) {
                note[k] = notes.size() - 1;
                notes.back().to = piece.end - (piece.end - piece.begin >= kGhost.size() && chunk.Text(piece.end - static_cast<uint32_t>(kGhost.size()), piece.end) == kGhost ? static_cast<uint32_t>(kGhost.size()) : 0);
            }
        }
        last = end;
        if (marks) {
            doc::InlineSpan all;
            all.raw = true;
            all.text = gap;
            hidden[k] = std::vector<doc::InlineSpan>(AllBlank(gap) ? 0 : 1, all);
            continue;
        }
        hidden[k] = Hidden(gap, anchors);
        if (obsidian_) {
            // Words between "%%", and the name a paragraph ends with.
            const auto keep = [&](size_t mark, size_t until) {
                doc::InlineSpan span;
                span.raw = true;
                span.text = gap.substr(mark, until - mark);
                hidden[k].push_back(std::move(span));
                gap.erase(mark, until - mark);
            };
            for (size_t mark = gap.find("%%"), close; mark != std::string::npos && (close = gap.find("%%", mark + 2)) != std::string::npos; mark = gap.find("%%", mark)) keep(mark, close + 2);
            if (const size_t name = gap.rfind(" ^"); k == links.size() && name != std::string::npos) keep(name, gap.size());
        }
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
            if (const Note& link = notes[note[k - paragraph.pieceBegin]]; link.end > 0 && link.from >= from && link.to <= to) {
                if (link.begin != thing) {
                    span.raw = true;
                    span.link.clear();
                    span.text = Copy(link.begin, link.end);
                    spans.push_back(std::move(span));
                }
                thing = link.begin;
                continue;
            }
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
    std::string text = doc::InlineMarkdown(map_->References() || part || std::any_of(spans.begin(), spans.end(), [](const doc::InlineSpan& span) { return ShowsPicture(span) || IsNoteLink(span); }) ? Placed(spans, caption, place, part) : spans, place, obsidian_);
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
    if (p.cell && Ambiguous(content) && !Ambiguous(Copy(p.begin, p.end))) return false;
    if (p.cell || p.caption != Caption::None) return true;
    if ((p.led || p.followed) && !InSentence(p, content)) return false;
    if (p.style->role == doc::Role::Heading) return p.prefix.find('#') == std::string::npos ? !StartsBlock(content) && NameOf(content) == std::string::npos : !ClosesHeading(content) && NameOf(content) == std::string::npos;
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
