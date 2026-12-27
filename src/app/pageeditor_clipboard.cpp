// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include "core/label.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace rgui {

using namespace pagemarkdown;

void PageEditor::CopySelection(ui::Context& ctx) {
    Position begin, end;
    if (!Selection(begin, end)) return;
    std::string text;
    copiedSpans_.clear();
    bool cell = false, table = false;   // whether the last one was in a cell, and one of them was
    for (Position at = begin;;) {
        const doc::Paragraph& paragraph = map_->ParagraphOf(at);
        const bool last = OneParagraph(at, end);
        const uint32_t stop = last ? end.at : paragraph.textEnd;
        const std::string_view shown = map_->ChunkOf(at).Text(at.at, stop);
        Paragraph p;
        const bool kept = SplitsCaption(at, end);   // a cut leaves it too
        const bool found = !kept && Find(at, p), row = cell && found && p.cell;   // with the last one
        if (at != begin) text += row ? '\t' : '\n';
        // Text without a place, of HTML, may go; what the engine made of names, a no-break space in it, may not.
        if (found || (!kept && !shown.empty() && shown.find("\xC2\xA0") == std::string_view::npos)) {
            if (!copiedSpans_.empty()) copiedSpans_.push_back(row ? TextSpan(" ") : RawSpan("<br>"));
            std::vector<doc::InlineSpan> spans;
            if (!found) spans = OneSpan(TextSpan(std::string(shown)));
            else if (p.code) spans = OneSpan(TextSpan(TextOf(p, at.at, stop)));
            else spans = Spans(p, at.at, stop);
            copiedSpans_.insert(copiedSpans_.end(), std::make_move_iterator(spans.begin()), std::make_move_iterator(spans.end()));
        }
        cell = found && p.cell;
        table = table || cell;
        text += shown;
        const Position next = last ? at : map_->Next({at.part, at.paragraph, paragraph.textEnd});
        if (last || end < next || next.paragraph == at.paragraph) break;
        at = next;
    }
    // Objects and ghosts are no text elsewhere.
    EraseEach(text, std::string_view(doc::kObject, doc::kObjectBytes));
    EraseEach(text, kGhost);
    CopyMarkdown(begin, end, table);
    copied_ = text;
    ctx.SetClipboardText(std::move(text));
}

// Takes down for a paste on the page whether [begin, end) is code, and paragraphs as Markdown, without what the document does
// not have, the first with its marker when all of it is taken; none for one, nor of a `table`, of code and captions.
void PageEditor::CopyMarkdown(const Position& begin, const Position& end, bool table) {
    copiedMarkdown_.clear();
    copiedCode_ = false;
    Paragraph a, b;
    if (!Find(begin, a) || !Find(end, b)) return;
    copiedCode_ = a.code && b.code;
    const bool one = OneParagraph(begin, end);
    if (one || a.code || b.code || (table && (a.cell || b.cell)) || a.caption != Caption::None || b.caption != Caption::None) return;
    if (begin.at == a.at.at) copiedMarkdown_ = a.prefix.substr(ui::markdown::ParseLinePrefix(a.prefix).quoteEnd) + Copy(a.begin, a.end);
    else copiedMarkdown_ = Written(Spans(a, begin.at, a.textEnd), a);
    copiedMarkdown_ += Copy(a.end, std::max(a.end, b.begin));
    copiedMarkdown_ += end.at == b.textEnd ? Copy(b.begin, b.end) : Written(Spans(b, b.at.at, end.at), b);
}

// What was copied as code: references as they are written, and no caption's number.
std::string PageEditor::CopiedCode() const {
    std::string text;
    for (const doc::InlineSpan& span : copiedSpans_) {
        if (!span.raw || IsReference(span)) text += span.text;
        else if (IsNoteLink(span)) text += Shown(span.text, doc::InlinePlace::Line);
        else if (span.text == "<br>") text += '\n';
        else if (span.text.find('\n') != std::string::npos && AllBlank(OneLine(span.text))) text += ' ';
    }
    return text;
}

void PageEditor::Paste(std::string text) {
    if (text.empty()) return;
    Event event;
    event.kind = Event::Kind::Paste;
    event.text = std::move(text);
    if (!Waiting(event)) Do(std::move(event), nullptr);
}

void PageEditor::PasteNow(std::string text) {
    const auto again = [&] { Again(std::move(text), Event::Kind::Paste); };   // once the page shows the text as it is now
    bool refused = false;
    if (editor_.HasSelection() && EraseSelection(refused)) {
        again();
        return;
    }
    if (refused) return;
    const bool own = !copied_.empty() && text == copied_;
    Paragraph p;
    if (!Find(caret_, p)) {
        // Where the page has no place, as below a front matter alone.
        if (caret_.Valid()) return;
        const bool styled = own && !copiedCode_ && copiedMarkdown_.empty();
        if (styled) PutApart(Written(copiedSpans_, Caption::None, doc::InlinePlace::Line));
        else PutApart(BlocksOf(ui::NormalizeEditorText(text), own));
        return;
    }
    if (p.named || p.whole) {
        TypeBeside(p, {});
        again();
        return;
    }
    if (OpenCode(p)) {
        again();
        return;
    }
    if (p.code) {
        PutCode(p, editor_.Caret(), editor_.Caret(), own ? CopiedCode() : ui::NormalizeEditorText(text));
        return;
    }
    if (own && !copiedCode_ && (copiedMarkdown_.empty() || p.cell || p.caption != Caption::None)) {
        if (!copiedSpans_.empty()) PasteSpans(p, copiedSpans_);
        return;
    }
    text = ui::NormalizeEditorText(text);
    if (!Has(text, '\n') && editor_.Caret() == leads_ && !kept_) {
        KeepLead();
        again();
        return;
    }
    std::replace(text.begin(), text.end(), '\t', ' ');   // Markdown has no use for one within text
    if (p.caption != Caption::None || p.style->role == doc::Role::Note || (inCode_ && text.find('\n') == std::string::npos)) {
        // As it is: within a word of code it is code, in a caption one line.
        std::replace(text.begin(), text.end(), '\n', ' ');
        PasteSpans(p, OneSpan(TextSpan(std::move(text))));
        return;
    }
    PasteMarkdown(p, std::move(text), own);
}

// The Markdown of paragraphs that `text` is pasted as, or `own` text as it was copied.
std::string PageEditor::BlocksOf(std::string text, bool own) const {
    if (own && copiedCode_) return "```\n" + text + "\n```";
    if (own && !copiedMarkdown_.empty()) return copiedMarkdown_;
    return text.find('\n') != std::string::npos ? Paragraphs(text) : text;
}

// Text that is read as Markdown at the caret, or `own` text as it was copied.
void PageEditor::PasteMarkdown(const Paragraph& p, std::string text, bool own) {
    if (p.cell) text = Replaced(text, '\n', "<br>");   // a cell has one line
    if (own && copiedCode_ && text.find('\n') == std::string::npos) {
        std::vector<doc::InlineSpan> code = OneSpan(TextSpan(std::move(text)));
        code[0].code = true;
        PasteSpans(p, std::move(code));
        return;
    }
    text = BlocksOf(std::move(text), own);
    const size_t at = editor_.Caret();
    if (text.find('\n') != std::string::npos) PasteBlocks(p, text);
    else if (p.empty && !p.cell) Apply({{at, 0, text}}, at + text.size());
    else PasteSpans(p, OneSpan(RawSpan(std::move(text))));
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
            if (!span.raw || IsReference(span)) continue;
            const TinyPdf::Internal::Label label = TinyPdf::Internal::LabelEnds(span.text);
            if (label.kind != TinyPdf::Internal::Label::None) span.text = TrimmedEnd(span.text.substr(0, label.begin));
        }
    }
    const doc::InlinePlace within = p.cell || p.style->role == doc::Role::Heading ? p.Place() : doc::InlinePlace::Within;
    const std::string pasted = Written(copied, p.caption, within, p.led || p.followed);
    const std::string before = OneLine(Copy(p.begin, at)), after = OneLine(Copy(at, p.end));
    // The page shows one of two spaces side by side.
    const std::string left = !before.empty() && Blank(before.back()) ? " " : "", right = !after.empty() && Blank(after[0]) ? " " : "";
    const std::string shown = left + Shown(pasted, p.Place()) + right;
    const std::string wanted = Plain(TextOf(p, p.at.at, caret_.at) + shown + TextOf(p, caret_.at, p.textEnd));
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
    const std::vector<std::string_view> lines = LinesOf(text);
    const bool apart = std::any_of(lines.begin(), lines.end(), AllBlank);
    std::string out;
    bool fence = false;
    for (size_t i = 0; i < lines.size(); i++) {
        const std::string_view line = lines[i];
        if (i > 0 && apart) {
            out += '\n';
        } else if (i > 0) {
            const ui::markdown::LinePrefix here = ui::markdown::ParseLinePrefix(line), above = ui::markdown::ParseLinePrefix(lines[i - 1]);
            const auto bar = [](std::string_view s) { return s.find('|') != std::string_view::npos; };
            const bool together = fence || (here.quote && above.quote) || (here.list && (above.list || Blank(lines[i - 1][0]))) ||
                                  (Blank(line[0]) && (above.list || Blank(lines[i - 1][0]))) || (bar(line) && bar(lines[i - 1]));
            out += together ? "\n" : "\n\n";
        }
        out += line;
        if (IsFence(SkipBlanks(line))) fence = !fence;
    }
    return out;
}

// Markdown of several lines to paste, and what it begins and ends with.
struct PageEditor::Pasted {
    std::vector<std::string_view> lines;
    ui::markdown::LinePrefix prefix;   // of the last line, and its text
    std::string_view text;
    bool block = false;         // the first line begins a block
    bool marked = false;        // the last one is in an item or a quote, or begins a block
    bool open = false;          // the last one ends in text, with which what is behind the caret can go on
};

PageEditor::Pasted PageEditor::ReadPasted(std::string_view text) {
    Pasted pasted;
    pasted.lines = LinesOf(text);
    const std::vector<std::string_view>& lines = pasted.lines;
    if (lines.empty()) return pasted;
    const auto row = [](std::string_view line) { return line.find('|') != std::string_view::npos; };
    const auto rule = [](std::string_view line) { return OnlyOf(line, "|-: \t"); };   // under a table's head
    // A table's rows are no text to go on with, nor is code whose block does not end.
    bool fence = false, table = false;
    for (size_t i = 0; i < lines.size(); i++) {
        if (IsFence(SkipBlanks(lines[i]))) fence = !fence;
        table = table || (i + 1 < lines.size() && row(lines[i]) && row(lines[i + 1]) && rule(lines[i + 1]) &&
                          std::all_of(lines.begin() + static_cast<std::ptrdiff_t>(i), lines.end(), row));
    }
    pasted.prefix = ui::markdown::ParseLinePrefix(lines.back());
    pasted.text = lines.back().substr(pasted.prefix.markerEnd);
    const bool container = pasted.prefix.list || pasted.prefix.quote;
    pasted.block = StartsBlock(lines.front()) || (lines.size() > 1 && row(lines.front()) && rule(lines[1]));
    pasted.marked = container || StartsBlock(pasted.text);
    pasted.open = !fence && !table && (!pasted.marked || container || pasted.text[0] == '#');
    return pasted;
}

// Markdown of several lines at the caret: the first paragraph's text joins what is before the caret, what is
// after it joins the last one; other blocks stand by themselves, in the container the caret is in.
void PageEditor::PasteBlocks(const Paragraph& p, std::string_view text) {
    const Pasted pasted = ReadPasted(text);
    if (pasted.lines.empty()) return;
    const bool above = caret_.at <= FirstAt(caret_) && !p.empty && !p.led && (pasted.block || pasted.marked || !p.item);
    if (above) PasteAbove(p, pasted);
    else PasteWithin(p, pasted);
}

// Above the paragraph, which goes on behind the last line of text, in that one's block if it has one.
void PageEditor::PasteAbove(const Paragraph& p, const Pasted& pasted) {
    const ui::markdown::LinePrefix prefix = ui::markdown::ParseLinePrefix(p.prefix);
    const std::string container = Continuation(p.prefix), content = Copy(p.begin, p.end);
    const std::string_view last = pasted.lines.back();
    // A last line that is an item takes the place of the paragraph's own marker, as deep in the text as that is here; not where
    // its text would begin elsewhere, by which the lines below are in it.
    const size_t deep = pasted.prefix.list ? std::min(prefix.indent, pasted.prefix.indent) : 0;
    const size_t inside = prefix.quoteEnd + prefix.indent - deep + Continuation(last.substr(0, pasted.prefix.markerEnd)).size();
    const bool other = pasted.marked && (p.style->role == doc::Role::Heading || (prefix.list && container.size() != inside));
    const auto read = [&](bool item) { return item ? OneLine(content) : AsRead(content); };   // whose lines are one
    const bool item = pasted.marked ? pasted.prefix.list : p.item;
    const auto says = [&] {
        const std::string both = Shown(pasted.text, p.Place()) + Shown(read(p.item), p.Place());
        return Plain(Shown(std::string(pasted.text) + read(item), p.Place())) == Plain(both);
    };
    const bool joins = pasted.open && pasted.lines.size() > 1 && !other && says();
    const size_t indent = prefix.indent - (joins ? deep : 0);
    const std::string lead = prefix.list ? p.prefix.substr(0, prefix.quoteEnd) + std::string(indent, ' ') : container;
    std::string above;
    for (size_t i = 0; i < pasted.lines.size() - (joins ? 1 : 0); i++) {
        above += AllBlank(pasted.lines[i]) ? TrimmedEnd(lead) : lead + std::string(pasted.lines[i]);
        above += '\n';
    }
    if (joins) above += (pasted.marked ? lead : p.prefix) + std::string(last);
    else above += TrimmedEnd(lead) + "\n" + p.prefix;
    size_t caret = above.size();
    const std::string before = p.lineStart > 0 ? Copy(LineStart(p.lineStart - 1), p.lineStart - 1) : std::string();
    if (!AllBlank(OneLine("\n" + before)) && !(prefix.list && ui::markdown::ParseLinePrefix(before).list)) {
        above.insert(0, TrimmedEnd(lead) + "\n");
        caret += TrimmedEnd(lead).size() + 1;
    }
    std::vector<Replacement> edits(1, {p.lineStart, p.begin - p.lineStart, std::move(above)});
    if (joins && pasted.marked) {
        // The lines below are none of that block.
        const size_t end = LineEnd(EndOf(p));
        edits.push_back({end, 0, Apart(p, content)});
        if (pasted.prefix.list && !p.item) KeepDash(end, false, edits);
    }
    Apply(std::move(edits), p.lineStart + caret);
}

// At the caret within the paragraph, which is split there, or in place of an empty one.
void PageEditor::PasteWithin(const Paragraph& p, const Pasted& pasted) {
    const std::string container = Continuation(p.prefix), blank = "\n" + TrimmedEnd(container) + "\n";
    const bool heading = p.style->role == doc::Role::Heading, atEnd = caret_.at == p.textEnd;
    std::string between, head, tail;   // the text that joins what is before the caret and behind it
    std::string_view first = pasted.lines.front();
    if (p.empty) {
        // In an item or a heading there is a marker already.
        const ui::markdown::LinePrefix own = ui::markdown::ParseLinePrefix(first);
        if (own.list && ui::markdown::ParseLinePrefix(p.prefix).list) first.remove_prefix(own.markerEnd);
        between = (heading || p.led) && pasted.block ? blank + container + std::string(first) : std::string(first);
    } else if (pasted.block) {
        between = blank + container + std::string(first);
    } else {
        head = first;
    }
    std::vector<Replacement> edits;
    if (heading) between.insert(pasted.block ? 0 : between.size(), HeadingEnd(p, edits));
    for (size_t i = 1; i < pasted.lines.size(); i++) {
        const std::string_view line = pasted.lines[i];
        between += '\n';
        if (i + 1 == pasted.lines.size() && pasted.open && !atEnd) {
            between += container + std::string(line.substr(0, line.size() - pasted.text.size()));
            tail = pasted.text;
        } else {
            between += AllBlank(line) ? TrimmedEnd(container) : container + std::string(line);
        }
    }
    if (((!atEnd && !p.empty) || p.followed) && !pasted.open) between += blank + container;
    if (p.followed && !pasted.open) {
        const size_t blanks = Copy(p.end, LineEnd(p.end)).find_first_not_of(' ');
        if (blanks != std::string::npos) edits.push_back({p.end, blanks, ""});
    }
    const size_t line = LineEnd(p.end);
    const std::string below = line < editor_.Buffer().Size() ? Copy(line + 1, LineEnd(line + 1)) : std::string();
    if ((atEnd || p.empty) && !AllBlank(below) && (!pasted.open || !StartsBlock(below))) between += "\n" + TrimmedEnd(container);
    if (pasted.prefix.list && !p.item) KeepDash(LineEnd(EndOf(p)), false, edits);
    SplitAt(p, between, std::move(edits), head, tail);
}

} // namespace rgui
