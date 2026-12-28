// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include "core/label.h"

#include <algorithm>
#include <utility>

namespace rgui {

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
    const auto from = chunk.pieces.begin() + paragraph.pieceBegin, to = chunk.pieces.begin() + paragraph.pieceEnd;
    return std::any_of(from, to, [&](const doc::Piece& piece) { return IsPicture(PieceSource(p, piece)); });
}

// Adds the lines of code around `lines`, some of a block's; false when that has a name or a caption.
bool PageEditor::WholeCode(std::vector<Paragraph>& lines) const {
    Position at;
    Paragraph p;
    const auto own = lines.size();
    size_t below = lines.front().lineStart;
    const auto code = [&] { return Find(at, p) && p.code; };
    for (at = lines.front().at; PreviousParagraph(at, at) && code() && LineEnd(p.end) + 1 == below; lines.push_back(std::move(p))) {
        below = p.lineStart;
    }
    std::reverse(lines.begin() + static_cast<std::ptrdiff_t>(own), lines.end());
    std::rotate(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(own), lines.end());
    while (NextParagraph(lines.back().at, at) && code() && LineEnd(lines.back().end) + 1 == p.lineStart) lines.push_back(std::move(p));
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
    bool first = true, html = false;   // the first line of a block; within one of HTML, which only a blank line ends there
    for (; line < editor_.Buffer().Size(); line = LineEnd(line) + 1) {
        const std::string text = Copy(line, LineEnd(line));
        if (text.compare(0, quotes.size(), quotes) != 0) break;
        if (AllBlank(std::string_view(text).substr(quotes.size()))) {
            if (inside.find('>') != std::string::npos || !quotes.empty()) blank.push_back({line, text.size(), TrimmedEnd(inside)});
            first = true;
            html = false;
            continue;
        }
        if (text.size() <= inner || !AllBlank(std::string_view(text).substr(quotes.size(), inner - quotes.size()))) {
            if (html && Begins(text, inside)) edits.push_back({line, 0, TrimmedEnd(inside) + "\n"});
            break;
        }
        html = html || (first && text[inner] == '<');
        first = false;
        edits.insert(edits.end(), blank.begin(), blank.end());
        blank.clear();
        edits.push_back({line, inner, inside});
    }
}

// Paragraphs that become blocks of another kind, and the Markdown made of them.
struct PageEditor::Recast {
    Block block = Block::Body;
    std::vector<Paragraph> paragraphs;
    bool code = false;          // they are the lines of a block of code
    bool listed = false;        // the first is an item
    size_t from = 0, to = 0;    // what is written anew, with the marks around it
    size_t outer = 0;           // how much of a line are the quotes around them, which stay
    std::string container;      // what stands before each then
    std::string inside;         // and before what belongs to the last one
    std::string text;
    size_t caret = 0;           // in it
};

void PageEditor::SetNow(Block block) {
    Recast all;
    all.block = block;
    if (!Gather(all)) return;
    // The same block again takes it off.
    const auto are = [&](Block kind) {
        return std::all_of(all.paragraphs.begin(), all.paragraphs.end(), [&](const Paragraph& p) { return KindOf(p) == kind; });
    };
    if (are(all.block)) all.block = Block::Body;
    if (all.block == Block::Body && are(Block::Body)) return;
    if (!FindContainer(all)) return;
    for (size_t i = 0; i < all.paragraphs.size(); i++) {
        if (!AddBlock(all, i)) return;
    }
    if (all.block == Block::Code) {
        const std::string fence = FenceFor(all.text), open = all.container + fence + "\n";
        all.text = open + all.text + "\n" + all.container + fence;
        all.caret += open.size();
    }
    SetOff(all);
    const size_t caret = all.from + std::min(all.caret, all.text.size());
    std::vector<Replacement> edits;
    edits.push_back({all.from, all.to - all.from, std::move(all.text)});
    if (all.paragraphs.back().item) MoveInside(LineEnd(all.to) + 1, all.paragraphs.back(), all.inside, edits);
    else if (IsList(all.block)) KeepDash(LineEnd(all.to), false, edits);   // it would be the next item
    Apply(std::move(edits), caret);
    inCode_ = inCodeBlock_ = all.block == Block::Code;   // for the keys that wait
}

// The paragraphs of the selection; false when one of them cannot be `all.block`, or what lies between them would go.
bool PageEditor::Gather(Recast& all) const {
    Position begin, end;
    if (!Selection(begin, end)) begin = end = caret_;
    if (!begin.Valid()) return false;
    std::vector<Paragraph>& paragraphs = all.paragraphs;
    const bool heading = IsHeading(all.block);
    Position at = begin;
    do {
        Paragraph p;
        if (!Find(at, p) || p.led || p.followed) return false;
        if (p.caption != Caption::None || p.style->role == doc::Role::Note) return false;   // a caption stays with what it belongs to
        if (heading && HasPicture(p)) return false;   // which a heading does not show
        if (p.named && (heading || all.block == Block::Code)) return false;
        if (!p.cell && p.style->role != doc::Role::Rule && p.style->role != doc::Role::Figure) paragraphs.push_back(std::move(p));
    } while (NextUpTo(at, end));
    if (paragraphs.empty()) return false;
    if (all.block == Block::Code) {
        // A caption beside it would be this one's.
        Position beside;
        Paragraph q;
        if (NextParagraph(paragraphs.back().at, beside) && Find(beside, q) && q.caption == Caption::Line) return false;
        if (PreviousParagraph(paragraphs.front().at, beside) && Find(beside, q) && q.caption == Caption::Line) return false;
    }
    // Code changes with its whole block; one with a name or a caption stays.
    if (paragraphs.front().code && !WholeCode(paragraphs)) return false;
    all.code = paragraphs.front().code;
    const auto other = [&](const Paragraph& p) { return p.code != all.code; };   // code and text together
    if (std::any_of(paragraphs.begin(), paragraphs.end(), other)) return false;
    // What lies between them and is none of them, a table, a picture, a rule, a page break, is not to go.
    for (size_t i = 1; i < paragraphs.size(); i++) {
        const size_t behind = LineEnd(paragraphs[i - 1].end) + 1, start = paragraphs[i].lineStart;
        if (all.code && behind != start) return false;   // two blocks
        for (size_t line = behind; line < start && !all.code; line = LineEnd(line) + 1) {
            const std::string text = Copy(line, LineEnd(line));
            const std::string_view content = std::string_view(text).substr(ui::markdown::ParseLinePrefix(text).quoteEnd);
            // The line under a heading without marks is its own, a rule is not.
            const Paragraph& above = paragraphs[i - 1];
            const bool under = line == behind && above.style->role == doc::Role::Heading && !Has(above.prefix, '#');
            if (!OnlyOf(content, "=- \t") || (!under && IsRule(content))) return false;
        }
    }
    return true;
}

bool PageEditor::IsHeading(Block block) { return block >= Block::Heading1 && block <= Block::Heading6; }
bool PageEditor::IsList(Block block) { return block == Block::Bullets || block == Block::Numbers || block == Block::Tasks; }

PageEditor::Block PageEditor::KindOf(const Paragraph& p) {
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(p.prefix);
    if (p.code) return Block::Code;
    if (p.style->role == doc::Role::Heading) return HeadingOf(p.style->level);
    if (prefix.list) return prefix.task ? Block::Tasks : prefix.ordered ? Block::Numbers : Block::Bullets;
    return prefix.quote ? Block::Quote : Block::Body;
}

PageEditor::Block PageEditor::HeadingOf(int level) {
    return static_cast<Block>(static_cast<int>(Block::Heading1) + std::clamp(level, 1, 6) - 1);
}

// Where the paragraphs are written with their marks, and the container they stay in: the first one's quotes and indentation.
// False for code whose marks are on an item's own line.
bool PageEditor::FindContainer(Recast& all) const {
    const Paragraph& first = all.paragraphs.front();
    const Paragraph& last = all.paragraphs.back();
    const ui::markdown::LinePrefix lead = ui::markdown::ParseLinePrefix(first.prefix);
    const bool quoted = !lead.list && lead.quote && first.style->role != doc::Role::Heading && !all.code;
    const bool unquoted = quoted && all.block == Block::Body;   // out of the quote
    all.listed = lead.list;
    all.outer = unquoted ? 0 : lead.quoteEnd;
    all.container = first.prefix.substr(0, all.outer);
    if (lead.list) all.container.append(lead.indent, ' ');
    else all.container += Continuation(first.prefix.substr(lead.quoteEnd));   // in an item
    all.from = first.lineStart;
    all.to = LineEnd(last.end);
    const size_t size = editor_.Buffer().Size();
    if (!all.code) {
        const bool ruled = last.style->role == doc::Role::Heading && !Has(last.prefix, '#');   // by the line under it
        if (ruled && all.to < size) all.to = LineEnd(all.to + 1);
        return true;
    }
    // With the fences around them.
    if (all.from > 0) {
        const size_t start = LineStart(all.from - 1);
        const std::string above = Copy(start, all.from - 1);
        const size_t mark = above.find_first_not_of(" \t>-*+0123456789.");
        if (mark != std::string::npos && IsFence(std::string_view(above).substr(mark))) {
            if (above.find_first_not_of(" \t>") != mark) return false;
            all.from = start;
        }
    }
    if (all.to < size && IsFence(SkipQuotes(Copy(all.to + 1, LineEnd(all.to + 1))))) all.to = LineEnd(all.to + 1);
    const std::string head = Copy(all.from, LineEnd(all.from));
    const std::string_view content = SkipQuotes(head);
    const size_t mark = head.size() - content.size();
    all.container = head.substr(0, IsFence(content) ? mark : mark - std::min<size_t>(mark, 4));   // four blanks are the code's own marks
    return true;
}

// Adds paragraph `i` to the text that is made; false when it cannot be written as such a block.
bool PageEditor::AddBlock(Recast& all, size_t i) const {
    const Paragraph& p = all.paragraphs[i];
    const bool list = IsList(all.block), heading = IsHeading(all.block);
    std::string marker, rest = all.container;   // before its first line, and before the others
    if (list) {
        marker = all.block == Block::Numbers ? std::to_string(i + 1) + ". " : all.block == Block::Tasks ? "- [ ] " : "- ";
        rest.append(all.block == Block::Numbers ? marker.size() : 2, ' ');
    } else if (all.block == Block::Quote) {
        marker = "> ";
        rest += marker;
    } else if (heading) {
        marker = std::string(static_cast<size_t>(all.block) - static_cast<size_t>(Block::Heading1) + 1, '#') + " ";
    }
    std::string content;
    bool anew = all.code;
    if (!BlockContent(all, i, content, anew)) return false;
    EraseEach(content, kGhost);
    const bool here = editor_.Caret() >= p.begin && editor_.Caret() <= p.end;
    size_t in = here ? CaretIn(all, p, content, anew) : 0;
    // Its lines go on in the new container; a heading has only one.
    if (content.find('\n') != std::string::npos) {
        if (heading) {
            in = OneLine(content.substr(0, std::min(in, content.size()))).size();
            content = OneLine(content);
        } else {
            const std::string old = all.block == Block::Code ? std::string() : Continuation(p.prefix);
            in = in >= content.size() ? std::string::npos : Relined(std::string_view(content).substr(0, in), old, rest).size();
            content = Relined(content, old, rest);
        }
    }
    if (i > 0) {
        const std::string blank = TrimmedEnd(all.container);
        if (list || all.block == Block::Code || (all.code && all.block == Block::Body)) all.text += "\n";
        else all.text += "\n" + blank + (all.block == Block::Quote ? ">\n" : "\n");
    }
    all.text += all.container;
    all.text += marker;
    all.inside = list ? rest : all.container;
    if (here) all.caret = all.text.size() + std::min(in, content.size());
    all.text += content;
    if (heading) all.text += p.label;
    return true;
}

// What paragraph `i` says as such a block, on lines of its own; `anew`: whether it is not what stands there. False when it
// cannot say that there.
bool PageEditor::BlockContent(const Recast& all, size_t i, std::string& content, bool& anew) const {
    const Paragraph& p = all.paragraphs[i];
    const doc::InlinePlace place = IsHeading(all.block) ? doc::InlinePlace::Heading : doc::InlinePlace::Line;
    if (all.block == Block::Code) return AsCode(p, p.at.at, p.textEnd, content);
    if (!all.code) {
        if (!ContentIn(p, place, IsList(all.block), content, anew)) return false;
        const bool alert = Begins(content, "[!") && (content[2] | 32) >= 'a' && (content[2] | 32) <= 'z';   // it would be one's title
        if (all.block == Block::Quote && alert) {
            content.insert(0, 1, '\\');
            anew = true;
        }
        return true;
    }
    const std::string_view line = map_->ChunkOf(p.at).Text(p.at.at, p.textEnd);
    content = Written(OneSpan(TextSpan(std::string(SkipBlanks(line)))), Caption::None, place, true);   // nothing goes on in the next line
    const size_t bar = content.find('|');
    if (bar != std::string::npos && OnlyOf(content, "|-: \t")) content.replace(bar, 1, "&#124;");   // no table
    if (all.block != Block::Body) return true;
    // Its lines are those of a paragraph.
    if (i > 0) {
        content = AsText(std::move(content), true);
    } else if (all.paragraphs.size() > 1 && IsCaption(content + "\n") && (BesideCode(p) || BesideCode(all.paragraphs.back()))) {
        content.replace(content.find(':'), 1, Backslashed(':'));
    }
    return true;
}

// Where in `content`, what `p` says as such a block, the caret is, which is in `p`.
size_t PageEditor::CaretIn(const Recast& all, const Paragraph& p, const std::string& content, bool anew) const {
    const size_t source = editor_.Caret();
    const bool heading = IsHeading(all.block);
    if (heading && content == OneLine(Copy(p.begin, p.end))) return OneLine(Copy(p.begin, source)).size();
    if (all.block != Block::Code && !anew) return source - p.begin;
    const uint32_t upTo = OneParagraph(caret_, p.at) ? caret_.at : p.at.at;
    std::string before;
    if (all.block == Block::Code) return AsCode(p, p.at.at, upTo, before) ? before.size() : 0;
    const doc::InlinePlace place = heading ? doc::InlinePlace::Heading : doc::InlinePlace::Line;
    // A heading has other words for a reference than the page has of it.
    const auto refers = [&] {
        const std::vector<doc::InlineSpan> spans = Spans(p, p.at.at, p.textEnd);
        return std::any_of(spans.begin(), spans.end(), IsReference);
    };
    const bool named = heading && !p.code && map_->References() && refers();
    before = named ? Shown(Written(Spans(p, p.at.at, upTo), Caption::None, place), place) : TextOf(p, p.at.at, upTo);
    return BehindLetters(content, Letters(before).size(), place, IsList(all.block));
}

// Sets what is made off from the lines around it by blank ones, but for the items of its list.
void PageEditor::SetOff(Recast& all) const {
    const std::string blank = TrimmedEnd(all.container);
    const auto apart = [&](const std::string& line) {
        const bool item = all.listed && all.block != Block::Body && ui::markdown::ParseLinePrefix(line).list;
        return !item && !AllBlank(std::string_view(line).substr(std::min(all.outer, line.size())));
    };
    if (all.from > 0 && apart(Copy(LineStart(all.from - 1), all.from - 1))) {
        all.text.insert(0, blank + "\n");
        all.caret += blank.size() + 1;
    }
    if (all.to < editor_.Buffer().Size() && apart(Copy(all.to + 1, LineEnd(all.to + 1)))) all.text += "\n" + blank;
}

// How far an item can move: in to the text of the item above, or out to the item it is in; 0 when it can go nowhere.
size_t PageEditor::IndentStep(const Paragraph& p, const ui::markdown::LinePrefix& prefix, bool outdent) const {
    for (size_t line = p.lineStart; line > 0;) {
        line = LineStart(line - 1);
        const std::string above = Copy(line, std::min(LineEnd(line), line + ui::markdown::kLinePrefixBytes));
        const ui::markdown::LinePrefix other = ui::markdown::ParseLinePrefix(above);
        if (!other.list) {
            if (AllBlank(above) || Blank(above[0])) continue;
            break;
        }
        if (outdent && other.indent < prefix.indent) return prefix.indent - other.indent;
        if (outdent || other.indent > prefix.indent) continue;
        const size_t text = Continuation(above.substr(0, other.markerEnd)).size() - other.quoteEnd;
        return text - std::min(text, prefix.indent);   // none when it is as deep as that allows already
    }
    return outdent ? prefix.indent : 0;
}

// Moves the list items of the selection, with what is in them, one level in or out.
bool PageEditor::Indent(bool outdent) {
    Position begin, end;
    if (!Selection(begin, end)) begin = end = caret_;
    Paragraph first;
    if (!Find(begin, first)) return false;
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(first.prefix);
    if (!prefix.list || (outdent && prefix.indent == 0)) return false;
    const size_t step = IndentStep(first, prefix, outdent);
    if (step == 0) return false;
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
    bool begins = true;        // the line is a block's first
    size_t html = kNoSource;   // how deep one of HTML is then, which takes the lines right below that are as deep
    for (size_t line = first.lineStart; line <= editor_.Buffer().Size();) {
        const size_t stop = LineEnd(line);
        const std::string text = Copy(line, std::min(stop, line + ui::markdown::kLinePrefixBytes));
        const ui::markdown::LinePrefix other = ui::markdown::ParseLinePrefix(text);
        const size_t lead = std::min(text.find_first_not_of(" \t", other.quoteEnd), text.size());
        const bool blank = lead == text.size();
        // Past the selection only what the last item holds goes with it.
        if (line > last && !blank && lead - std::min(lead, other.quoteEnd) <= prefix.indent) {
            const std::string quotes = TrimmedEnd(text.substr(0, other.quoteEnd));
            if (html != kNoSource && lead - other.quoteEnd >= html) edits.push_back({line, 0, quotes + "\n"});
            break;
        }
        if (blank || !begins) html = blank ? kNoSource : html;
        else if (text[lead] == '<') html = lead - other.quoteEnd - (outdent ? std::min(step, lead - other.quoteEnd) : 0);
        begins = blank;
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
