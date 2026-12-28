// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include "core/label.h"

#include <algorithm>
#include <utility>

namespace rgui {

using doc::kNoSource;
using namespace pagemarkdown;

// ---- the page and the editor ------------------------------------------------------------------------------

void PageEditor::SetMap(std::shared_ptr<const doc::PageMap> map, uint64_t revision) {
    map_ = std::move(map);
    revision_ = revision;
    Take();   // the toolbar shows what is at the caret in the frame the pages come
}

doc::Ghost PageEditor::GhostOf() const {
    doc::Ghost ghost;
    const size_t at = editor_.Caret();
    if (!editor_.HasSelection() && (inCodeBlock_ ? inIndented_ && EndsCode(at) : (at == leads_ && kept_) || Placeless(at))) {
        ghost.at = at;
        ghost.bytes = kGhost.size();
    }
    return ghost;
}

// Whether the page would have no place for the caret at `at`: behind a space or a heading's last line break, which it does not
// show, or in a paragraph, an item or a caption without text.
bool PageEditor::Placeless(size_t at) const {
    const size_t start = LineStart(at), end = LineEnd(at);
    const bool space = at > start && Blank(editor_.Buffer().At(at - 1));
    if ((space || (inHeading_ && BehindBreak(at))) && LosesSpace(at)) return true;
    if (inCell_) return false;
    if (inCaption_ != Caption::None) {
        // Its words count without the spaces at their ends, and none are no caption.
        size_t from = 0, to = 0;
        Around(at, from, to);
        return at <= to && AllBlank(Copy(at, to)) && (at <= from || Blank(editor_.Buffer().At(at - 1)));
    }
    if (end - start > ui::markdown::kLinePrefixBytes) return false;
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
        else if (hashes > 0 && mark + hashes == line.size()) return false;
    }
    // Spaces behind a marker: from the first on they are the empty text's.
    while (space && content > at - start && Blank(line[content - 1])) content--;
    if (at - start < content || !AllBlank(std::string_view(line).substr(content))) return false;
    const bool marker = content > 0 && (prefix.list || !prefix.quote || content != prefix.quoteEnd);
    return marker || StandsAlone(start, end, line);
}

// Whether the caret at `at` is in a blank line at an end of code by its indentation, which the page shows without those.
bool PageEditor::EndsCode(size_t at) const {
    const size_t start = LineStart(at), end = LineEnd(at);
    if (end - start > ui::markdown::kLinePrefixBytes || !AllBlank(Copy(start, end)) || !Indented(Copy(start, at))) return false;
    if (end >= editor_.Buffer().Size() || BlankAt(end + 1) || start == 0 || BlankAt(LineStart(start - 1))) return true;
    return !Indented(Copy(end + 1, LineEnd(end + 1)));
}

// Whether the space before `at` shows nowhere: Markdown drops those a paragraph or a cell ends with, and the page shows none
// before a line's end, a formula, a heading's name or marks, or the end of a link, style or code that ends a heading or a cell.
bool PageEditor::LosesSpace(size_t at) const {
    const ui::TextBuffer& buffer = editor_.Buffer();
    const size_t start = LineStart(at), end = LineEnd(at);
    size_t next = at, before = at;
    while (next < end && Blank(buffer.At(next))) next++;
    while (before > start && Blank(buffer.At(before - 1))) before--;
    if (before == start) return false;
    const bool escaped = before > start + 1 && buffer.At(before - 2) == '\\';
    if (inCell_ && buffer.At(before - 1) == '|' && !escaped) return false;   // no text
    const std::string head = Copy(start, before), rest = Copy(next, end);
    const auto begins = [&](std::string_view with) { return rest.compare(0, with.size(), with) == 0; };
    const bool titled = inHeading_ && HeadingText(head);
    if (begins("<br") || (obsidian_ && begins("]]")) || (next > at && begins("$$"))) return true;
    if (begins("<!--") && head.size() > ui::markdown::ParseLinePrefix(head + " ").markerEnd) return true;
    if (titled && (begins("#") || NameOf(rest) == 0)) return true;
    if ((inCell_ || titled) && (begins("](") || begins("</") || (begins("`") && CodeBegin(head) != std::string::npos))) return true;
    if (inCell_) return next < end && buffer.At(next) == '|';
    const std::string lead = head.substr(0, ui::markdown::kLinePrefixBytes);
    if (next < end || OnlyOf(lead, " \t#") || head.size() <= ui::markdown::ParseLinePrefix(lead + " ").markerEnd) return false;
    // At its line's end: a paragraph's goes on in the next line, unless two make a line break of it.
    if (inHeading_ || end >= buffer.Size() || next >= at + 2 || BlankAt(end + 1)) return true;
    const size_t text = std::min(ui::markdown::ParseLinePrefix(lead).markerEnd, head.size());
    return head.compare(text, 4, "<!--") == 0 || EndsText(NoIndent(Copy(end + 1, LineEnd(end + 1))));
}

// Whether `at`, the caret's place in the Markdown, is between two blanks, a line's end among them, and the page has the caret
// before the one that it shows of them.
bool PageEditor::BetweenBlanks(size_t at) const {
    const doc::Paragraph& paragraph = map_->ParagraphOf(caret_);
    if (at == 0 || caret_.at <= paragraph.textBegin || caret_.at >= paragraph.textEnd) return false;
    const std::string& text = map_->ChunkOf(caret_).text;
    return text[caret_.at] == ' ' && text[caret_.at - 1] != ' ' && Has(" \t\n", editor_.Buffer().At(at - 1));
}

// Whether a line break is written before `at`, behind which the page shows no blank.
bool PageEditor::BehindBreak(size_t at) const {
    return at >= 4 && editor_.Buffer().At(at - 1) == '>' && Copy(at - 4, at) == "<br>";
}

// Whether the page does not show the blank behind the caret, where `after` is: it has one of two side by side, also with the end
// of code, a style or a link between them.
bool PageEditor::HidesBlank(std::string_view after) const {
    const char shown = caret_.at < map_->ParagraphOf(caret_).textEnd ? map_->ChunkOf(caret_).text[caret_.at] : '\0';
    return !after.empty() && shown != after[0] && BlankBehindMarks(after);
}

// Whether the blank `line` [start, end), or one with the marks of quotes only, is a paragraph: between blank lines or what
// ends one, or the line after a line break.
bool PageEditor::StandsAlone(size_t start, size_t end, std::string_view line) const {
    const auto depth = [](std::string_view of) {
        const std::string_view quotes = of.substr(0, ui::markdown::ParseLinePrefix(of).quoteEnd);
        return std::count(quotes.begin(), quotes.end(), '>');
    };
    const bool above = !GoesOn(start) || depth(Copy(LineStart(start - 1), start - 1)) < depth(line);
    const bool afterBreak = start >= 3 && Copy(start - 3, start - 1) == "  ";
    if (!above && !afterBreak) return false;
    if (end >= editor_.Buffer().Size() || BlankAt(end + 1)) return true;
    // Or above a block that ends a paragraph.
    const std::string next = Copy(end + 1, LineEnd(end + 1));
    const std::string_view text = std::string_view(next).substr(ui::markdown::ParseLinePrefix(next).quoteEnd);
    return depth(next) > depth(line) || (StartsBlock(text) && text.find_first_not_of("-= \t") != std::string_view::npos);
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
    if (caret_.Valid()) caret_.at = std::max(caret_.at, FirstAt(caret_)) + (BetweenBlanks(caret) ? 1 : 0);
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
    inCode_ = inCodeBlock_ = inIndented_ = inCell_ = inHeading_ = false;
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
    inIndented_ = p.code && Indented(p.prefix);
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
        if (!map_->SourceRange({caret_.part, caret_.paragraph, piece.begin}, piece.end, begin, end)) continue;
        if (caret < begin || caret > end) continue;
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
    const bool backspace = event.kind == Event::Kind::Key && event.key == rgui::Key::Backspace && event.mods == 0;
    const bool plain = plainBegin_ != kNoSource && editor_.Caret() > plainBegin_ && editor_.Caret() <= plainEnd_;
    if (queue_.empty() && backspace && plain && !editor_.HasSelection()) {
        // Inside text that shows as it is written the character before goes without a map.
        const size_t at = editor_.Caret(), before = editor_.StepBack(at), line = LineStart(at);
        const size_t from = std::max(line, at - std::min(at, ui::markdown::kMaxFilterBytes));
        const size_t to = std::min(LineEnd(at), at + ui::markdown::kMaxFilterBytes);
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
    const bool leads = editor_.Caret() == leads_;
    editor_.ReplaceAll(std::move(replacements), anchor, caret);
    plainBegin_ = plainEnd_ = editor_.Caret();
    leads_ = leads && PastBlanks(editor_.Caret()) > editor_.Caret() ? editor_.Caret() : kNoSource;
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

// The place behind the blanks at `at`.
size_t PageEditor::PastBlanks(size_t at) const {
    while (at < editor_.Buffer().Size() && Blank(editor_.Buffer().At(at))) at++;
    return at;
}

// Whether the line at `from` has nothing behind its quote's marks.
bool PageEditor::BlankAt(size_t from) const {
    const std::string line = Copy(from, LineEnd(from));
    return AllBlank(std::string_view(line).substr(ui::markdown::ParseLinePrefix(line).quoteEnd));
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
    const auto ends = [&](std::string_view with) { return Ends(head, with); };
    if (ends("caption=") || ends("caption='")) return false;   // the engine reads those with less in them
    out.caption = ends("![") ? Caption::Figure : ends("caption=\"") ? Caption::Fence : Caption::Line;
    return true;
}

// Whether a paragraph's text goes on in the line below, or from the one above, with a formula that has a name, a block of the page.
bool PageEditor::FormulaBeside(const Paragraph& p, bool below) const {
    Position other;
    size_t begin = 0, end = 0;
    const bool there = below ? NextParagraph(p.at, other) : PreviousParagraph(p.at, other);
    if (!there || !map_->ParagraphRange(other, begin, end) || begin == end || Copy(begin, std::min(end, begin + 2)) != "$$") return false;
    if (below) return LineEnd(p.end) < editor_.Buffer().Size() && LineStart(begin) == LineEnd(p.end) + 1 && GoesOn(LineStart(begin));
    if (LineEnd(end) + 1 != LineStart(p.begin)) return false;
    if (TinyPdf::Internal::LabelEnds(Copy(begin, end)).kind == TinyPdf::Internal::Label::None) return false;
    return !ui::markdown::ParseLinePrefix(p.prefix).list && !StartsBlock(Copy(p.begin, LineEnd(p.begin)));
}

// Whether a paragraph of text is written as one thing and nothing else: an object of the page, or a picture that shows its words.
bool PageEditor::AloneAsThing(const Paragraph& p) const {
    if (p.begin == p.end || !Has("$!`\\[<", editor_.Buffer().At(p.begin))) return false;
    const doc::Chunk& chunk = map_->ChunkOf(p.at);
    const doc::Paragraph& paragraph = map_->ParagraphOf(p.at);
    const std::string first = Copy(p.begin, std::min(p.end, p.begin + 4));
    const bool other = IsNote(first) || first == "<!--" || (first[0] == '`' && !IsFence(first));   // text that begins with one
    if (!other && IsObject(chunk.Text(paragraph))) return true;
    const auto from = chunk.pieces.begin() + paragraph.pieceBegin, to = chunk.pieces.begin() + paragraph.pieceEnd;
    const bool picture = IsPicture(first) || (from != to && Begins(first, "<a") && IsPicture(PieceSource(p, *from)));
    return picture && std::all_of(from, to, [&](const doc::Piece& piece) { return !piece.copied && piece.source == from->source; });
}

// Whether `out` is nothing but a picture or a formula that is a block of its own, and has a name; false for one whose place
// is not known.
bool PageEditor::FindThing(Paragraph& out) const {
    const doc::Chunk& chunk = map_->ChunkOf(out.at);
    const doc::Paragraph& paragraph = map_->ParagraphOf(out.at);
    const bool block = out.style->role == doc::Role::Rule || out.style->role == doc::Role::Figure;
    out.whole = block;
    if (!out.whole && !out.cell && out.caption == Caption::None && out.style->role != doc::Role::Heading) {
        const auto from = chunk.pieces.begin() + paragraph.pieceBegin, to = chunk.pieces.begin() + paragraph.pieceEnd;
        if (!out.empty && std::none_of(from, to, [](const doc::Piece& piece) { return piece.copied; })) {
            // A picture below that text.
            const std::string source = from != to ? PieceSource(out, *from) : Copy(out.begin, std::min(out.end, out.begin + 64));
            if (source.compare(std::min(ui::markdown::ParseLinePrefix(source).markerEnd, source.size()), 2, "<!") == 0) return false;
            if (from == to && IsFence(source) && source.compare(3, 4, "math") != 0) return false;   // nor is what its place is not known of
        }
        out.whole = AloneAsThing(out);
    }
    if (out.whole && out.end > out.begin && editor_.Buffer().At(out.end - 1) == '}') {
        const std::string tail = Copy(std::max(out.begin, out.end - std::min(out.end, kMaxLabel)), out.end);
        out.named = TinyPdf::Internal::LabelEnds(tail).kind != TinyPdf::Internal::Label::None;
    }
    if (out.item && !out.named && !block) out.whole = false;   // text goes into the item
    return true;
}

bool PageEditor::Find(const Position& p, Paragraph& out) const {
    out = Paragraph();
    if (!p.Valid() || !map_->ParagraphRange(p, out.begin, out.end)) return false;
    const doc::Chunk& chunk = map_->ChunkOf(p);
    const doc::Paragraph& paragraph = map_->ParagraphOf(p);
    out.at = {p.part, p.paragraph, paragraph.textBegin};
    out.textEnd = paragraph.textEnd;
    if (out.begin < out.end && Blank(editor_.Buffer().At(out.begin))) {
        const std::string_view own = chunk.Text(FirstAt(p), paragraph.textEnd);
        if (!Begins(own, " ") && !Begins(own, kGhost)) out.begin = std::min(PastBlanks(out.begin), out.end);   // of its line, not shown
    }
    out.lineStart = LineStart(out.begin);
    out.prefix = Copy(out.lineStart, out.begin);
    if (const size_t comment = out.prefix.find("<!--"); comment != std::string::npos && AllBlank(NoComments(out.prefix.substr(comment))) &&
        Copy(out.begin, std::min(out.begin + 2, out.end)) != "$$" &&
        !(IsObject(chunk.Text(paragraph)) && Copy(out.begin, std::min(out.begin + 3, out.end)).find("![") < 2)) {   // which is of the text
        out.begin = out.lineStart + comment;
        out.prefix.resize(comment);
    }
    out.style = &map_->Of().flow->styles->paragraphs[paragraph.style];
    // The frame of a quote is a table of the page too; a cell of the Markdown's has its bars.
    const auto above = [&] { return out.lineStart > 0 ? Copy(LineStart(out.lineStart - 1), out.lineStart - 1) : std::string(); };
    out.cell = out.style->role == doc::Role::Cell &&
               (Has(out.prefix, '|') || Has(Copy(out.end, LineEnd(out.end)), '|') || Has(above(), '|'));
    out.code = out.style->role == doc::Role::Code || out.style->role == doc::Role::MathSource;
    if (map_->References() && !FindCaption(p, out)) return false;
    out.item = paragraph.item || paragraph.task;
    const std::string_view text = chunk.Text(paragraph);
    out.empty = out.code ? text.empty() || text == kGhost : ShowsNothing(text);
    if (!FindThing(out)) return false;
    const bool heads = out.style->role == doc::Role::Heading || out.style->role == doc::Role::Note;
    if (map_->References() && !heads && !out.cell && !out.code && out.caption == Caption::None) {
        std::string_view lead = out.prefix;
        for (size_t marker = 1; marker > 0 && !lead.empty(); lead.remove_prefix(marker)) {
            marker = std::min(ui::markdown::ParseLinePrefix(lead).markerEnd, lead.size());
        }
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

// Moves `at` on to the next paragraph; false when that is behind `end`.
bool PageEditor::NextUpTo(Position& at, const Position& end) const {
    Position next;
    if (OneParagraph(at, end) || !NextParagraph(at, next) || end < next) return false;
    at = next;
    return true;
}

// The first place of the document, and the last one; invalid when nothing of it is on the page.
PageEditor::Position PageEditor::FirstPlace() const {
    Position first = map_->First();
    if (first.Valid() && !map_->Sourced(first) && !NextParagraph(first, first)) return {};
    return first;
}

PageEditor::Position PageEditor::LastPlace() const {
    Position last = map_->Last();
    if (last.Valid() && !map_->Sourced(last) && !PreviousParagraph(last, last)) return {};
    return last;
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
        const bool note = Begins(content, "[^") && Has(content, "]:");   // whose text goes on as an item's does
        if (prefix.list || note) return true;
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
    const bool one = OneParagraph(from, to);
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
    const bool bare = paragraph.sourced && paragraph.source == paragraph.sourceEnd;
    return paragraph.task || caption || bare ? paragraph.textEnd : paragraph.textBegin;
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
    // The caret comes from elsewhere, or goes: the blanks before it are no longer those an edit left there.
    if (editor_.Caret() != leads_ || source != leads_) leads_ = kNoSource;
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
    case Key::Digit1: case Key::Digit2: case Key::Digit3: case Key::Digit4: case Key::Digit5: case Key::Digit6:
        mine = ctrl && !shift;
        break;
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

// The place a letter, or a word, from `p`, past a ghost, which is not there.
PageEditor::Position PageEditor::Beyond(const Position& p, bool forward, bool word) const {
    const auto next = [&](const Position& from) {
        if (word) return forward ? map_->NextWord(from) : map_->PreviousWord(from);
        return forward ? map_->Next(from) : map_->Previous(from);
    };
    const Position to = next(p);
    const bool ghost = OneParagraph(p, to) && map_->ChunkOf(p).Text(std::min(p.at, to.at), std::max(p.at, to.at)) == kGhost;
    return ghost ? next(to) : to;
}

// Moves the caret on by a letter or a word, until a place that belongs to the document.
void PageEditor::MoveOn(bool forward, bool word, bool extend) {
    Position at = caret_;
    for (int tries = 0; tries < 10000; tries++) {
        const Position to = Beyond(at, forward, word);
        if (to == at) return;
        at = to;
        if (map_->Sourced(at) && at.at >= FirstAt(at)) {
            MoveTo(at, extend);
            return;
        }
    }
}

// Moves the caret down by `lines`, up for less than none.
void PageEditor::MoveLines(int lines, bool extend) {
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
            MoveTo(at, extend, x);
            return;
        }
    }
}

// A key that moves the caret, or with Shift the selection's end.
void PageEditor::Step(const Event& event) {
    const bool ctrl = (event.mods & kModCtrl) != 0, shift = (event.mods & kModShift) != 0;
    Position begin, end;
    const bool selected = Selection(begin, end);
    switch (event.key) {
    case Key::Left:
        if (selected && !shift) MoveTo(begin, false);
        else MoveOn(false, ctrl, shift);
        break;
    case Key::Right:
        if (selected && !shift) MoveTo(end, false);
        else MoveOn(true, ctrl, shift);
        break;
    case Key::Up: MoveLines(-1, shift); break;
    case Key::Down: MoveLines(1, shift); break;
    case Key::PageUp:
    case Key::PageDown: {
        const doc::LinePlace place = map_->Place(caret_);
        if (!place.Valid()) break;
        const float line = std::max(4.0f, map_->Of().parts[caret_.part]->lines[place.line].height);
        const int lines = std::max(1, static_cast<int>(event.view / line) - 1);
        MoveLines(event.key == Key::PageUp ? -lines : lines, shift);
        break;
    }
    case Key::Home: MoveTo(ctrl ? FirstPlace() : map_->LineStart(caret_), shift); break;
    case Key::End: MoveTo(ctrl ? LastPlace() : map_->LineEnd(caret_), shift); break;
    default: break;
    }
}

void PageEditor::Do(Event event, ui::Context* ctx) {
    Settle();
    switch (event.kind) {
    case Event::Kind::Text: TypeNow(event.text); return;
    case Event::Kind::Paste: PasteNow(std::move(event.text)); return;
    case Event::Kind::Style: ToggleNow(event.style); return;
    case Event::Kind::Block: SetNow(event.block); return;
    case Event::Kind::Link: SetLinkNow(event.text); return;
    case Event::Kind::Key: DoKey(event, ctx); return;
    }
}

void PageEditor::DoKey(const Event& event, ui::Context* ctx) {
    const bool ctrl = (event.mods & kModCtrl) != 0, shift = (event.mods & kModShift) != 0;
    Position begin, end;
    const bool selected = Selection(begin, end);
    switch (event.key) {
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
    case Key::A:
        if (const Position first = FirstPlace(), last = LastPlace(); first.Valid() && last.Valid()) {
            MoveTo(first, false);
            MoveTo(last, true);
        }
        break;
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
    default: Step(event); break;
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

} // namespace rgui
