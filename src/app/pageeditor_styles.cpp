// SPDX-License-Identifier: Apache-2.0
#include "app/pageeditor.h"


#include <algorithm>
#include <utility>

namespace rgui {

using doc::kNone;
using doc::kNoSource;
using namespace pagemarkdown;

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
        bool first, last;   // of the selection
    };
    std::vector<Part> parts;
    for (Position at = begin;;) {
        Paragraph p;
        const bool last = at.part == end.part && at.paragraph == end.paragraph;
        if (Find(at, p) && p.styled) {
            const std::string& text = map_->ChunkOf(at).text;
            uint32_t from = at.at, to = last ? end.at : p.textEnd;
            while (from < to && (text[from] == ' ' || text[from] == '\n')) from++;
            while (to > from && (text[to - 1] == ' ' || text[to - 1] == '\n')) to--;
            if (from < to) parts.push_back({p, from, to, parts.empty(), false});
        }
        Position next;
        if (last || !NextParagraph(at, next) || end < next) break;
        at = next;
    }
    if (parts.empty()) return;
    parts.back().last = true;
    // As they are written: a caption stands below its table there.
    std::sort(parts.begin(), parts.end(), [](const Part& a, const Part& b) { return a.p.begin < b.p.begin; });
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
    for (const Part& part : parts) {
        size_t from = 0, to = 0;
        if (!map_->SourceRange({part.p.at.part, part.p.at.paragraph, part.from}, part.to, from, to)) continue;
        const std::string head = Copy(part.p.begin, from), middle = Copy(from, to), tail = Copy(to, part.p.end);
        const std::string shown = Reading(part.p, head + middle + tail);
        const std::string open = Delimiter(style, false), close = Delimiter(style, true);
        std::vector<Replacement> made;
        size_t first = 0, last = 0;   // the text's new place
        // Around it, when it has no styles of its own there; off again when the delimiters lie around it.
        if (obsidian_ && head.size() >= 2 && head.compare(head.size() - 2, 2, "[[") == 0) continue;   // the name of a note
        const bool bare = middle.find_first_of("*_~`<[\n") == std::string::npos && (!obsidian_ || (head + middle + tail).find("==") == std::string::npos);
        const auto keeps = [&](const std::string& line) { return Says(part.p, line, shown); };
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
            std::vector<doc::InlineSpan> spans = Spans(part.p, part.from, part.to);
            for (doc::InlineSpan& span : spans) {
                if (!span.raw) Flag(span, style) = on;
            }
            Rewrite anew;
            if (!Rewritten(part.p, part.from, part.to, spans, anew)) continue;
            made = {{anew.begin, anew.end - anew.begin, anew.text}};
            // Inside the delimiters rather than before them.
            size_t into = anew.first - anew.begin, out = anew.last - anew.begin;
            while (into < anew.text.size() && std::string_view("*_~`").find(anew.text[into]) != std::string_view::npos) into++;
            while (out > into && std::string_view("*_~`").find(anew.text[out - 1]) != std::string_view::npos) out--;
            first = anew.begin + into;
            last = anew.begin + out;
        }
        if (part.first) anchor = static_cast<size_t>(static_cast<std::ptrdiff_t>(first) + shift);
        if (part.last) caret = static_cast<size_t>(static_cast<std::ptrdiff_t>(last) + shift);
        for (Replacement& edit : made) {
            shift += static_cast<std::ptrdiff_t>(edit.text.size()) - static_cast<std::ptrdiff_t>(edit.len);
            edits.push_back(std::move(edit));
        }
    }
    if (edits.empty()) return;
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

} // namespace rgui
