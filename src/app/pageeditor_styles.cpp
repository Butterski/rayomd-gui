// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"

#include <algorithm>
#include <utility>

namespace rgui {

using doc::kNone;
using namespace pagemarkdown;

void PageEditor::Toggle(Style style) {
    Event event;
    event.kind = Event::Kind::Style;
    event.style = style;
    if (!Waiting(event)) Do(std::move(event), nullptr);
}

// The selected text of one paragraph.
struct PageEditor::Selected {
    Paragraph p;
    uint32_t from = 0, to = 0;
    bool first = false, last = false;   // of the selection
};

void PageEditor::ToggleNow(Style style) {
    Position begin, end;
    if (!Selection(begin, end)) {
        Paragraph p;
        if (!Current() || !Find(caret_, p) || p.styled) pending_[static_cast<int>(style)] = !pending_[static_cast<int>(style)];
        return;
    }
    const std::vector<Selected> texts = StyledText(begin, end);
    const bool on = !std::all_of(texts.begin(), texts.end(), [&](const Selected& one) { return AllStyled(one, style); });
    std::vector<Replacement> edits;
    size_t anchor = 0, caret = 0;
    std::ptrdiff_t shift = 0;
    for (const Selected& one : texts) {
        size_t first = 0, last = 0;   // the text's new place
        std::vector<Replacement> made = SetStyle(one, style, on, first, last);
        if (made.empty()) continue;
        if (one.first) anchor = static_cast<size_t>(static_cast<std::ptrdiff_t>(first) + shift);
        if (one.last) caret = static_cast<size_t>(static_cast<std::ptrdiff_t>(last) + shift);
        for (Replacement& edit : made) {
            shift += static_cast<std::ptrdiff_t>(edit.text.size()) - static_cast<std::ptrdiff_t>(edit.len);
            edits.push_back(std::move(edit));
        }
    }
    if (edits.empty()) return;
    if (caret_ < anchor_) std::swap(anchor, caret);
    Apply(std::move(edits), anchor, caret);
}

// The texts of [begin, end) that show styles, without the spaces at their ends, as they are written: a caption stands below
// its table there.
std::vector<PageEditor::Selected> PageEditor::StyledText(const Position& begin, const Position& end) const {
    std::vector<Selected> texts;
    Position at = begin;
    do {
        Selected one;
        if (Find(at, one.p) && one.p.styled) {
            const std::string& text = map_->ChunkOf(at).text;
            one.from = at.at;
            one.to = OneParagraph(at, end) ? end.at : one.p.textEnd;
            while (one.from < one.to && (text[one.from] == ' ' || text[one.from] == '\n')) one.from++;
            while (one.to > one.from && (text[one.to - 1] == ' ' || text[one.to - 1] == '\n')) one.to--;
            one.first = texts.empty();
            if (one.from < one.to) texts.push_back(std::move(one));
        }
    } while (NextUpTo(at, end));
    if (!texts.empty()) texts.back().last = true;
    std::sort(texts.begin(), texts.end(), [](const Selected& a, const Selected& b) { return a.p.begin < b.p.begin; });
    return texts;
}

// Whether all of a selected text has the style.
bool PageEditor::AllStyled(const Selected& one, Style style) const {
    const doc::Chunk& chunk = map_->ChunkOf(one.p.at);
    const doc::Paragraph& paragraph = map_->ParagraphOf(one.p.at);
    return std::all_of(chunk.runs.begin() + paragraph.runBegin, chunk.runs.begin() + paragraph.runEnd, [&](const doc::Run& run) {
        const uint32_t a = std::max(run.begin, one.from), b = std::min(run.end, one.to);
        return a >= b || run.kind != doc::Run::Kind::Text || AllBlank(chunk.Text(a, b)) || Styled(one.p.at, b, style);
    });
}

// The edits that turn a style on or off for a selected text, and where that is then; none where it cannot have it.
std::vector<ui::TextEditor::Replacement> PageEditor::SetStyle(const Selected& one, Style style, bool on, size_t& first,
                                                                  size_t& last) const {
    const Paragraph& p = one.p;
    size_t from = 0, to = 0;
    if (!map_->SourceRange({p.at.part, p.at.paragraph, one.from}, one.to, from, to)) return {};
    const std::string head = Copy(p.begin, from), middle = Copy(from, to), tail = Copy(to, p.end);
    if (obsidian_ && head.size() >= 2 && head.compare(head.size() - 2, 2, "[[") == 0) return {};   // the name of a note
    const std::string shown = Reading(p, head + middle + tail), open = Delimiter(style, false), close = Delimiter(style, true);
    // Around it, when it has no styles of its own there.
    const bool marked = obsidian_ && Has(head + middle + tail, "==");
    const bool bare = middle.find_first_of("*_~`<[\n") == std::string::npos && !marked;
    if (on && bare && Says(p, head + open + middle + close + tail, shown)) {
        first = from + open.size();
        last = to + open.size();
        return {{from, 0, open}, {to, 0, close}};
    }
    // Off again when the delimiters lie around it; a '*' beside another is of bold text, but for three.
    const bool around = Ends(head, open) && Begins(tail, close);
    const bool star = head.size() >= 2 && head[head.size() - 2] == '*' && !Ends(head, "***");
    const bool bold = style == Style::Italic && star;
    if (!on && around && !bold && Says(p, head.substr(0, head.size() - open.size()) + middle + tail.substr(close.size()), shown)) {
        first = from - open.size();
        last = to - open.size();
        return {{first, open.size(), ""}, {to, close.size(), ""}};
    }
    std::vector<doc::InlineSpan> spans = Spans(p, one.from, one.to);
    for (doc::InlineSpan& span : spans) {
        if (!span.raw) Flag(span, style) = on;
    }
    Rewrite anew;
    if (!Rewritten(p, one.from, one.to, spans, anew)) return {};
    // Inside the delimiters rather than before them.
    const auto delimiter = [&](size_t i) { return Has("*_~`", anew.text[i]); };
    size_t into = anew.first - anew.begin, out = anew.last - anew.begin;
    while (into < anew.text.size() && delimiter(into)) into++;
    while (out > into && delimiter(out - 1)) out--;
    first = anew.begin + into;
    last = anew.begin + out;
    return {{anew.begin, anew.end - anew.begin, anew.text}};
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
    if (!OneParagraph(begin, end)) end = {begin.part, begin.paragraph, map_->ParagraphOf(begin).textEnd};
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
    const bool source = style.role == doc::Role::Code || style.role == doc::Role::MathSource;
    state.styled = state.editable && !source && style.role != doc::Role::Heading;
    Position begin, end;
    const Position at = Selection(begin, end) ? end : caret_;
    for (int i = 0; i < 5; i++) state.styles[i] = Styled(at, at.at, static_cast<Style>(i)) != pending_[i];
    const doc::Chunk& chunk = map_->ChunkOf(caret_);
    for (uint32_t i = paragraph.runBegin; i < paragraph.runEnd; i++) {
        const doc::Run& run = chunk.runs[i];
        if (run.link != kNone && caret_.at > run.begin && caret_.at <= run.end) state.link = true;
    }
    if (style.role == doc::Role::Heading) state.block = HeadingOf(style.level);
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

} // namespace rgui
