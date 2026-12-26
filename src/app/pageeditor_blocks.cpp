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
    const auto own = lines.size();
    for (at = lines.front().at; PreviousParagraph(at, at) && Find(at, p) && p.code && LineEnd(p.end) + 1 == (lines.size() > own ? lines.back() : lines.front()).lineStart;) lines.push_back(std::move(p));
    std::reverse(lines.begin() + static_cast<std::ptrdiff_t>(own), lines.end());
    std::rotate(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(own), lines.end());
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
        code += line ? "\n" : IsNoteLink(span) ? Shown(span.text, doc::InlinePlace::Line) : span.text;   // links without where they lead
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
            content = Written(spans, Caption::None, place, true);   // nothing goes on in the next line
            if (const size_t bar = content.find('|'); bar != std::string::npos && content.find_first_not_of("|-: \t") == std::string::npos) content.replace(bar, 1, "&#124;");   // no table
        } else {
            if (!ContentIn(p, place, list, content, anew)) return;
            if (block == Block::Quote && content.compare(0, 2, "[!") == 0 && (content[2] | 32) >= 'a' && (content[2] | 32) <= 'z') {   // no alert's title
                content.insert(0, 1, '\\');
                anew = true;
            }
        }
        if (code && block == Block::Body && i > 0) content = AsText(std::move(content), true);
        if (code && block == Block::Body && i == 0 && paragraphs.size() > 1 && IsCaption(content + "\n") && (BesideCode(first) || BesideCode(final))) content.replace(content.find(':'), 1, Backslashed(':'));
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
                before = std::any_of(spans.begin(), spans.end(), IsReference) ? Shown(Written(Spans(p, p.at.at, upTo), Caption::None, place), place) : TextOf(p, p.at.at, upTo);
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
    inCode_ = inCodeBlock_ = block == Block::Code;   // for the keys that wait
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
