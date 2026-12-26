// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"
#include "app/pagemarkdown.h"

#include "core/label.h"
#include "core/markdown_parser.h"
#include "ui/markdownedit.h"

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
    if (p.named || p.whole) {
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
            else if (IsNoteLink(span)) text += Shown(span.text, doc::InlinePlace::Line);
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

} // namespace rgui
