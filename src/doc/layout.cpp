// SPDX-License-Identifier: Apache-2.0
#include "doc/layout.h"

#include "common/text_utils.h"
#include "doc/compose.h"
#include "doc/hash.h"
#include "text/emoji.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <map>

namespace rgui::doc {
namespace {

// Short of this, the space for text on a page is not kept free for its footnotes.
constexpr float kLeastText = 60;
// The rule over footnotes and endnotes, and the space it takes.
constexpr float kRuleWidth = 144;
constexpr float kRuleSpace = 9;
constexpr Color kRuleColor = 0xFF000000u;
constexpr size_t kMaxKept = 64;   // items kept with the next one

} // namespace

const Formula* ChunkLayout::FormulaOf(uint32_t object) const {
    const auto found = std::lower_bound(formulas.begin(), formulas.end(), object, [](const PlacedFormula& a, uint32_t b) { return a.object < b; });
    return found != formulas.end() && found->object == object ? found->formula.get() : nullptr;
}

std::string_view ChunkLayout::TextOf(uint32_t object) const {
    const auto found = std::lower_bound(texts.begin(), texts.end(), object, [](const ObjectText& a, uint32_t b) { return a.object < b; });
    return found != texts.end() && found->object == object ? std::string_view(found->text) : std::string_view();
}

const PlacedEmoji* ChunkLayout::EmojiFrom(uint32_t at) const {
    return std::upper_bound(emoji.data(), emoji.data() + emoji.size(), at, [](uint32_t a, const PlacedEmoji& b) { return a < b.end; });
}

struct Layouter::Impl {
    // A chunk's layout with what it depends on, and what numbering needs of the chunk.
    struct Kept {
        std::shared_ptr<const Chunk> chunk;
        std::shared_ptr<const ChunkLayout> layout;
        float maxHeight = 0;
        std::vector<uint32_t> listItems;    // its paragraphs with a marker
        std::vector<uint32_t> noteMarks;    // ids of the notes it refers to, in order
        std::vector<uint32_t> ownSized;     // Flow::media of its pictures whose files give a side: another file, another room
    };

    explicit Impl(FontLibrary& library) : fonts(library), formulas(library), styles(library), composer(styles, formulas) {}

    FontLibrary& fonts;
    FormulaCache formulas;
    ComposeStyles styles;
    Composer composer;
    std::vector<Kept> kept;                 // the last flow's chunks
    std::unordered_map<const Chunk*, Kept> keptNotes;

    bool emoji = false;                     // Layout::emoji of the last

    void SetEmoji(bool on);
    void MeasureBands(const Flow& flow);
    void TakeStyles(const Flow& flow, Layout& layout);
    static Kept Facts(const std::shared_ptr<const Chunk>& chunk);
    void Number(const Flow& flow, const std::vector<Kept>& parts, size_t chunks, Layout& layout, std::vector<std::vector<float>>& pushes);
    float MarkerPush(const Flow& flow, const Chunk& chunk, const Paragraph& paragraph, const Layout& layout, uint32_t label);
};

namespace {

// ---- pages ----------------------------------------------------------------------------------------------

class Paginator {
public:
    explicit Paginator(Layout& layout) : l_(layout), stacker_(*layout.flow) {}

    void Pages(const std::vector<uint32_t>& endnotes);
    void Sheets(const LayoutParams& params);

private:
    const ChunkLayout& Part(uint32_t part) const { return *l_.parts[part]; }
    const Box& BoxOf(const Stacker::Open& open) const {
        const ChunkLayout& part = Part(open.part);
        return part.chunk->boxes[part.boxes[open.box].box];
    }

    void StartPage();
    void EndPage();
    void NextPage() {
        EndPage();
        StartPage();
    }
    // Whether anything of the flow is on the page.
    bool PageEmpty() const { return pageEmpty_; }

    void PlacePart(uint32_t part);
    void PlaceItem(uint32_t part, const std::vector<Item>& items, size_t i);
    void PlaceParagraph(uint32_t part, const Item& item, uint32_t index, float before);
    void PlaceRow(uint32_t part, const std::vector<Item>& items, size_t i, float before);
    void PlaceFoot(uint32_t part, const std::vector<Item>& items, size_t begin, size_t end);
    float KeptHeight(const std::vector<Item>& items, size_t i, uint32_t part, bool& endless) const;
    float NotesHeight(uint32_t part, uint32_t markBegin, uint32_t markEnd, uint32_t lineBegin, uint32_t lineEnd) const;
    void TakeNotes(uint32_t part, uint32_t markBegin, uint32_t markEnd, uint32_t lineBegin, uint32_t lineEnd);
    void PlaceNotes();
    float NoteHeight(uint32_t part) const;
    void Place(uint32_t part, uint32_t item, uint32_t lineBegin, uint32_t lineEnd, float y, float top, float bottom);
    // Where the text must end: over the footnotes, and the bottom edges of the boxes around it, which are
    // drawn on every page a box is on.
    float Bottom() const { return height_ - notesHeight_ - footHeight_ - edges_; }
    static float TopEdge(const Box& box) { return box.borders.top.width + box.padding.top; }
    static float BottomEdge(const Box& box) { return box.borders.bottom.width + box.padding.bottom; }

    Layout& l_;
    Stacker stacker_;
    Page page_;
    float height_ = 0;             // of the text area
    float top_ = 0;                // its top on the page
    bool pageEmpty_ = true;
    bool keepBefore_ = true;       // the space above the page's first block counts: only the document's first page
    size_t section_ = 0;
    int number_ = 0;
    float notesHeight_ = 0;        // of the footnotes the page has so far, their rule included
    float footHeight_ = 0;
    float edges_ = 0;              // of the open boxes, at their bottom
    std::vector<uint32_t> notes_;  // their parts
    struct Rest {                  // of a footnote that did not fit on the page of its reference
        uint32_t part;
        uint32_t item;
        uint32_t line;
    };
    std::vector<Rest> carried_;
    const Item* previous_ = nullptr;
};

void Paginator::Place(uint32_t part, uint32_t item, uint32_t lineBegin, uint32_t lineEnd, float y, float top, float bottom) {
    Placed placed;
    placed.part = part;
    placed.item = item;
    placed.lineBegin = lineBegin;
    placed.lineEnd = lineEnd;
    placed.y = top_ + y;
    placed.top = top;
    placed.bottom = bottom;
    l_.placed.push_back(placed);
}

void Paginator::StartPage() {
    const Section& section = l_.flow->sections[section_];
    page_ = Page();
    page_.section = static_cast<uint32_t>(section_);
    page_.number = ++number_;
    page_.width = section.width;
    page_.height = section.height;
    page_.left = section.margin.left;
    page_.placedBegin = static_cast<uint32_t>(l_.placed.size());
    page_.rectBegin = static_cast<uint32_t>(l_.rects.size());
    height_ = section.height - section.margin.top - section.margin.bottom;
    top_ = section.margin.top;
    pageEmpty_ = true;
    keepBefore_ = false;
    notesHeight_ = 0;
    footHeight_ = 0;
    notes_.clear();
    stacker_.y = 0;
    stacker_.Drop();
    for (Stacker::Open& open : stacker_.boxes) {
        open.top = stacker_.y;
        open.rects = l_.rects.size();
        stacker_.y += TopEdge(BoxOf(open));
    }
    // Footnotes that go on from the page before take their room first.
    if (!carried_.empty()) {
        notesHeight_ = kRuleSpace;
        for (const Rest& rest : carried_) {
            const ChunkLayout& part = Part(rest.part);
            for (size_t i = rest.item; i < part.items.size(); i++) {
                const Item& item = part.items[i];
                if (item.kind != Item::Kind::Paragraph && item.kind != Item::Kind::Row) continue;
                const float skipped = i == rest.item && rest.line < item.lineEnd ? part.lines[rest.line].y : 0;
                notesHeight_ += item.height - skipped + item.after;
            }
        }
        notesHeight_ = std::min(notesHeight_, height_ - kLeastText);
    }
}

void Paginator::EndPage() {
    float edge = stacker_.y;
    for (size_t i = stacker_.boxes.size(); i-- > 0;) {
        const Stacker::Open& open = stacker_.boxes[i];
        const Box& box = BoxOf(open);
        edge += BottomEdge(box);
        AddBox(l_.rects, open.rects, box, Part(open.part).boxes[open.box], top_ + open.top, top_ + edge);
    }
    page_.footBegin = std::min(page_.footBegin != 0 ? page_.footBegin : 0xFFFFFFFFu, static_cast<uint32_t>(l_.placed.size()));
    PlaceNotes();
    page_.placedEnd = static_cast<uint32_t>(l_.placed.size());
    page_.rectEnd = static_cast<uint32_t>(l_.rects.size());
    l_.pages.push_back(page_);
    previous_ = nullptr;
}

// ---- footnotes ----

float Paginator::NoteHeight(uint32_t part) const {
    float height = 0;
    for (const Item& item : Part(part).items) {
        if (item.kind == Item::Kind::Paragraph || item.kind == Item::Kind::Row) height += item.before + item.height + item.after;
    }
    return height;
}

// What the footnotes referred to on lines [lineBegin, lineEnd) add to those of the page.
float Paginator::NotesHeight(uint32_t part, uint32_t markBegin, uint32_t markEnd, uint32_t lineBegin, uint32_t lineEnd) const {
    float height = 0;
    const ChunkLayout& layout = Part(part);
    for (uint32_t i = markBegin; i < markEnd; i++) {
        const NoteMark& mark = layout.marks[i];
        if (mark.id >= kEndnotes || mark.line < lineBegin || mark.line >= lineEnd) continue;
        const auto number = l_.noteNumbers.find(mark.id);
        if (number == l_.noteNumbers.end()) continue;
        const uint32_t note = l_.chunks + number->second - 1;
        if (std::find(notes_.begin(), notes_.end(), note) != notes_.end()) continue;
        height += NoteHeight(note);
    }
    // One too tall for the page goes on over the next ones.
    if (height > 0 && notes_.empty() && notesHeight_ == 0) height += kRuleSpace;
    return std::min(height, height_ * 0.6f);
}

void Paginator::TakeNotes(uint32_t part, uint32_t markBegin, uint32_t markEnd, uint32_t lineBegin, uint32_t lineEnd) {
    const float height = NotesHeight(part, markBegin, markEnd, lineBegin, lineEnd);
    if (height <= 0) return;
    const ChunkLayout& layout = Part(part);
    for (uint32_t i = markBegin; i < markEnd; i++) {
        const NoteMark& mark = layout.marks[i];
        if (mark.id >= kEndnotes || mark.line < lineBegin || mark.line >= lineEnd) continue;
        const auto number = l_.noteNumbers.find(mark.id);
        if (number == l_.noteNumbers.end()) continue;
        const uint32_t note = l_.chunks + number->second - 1;
        if (std::find(notes_.begin(), notes_.end(), note) == notes_.end()) notes_.push_back(note);
    }
    notesHeight_ = std::min(notesHeight_ + height, height_ - std::min(kLeastText, height_ / 2));
}

// The page's footnotes at its foot; what does not fit goes on the next page.
void Paginator::PlaceNotes() {
    std::vector<Rest> todo = std::move(carried_);
    carried_.clear();
    for (const uint32_t note : notes_) todo.push_back({note, 0, Part(note).items.empty() ? 0 : Part(note).items[0].lineBegin});
    if (todo.empty()) return;
    // How high they are together decides where they start.
    float needed = kRuleSpace;
    for (const Rest& rest : todo) {
        const ChunkLayout& part = Part(rest.part);
        for (size_t i = rest.item; i < part.items.size(); i++) {
            const Item& item = part.items[i];
            if (item.kind != Item::Kind::Paragraph && item.kind != Item::Kind::Row) continue;
            const float skipped = i == rest.item && rest.line < item.lineEnd ? part.lines[rest.line].y : 0;
            needed += item.before + item.height - skipped + item.after;
        }
    }
    const float bottom = height_;
    float y = std::max(stacker_.y, bottom - needed);
    l_.rects.push_back({0, top_ + y + kRuleSpace / 3, std::min(kRuleWidth, page_.width / 3), 0.5f, kRuleColor});
    y += kRuleSpace;
    bool full = false;
    for (const Rest& rest : todo) {
        if (full) {
            carried_.push_back(rest);
            continue;
        }
        const ChunkLayout& part = Part(rest.part);
        for (uint32_t i = rest.item; i < part.items.size() && !full; i++) {
            const Item& item = part.items[i];
            if (item.kind == Item::Kind::Row) {
                y += item.before;
                if (y + item.height > bottom + 1 && l_.placed.size() > page_.footBegin) {
                    carried_.push_back({rest.part, i, item.lineBegin});
                    full = true;
                    break;
                }
                Place(rest.part, i, item.lineBegin, item.lineEnd, y, 0, item.height);
                l_.placed.back().closes = true;
                y += item.height + item.after;
                continue;
            }
            if (item.kind != Item::Kind::Paragraph) continue;
            const uint32_t from = i == rest.item ? std::max(rest.line, item.lineBegin) : item.lineBegin;
            if (from == item.lineBegin) y += item.before;
            const float skipped = from < item.lineEnd ? part.lines[from].y : 0;
            uint32_t to = from;
            while (to < item.lineEnd && (y + part.lines[to].y + part.lines[to].height - skipped <= bottom + 1 || (to == from && l_.placed.size() == page_.footBegin))) to++;
            if (to > from) {
                Place(rest.part, i, from, to, y - skipped, 0, item.height);
                y += part.lines[to - 1].y + part.lines[to - 1].height - skipped;
            }
            if (to < item.lineEnd) {
                carried_.push_back({rest.part, i, to});
                full = true;
                break;
            }
            y += item.after;
        }
    }
}

// ---- the flow ----

// The height of what must be on one page with items[i], itself included: the items it is kept with and the
// least part of the block after them.
float Paginator::KeptHeight(const std::vector<Item>& items, size_t i, uint32_t part, bool& endless) const {
    const ChunkLayout& layout = Part(part);
    float height = 0, after = 0;
    endless = false;
    for (size_t k = i; k < items.size(); k++) {
        const Item& item = items[k];
        if (k - i > kMaxKept) {
            endless = true;
            return height;
        }
        if (item.kind == Item::Kind::Break) return height;
        if (item.kind == Item::Kind::BoxOpen || item.kind == Item::Kind::BoxClose) continue;
        height += k == i ? 0 : after + item.before;
        after = item.after;
        if (item.keepNext) {
            height += item.height;
            continue;
        }
        if (item.kind == Item::Kind::Row || item.keepLines || item.lineEnd - item.lineBegin <= 3) return height + item.height;
        const uint32_t least = item.widowControl ? 2 : 1;
        const Line& last = layout.lines[item.lineBegin + least - 1];
        return height + last.y + last.height;
    }
    return height;
}

void Paginator::PlaceParagraph(uint32_t part, const Item& item, uint32_t index, float before) {
    const ChunkLayout& layout = Part(part);
    uint32_t from = item.lineBegin;
    const uint32_t end = item.lineEnd;
    float gap = stacker_.Gap(before);
    for (;;) {
        if (pageEmpty_ && !keepBefore_) gap = 0;
        const float skipped = from < end ? layout.lines[from].y : 0;
        const float start = stacker_.y + gap;
        // How many of its lines the page takes, their footnotes with them.
        uint32_t to = from;
        while (to < end) {
            const Line& line = layout.lines[to];
            const float bottom = start + line.y + line.height - line.spare - skipped;
            const float notes = item.markBegin == item.markEnd ? 0 : NotesHeight(part, item.markBegin, item.markEnd, from, to + 1);
            if (bottom + notes > Bottom() + 0.05f && !(pageEmpty_ && to == from)) break;
            to++;
        }
        if (to < end && !pageEmpty_ && from == item.lineBegin && (item.keepLines && item.height <= height_)) to = from;
        if (to < end && item.widowControl && to > from) {
            // Two lines at least on either page.
            if (end - to == 1) to--;
            if (from == item.lineBegin && to - from == 1 && !pageEmpty_) to = from;
            if (to == from && pageEmpty_) to = from + 1;
        }
        if (to > from) {
            stacker_.Start(gap);
            const Line& last = layout.lines[to - 1];
            const float taken = last.y + last.height - skipped;
            TakeNotes(part, item.markBegin, item.markEnd, from, to);
            Place(part, index, from, to, stacker_.y - skipped, 0, item.height);
            stacker_.End(taken, item.after);
            pageEmpty_ = false;
        } else if (from == end) {
            // A paragraph without lines does not occur; keep going whatever comes.
            stacker_.Start(gap);
            stacker_.End(item.height, item.after);
            return;
        }
        if (to >= end) return;
        from = to;
        NextPage();
        gap = 0;
    }
}

void Paginator::PlaceRow(uint32_t part, const std::vector<Item>& items, size_t i, float before) {
    const ChunkLayout& layout = Part(part);
    const Item& item = items[i];
    float gap = stacker_.Gap(before);
    float top = 0;                 // what of it is placed already
    uint32_t doneLines = 0;
    for (;;) {
        if (pageEmpty_ && !keepBefore_) gap = 0;
        const float pad = top > 0 ? item.padTop : 0;   // a cell's text starts below its padding on each page
        float room = Bottom() - stacker_.y - gap - pad;
        const float left = item.height - top;
        const float notes = item.markBegin == item.markEnd ? 0 : NotesHeight(part, item.markBegin, item.markEnd, item.lineBegin, item.lineEnd);
        const bool last = i + 1 >= items.size() || items[i + 1].kind != Item::Kind::Row || items[i + 1].table != item.table;
        const auto place = [&](float bottom, float below) {
            stacker_.Start(gap);
            TakeNotes(part, item.markBegin, item.markEnd, item.lineBegin, item.lineEnd);
            Place(part, static_cast<uint32_t>(i), item.lineBegin, item.lineEnd, stacker_.y + pad - top, top, bottom);
            l_.placed.back().shown = pad;
            l_.placed.back().shownBelow = below;
            stacker_.End(pad + bottom - top + below, bottom >= item.height ? item.after : 0);
            pageEmpty_ = false;
        };
        if (left + notes <= room + 0.05f || (pageEmpty_ && (item.whole || left <= height_) && notes > 0)) {
            place(item.height, 0);
            l_.placed.back().closes = last;
            return;
        }
        // Part of it on this page: the lines of its cells that end above the page's bottom.
        room -= item.padBottom;
        float cut = 0;
        uint32_t lines = 0;
        if (!item.whole || item.height > height_) {
            for (uint32_t line = item.lineBegin; line < item.lineEnd; line++) {
                const Line& l = layout.lines[line];
                const float bottom = l.y + l.height;
                if (bottom <= top || bottom > top + room) continue;
                cut = std::max(cut, bottom);
                lines++;
            }
        }
        const bool splits = lines > 0 && cut > top && lines < item.lineEnd - item.lineBegin - doneLines;
        if (splits || pageEmpty_) {
            if (!splits) cut = std::min(item.height, top + std::max(room, 1.0f));   // taller than a page, without a line to cut at
            place(cut, std::min(item.padBottom, item.height - cut));
            l_.placed.back().closes = true;
            doneLines += lines;
            // The next page starts with the first line not on this one, which may begin above the cut.
            float next = item.height;
            for (uint32_t line = item.lineBegin; line < item.lineEnd; line++) {
                const Line& l = layout.lines[line];
                if (l.y + l.height > cut) next = std::min(next, l.y);
            }
            top = splits ? std::min(next, item.height) : cut;
            if (top >= item.height) return;
        } else if (l_.placed.size() > page_.placedBegin) {
            Placed& above = l_.placed.back();
            if (above.part == part && items[above.item].kind == Item::Kind::Row && items[above.item].table == item.table) above.closes = true;
        }
        NextPage();
        gap = 0;
        // The table's header rows again.
        size_t header = i;
        while (header > 0 && items[header - 1].kind == Item::Kind::Row && items[header - 1].table == item.table) header--;
        float headerHeight = 0;
        size_t headerEnd = header;
        while (headerEnd < i && items[headerEnd].header) headerHeight += items[headerEnd++].height;
        if (headerEnd > header && headerHeight < height_ / 2) {
            for (size_t k = header; k < headerEnd; k++) {
                Place(part, static_cast<uint32_t>(k), items[k].lineBegin, items[k].lineEnd, stacker_.y, 0, items[k].height);
                l_.placed.back().repeated = true;
                stacker_.End(items[k].height, 0);
            }
            pageEmpty_ = false;
        }
    }
}

// Blocks of a frame at the bottom of the page's text area.
void Paginator::PlaceFoot(uint32_t part, const std::vector<Item>& items, size_t begin, size_t end) {
    float height = 0, gap = 0;
    for (size_t i = begin; i < end; i++) {
        if (items[i].kind != Item::Kind::Paragraph) continue;
        height += (height > 0 ? gap + items[i].before : 0) + items[i].height;
        gap = items[i].after;
    }
    height += gap;
    float y = std::max(stacker_.y, height_ - height);
    footHeight_ = std::max(footHeight_, height_ - y);
    bool first = true;
    if (page_.footBegin == 0) page_.footBegin = static_cast<uint32_t>(l_.placed.size());
    gap = 0;
    for (size_t i = begin; i < end; i++) {
        if (items[i].kind != Item::Kind::Paragraph) continue;
        if (!first) y += gap + items[i].before;
        first = false;
        Place(part, static_cast<uint32_t>(i), items[i].lineBegin, items[i].lineEnd, y, 0, items[i].height);
        y += items[i].height;
        gap = items[i].after;
    }
    pageEmpty_ = false;
}

void Paginator::PlaceItem(uint32_t part, const std::vector<Item>& items, size_t i) {
    const Item& item = items[i];
    const ChunkLayout& layout = Part(part);
    if (item.kind == Item::Kind::Break) {
        NextPage();
        return;
    }
    if (item.kind == Item::Kind::BoxClose) {
        const Box& box = BoxOf(stacker_.boxes.back());
        stacker_.Leave(box);
        const Stacker::Open open = stacker_.boxes.back();
        AddBox(l_.rects, open.rects, box, layout.boxes[open.box], top_ + open.top, top_ + stacker_.y);
        stacker_.Pop();
        edges_ -= BottomEdge(box);
        return;
    }
    if (item.breakBefore && !pageEmpty_) NextPage();
    if (item.keepNext && !pageEmpty_) {
        // Room for it and what it is kept with, if a page can have both.
        bool endless = false;
        const float kept = KeptHeight(items, i, part, endless);
        if (!endless && kept <= height_ && stacker_.y + stacker_.Gap(item.before) + kept > Bottom() + 0.05f) NextPage();
    }
    if (item.kind == Item::Kind::BoxOpen) {
        const Box& box = layout.chunk->boxes[layout.boxes[item.index].box];
        size_t next = i + 1;
        while (next < items.size() && items[next].kind == Item::Kind::BoxOpen) next++;
        const Item* const block = next < items.size() ? &items[next] : nullptr;
        // The first lines of its first block are on the page of its top edge.
        float before = block && block->kind == Item::Kind::Paragraph ? block->before : 0;
        if (block && !pageEmpty_) {
            if (block->breakBefore) {
                NextPage();
            } else {
                bool endless = false;
                const float edge = box.borders.top.width + box.padding.top + box.borders.bottom.width + box.padding.bottom;
                const float kept = KeptHeight(items, next, part, endless) + edge;
                if (!endless && kept <= height_ && stacker_.y + stacker_.Gap(before) + kept > Bottom() + 0.05f) NextPage();
            }
        }
        if (pageEmpty_ && !keepBefore_ && l_.flow->paged) before = -stacker_.Gap(0);
        stacker_.Enter(box, {part, item.index, 0, l_.rects.size()}, before);
        edges_ += BottomEdge(box);
        return;
    }
    // Paragraphs of one style that ask for it stand without space between them.
    const bool alike = previous_ && previous_->kind == Item::Kind::Paragraph && item.kind == Item::Kind::Paragraph && previous_->name == item.name;
    if (alike && previous_->contextual) stacker_.Owe(0);
    const float before = stacker_.Before(alike && item.contextual ? 0 : item.before);
    if (item.kind == Item::Kind::Row) PlaceRow(part, items, i, before);
    else PlaceParagraph(part, item, static_cast<uint32_t>(i), before);
    previous_ = &item;
}

void Paginator::PlacePart(uint32_t part) {
    const ChunkLayout& layout = Part(part);
    const std::vector<Item>& items = layout.items;
    const Flow& flow = *l_.flow;
    // Where sections end in it, by the paragraph before.
    size_t i = 0;
    if (part > 0 && part < l_.chunks && !stacker_.boxes.empty() && !items.empty() && items[0].kind == Item::Kind::BoxOpen) {
        // The box the chunk before ended in goes on.
        stacker_.boxes.back().part = part;
        stacker_.boxes.back().box = items[0].index;
        i = 1;
    }
    const auto endsSection = [&](const Item& item) {
        if (part >= l_.chunks || section_ + 1 >= flow.sections.size()) return false;
        const Section& next = flow.sections[section_ + 1];
        if (next.chunk != part && !(next.chunk == part + 1 && next.node == 0)) return false;
        // Sections begin after a paragraph at the top level: the node after it is the section's first.
        const std::vector<Node>& nodes = layout.chunk->nodes;
        const uint32_t begin = next.chunk == part ? next.node : static_cast<uint32_t>(nodes.size());
        return item.kind == Item::Kind::Paragraph && begin > 0 && nodes[begin - 1].kind == Node::Kind::Paragraph && nodes[begin - 1].index == item.index;
    };
    for (; i < items.size(); i++) {
        const Item& item = items[i];
        if (item.kind == Item::Kind::BoxOpen && layout.chunk->boxes[layout.boxes[item.index].box].foot) {
            size_t end = i + 1;
            while (end < items.size() && !(items[end].kind == Item::Kind::BoxClose && items[end].index == item.index)) end++;
            PlaceFoot(part, items, i + 1, end);
            i = end;
            continue;
        }
        const bool last = i + 1 == items.size();
        if (last && item.kind == Item::Kind::BoxClose && part + 1 < l_.chunks && layout.chunk->joins) break;   // the next chunk goes on with it
        PlaceItem(part, items, i);
        if (endsSection(item)) {
            section_++;
            const Section& section = flow.sections[section_];
            if (!section.continuous || section.width != page_.width || section.height != page_.height) {
                EndPage();
                if (section.restart >= 0) number_ = section.restart - 1;
                StartPage();
            }
        }
    }
}

void Paginator::Pages(const std::vector<uint32_t>& endnotes) {
    if (l_.flow->sections[0].restart >= 0) number_ = l_.flow->sections[0].restart - 1;
    StartPage();
    keepBefore_ = true;
    for (uint32_t part = 0; part < l_.chunks; part++) PlacePart(part);
    if (!endnotes.empty()) {
        // A short rule, then the notes.
        const Item* const none = nullptr;
        previous_ = none;
        if (stacker_.y + kRuleSpace * 2 + 14 > Bottom()) NextPage();
        stacker_.Start(stacker_.Gap(kRuleSpace));
        l_.rects.push_back({0, top_ + stacker_.y, std::min(kRuleWidth, page_.width / 3), 0.5f, kRuleColor});
        stacker_.End(kRuleSpace / 2, 0);
        for (const uint32_t part : endnotes) PlacePart(part);
    }
    EndPage();
    while (!carried_.empty()) {
        const size_t left = carried_.size(), line = carried_[0].line;
        StartPage();
        EndPage();
        if (!carried_.empty() && carried_.size() == left && carried_[0].line == line) break;   // nothing moved
    }
}

// One page a chapter, as long as it is.
void Paginator::Sheets(const LayoutParams& params) {
    const Flow& flow = *l_.flow;
    for (size_t sheet = 0; sheet < flow.sheets.size(); sheet++) {
        const uint32_t begin = flow.sheets[sheet], end = sheet + 1 < flow.sheets.size() ? flow.sheets[sheet + 1] : l_.chunks;
        page_ = Page();
        page_.section = static_cast<uint32_t>(sheet);
        page_.number = static_cast<int>(sheet + 1);
        page_.width = params.sheetWidth;
        page_.left = params.sheetMargin;
        page_.placedBegin = static_cast<uint32_t>(l_.placed.size());
        page_.rectBegin = static_cast<uint32_t>(l_.rects.size());
        top_ = params.sheetMargin;
        height_ = 1e9f;
        pageEmpty_ = true;
        keepBefore_ = false;
        previous_ = nullptr;
        stacker_ = Stacker(flow);
        for (uint32_t part = begin; part < end; part++) PlacePart(part);
        page_.footBegin = page_.placedEnd = static_cast<uint32_t>(l_.placed.size());
        page_.rectEnd = static_cast<uint32_t>(l_.rects.size());
        page_.height = stacker_.y + 2 * params.sheetMargin;
        l_.pages.push_back(page_);
    }
}

} // namespace

// ---- emoji ------------------------------------------------------------------------------------------------

// What was composed the other way is forgotten.
void Layouter::Impl::SetEmoji(bool on) {
    if (on == emoji) return;
    emoji = on;
    kept.clear();
    keptNotes.clear();
    composer.SetEmoji(on ? &fonts : nullptr);
}

// The emoji of headers and footers, so that the UI thread, which lays those out, has their advances at hand.
void Layouter::Impl::MeasureBands(const Flow& flow) {
    for (const std::shared_ptr<const Chunk>& band : flow.bands) {
        for (size_t at = 0; at < band->text.size();) {
            const size_t length = text::EmojiLength(band->text, at);
            if (length != 0) fonts.EmojiAdvance(std::string_view(band->text).substr(at, length));
            at += std::max<size_t>(length, 1);
        }
    }
}

// ---- numbers ----------------------------------------------------------------------------------------------

void Layouter::Impl::TakeStyles(const Flow& flow, Layout& layout) {
    styles.Take(flow);
    layout.faces = styles.Faces();
    layout.styleFaces.reserve(flow.styles->chars.size());
    for (size_t style = 0; style < flow.styles->chars.size(); style++) layout.styleFaces.push_back(styles.Of(static_cast<uint16_t>(style)).index);
}

Layouter::Impl::Kept Layouter::Impl::Facts(const std::shared_ptr<const Chunk>& chunk) {
    Kept kept;
    kept.chunk = chunk;
    for (uint32_t i = 0; i < chunk->paragraphs.size(); i++) {
        if (chunk->paragraphs[i].item) kept.listItems.push_back(i);
    }
    for (const Run& run : chunk->runs) {
        if (run.object == kNone) continue;
        const Object& object = chunk->objects[run.object];
        if (object.kind == ObjectKind::NoteMark) kept.noteMarks.push_back(object.id);
        if (object.kind == ObjectKind::Picture && object.media != kNone && (object.width <= 0 || object.height <= 0)) {
            kept.ownSized.push_back(object.media);
        }
    }
    return kept;
}

namespace {

const ListDefinition* DefinitionOf(const Flow& flow, const Chunk& chunk, const Paragraph& paragraph) {
    const std::vector<ListDefinition>& lists = chunk.lists.empty() ? flow.lists : chunk.lists;
    return paragraph.list < lists.size() ? &lists[paragraph.list] : nullptr;
}

void AppendNumber(std::string& out, int value, uint8_t format) {
    if (format == 1 || format == 2) {
        // a, b, ... z, aa, bb, ... as Word goes on.
        if (value <= 0) return;
        const char letter = static_cast<char>((format == 1 ? 'a' : 'A') + (value - 1) % 26);
        out.append(static_cast<size_t>(std::min((value - 1) / 26 + 1, 20)), letter);
        return;
    }
    if (format == 3 || format == 4) {
        static constexpr struct {
            int value;
            const char* lower;
            const char* upper;
        } kRoman[] = {{1000, "m", "M"}, {900, "cm", "CM"}, {500, "d", "D"}, {400, "cd", "CD"}, {100, "c", "C"}, {90, "xc", "XC"}, {50, "l", "L"},
                      {40, "xl", "XL"}, {10, "x", "X"},    {9, "ix", "IX"}, {5, "v", "V"},     {4, "iv", "IV"}, {1, "i", "I"}};
        if (value > 0 && value < 5000) {
            for (const auto& entry : kRoman) {
                for (; value >= entry.value; value -= entry.value) out += format == 3 ? entry.lower : entry.upper;
            }
            return;
        }
    }
    char buffer[12];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, result.ptr);
}

} // namespace

std::string MarkerText(const Layout& layout, const Chunk& chunk, const Paragraph& paragraph, uint32_t label) {
    const ListDefinition* const list = DefinitionOf(*layout.flow, chunk, paragraph);
    if (!list || paragraph.listLevel >= list->levels.size() || label >= layout.labels.size()) return {};
    const ListLevel& level = list->levels[paragraph.listLevel];
    if (!level.ordered) return level.text;
    std::string out;
    for (size_t i = 0; i < level.text.size(); i++) {
        if (level.text[i] != '%' || i + 1 >= level.text.size() || level.text[i + 1] < '1' || level.text[i + 1] > '9') {
            out += level.text[i];
            continue;
        }
        const size_t of = static_cast<size_t>(level.text[++i] - '1');
        uint32_t at = label;
        for (size_t up = paragraph.listLevel; up > of && at != kNone; up--) at = layout.labels[at].parent;
        AppendNumber(out, at != kNone ? layout.labels[at].value : 1, of < list->levels.size() ? list->levels[of].format : 0);
    }
    return out;
}

// How much farther a marker too wide for its indent moves the text beside it.
float Layouter::Impl::MarkerPush(const Flow& flow, const Chunk& chunk, const Paragraph& paragraph, const Layout& layout, uint32_t label) {
    const ParagraphStyle& style = flow.styles->paragraphs[paragraph.style];
    const float room = std::max(0.0f, -style.first);
    const ComposeStyles::Font& font = styles.Of(style.mark);
    // Two digits and a stop fit in the usual quarter inch.
    if (layout.labels[label].value < 100 && paragraph.listLevel == 0 && room >= 1.5f * font.size) return 0;
    const std::string text = MarkerText(layout, chunk, paragraph, label);
    const float width = (font.face->Width(text) + 0.25f) * font.size;
    return width > room ? width - room : 0;
}

// The numbers of list items and notes over the whole document.
void Layouter::Impl::Number(const Flow& flow, const std::vector<Kept>& parts, size_t chunks, Layout& layout,
                            std::vector<std::vector<float>>& pushes) {
    struct Counter {
        int value[9];
        uint32_t label[9];
        bool started[9];
    };
    std::map<uint32_t, Counter> counters;
    std::map<uint32_t, bool> begun;   // lists of the flow whose own starts are used
    pushes.assign(parts.size(), {});
    layout.partLabels.reserve(parts.size() + 1);
    for (size_t part = 0; part < parts.size(); part++) {
        const Chunk& chunk = *parts[part].chunk;
        layout.partLabels.push_back(static_cast<uint32_t>(layout.labels.size()));
        const bool own = !chunk.lists.empty();
        if (own || part >= chunks) {
            counters.clear();
            begun.clear();
        }
        for (size_t ordinal = 0; ordinal < parts[part].listItems.size(); ordinal++) {
            const Paragraph& paragraph = chunk.paragraphs[parts[part].listItems[ordinal]];
            const ListDefinition* const list = DefinitionOf(flow, chunk, paragraph);
            Label label;
            const uint32_t index = static_cast<uint32_t>(layout.labels.size());
            if (!list || paragraph.listLevel >= list->levels.size()) {
                layout.labels.push_back(label);
                continue;
            }
            Counter& counter = counters.emplace(list->counter, Counter{}).first->second;
            if (begun.emplace(paragraph.list, true).second) {
                for (size_t level = 0; level < 9; level++) {
                    if (list->restart[level]) counter.started[level] = false;
                }
            }
            const size_t at = std::min<size_t>(paragraph.listLevel, 8);
            counter.value[at] = counter.started[at] ? counter.value[at] + 1 : list->levels[at].start;
            counter.started[at] = true;
            for (size_t deeper = at + 1; deeper < 9; deeper++) counter.started[deeper] = false;
            label.value = counter.value[at];
            label.parent = at > 0 && counter.started[at - 1] ? counter.label[at - 1] : kNone;
            counter.label[at] = index;
            layout.labels.push_back(label);
            if (flow.paged && list->levels[at].ordered) {
                const float push = MarkerPush(flow, chunk, paragraph, layout, index);
                if (push > 0) {
                    pushes[part].resize(ordinal + 1, 0);
                    pushes[part][ordinal] = push;
                }
            }
        }
    }
    layout.partLabels.push_back(static_cast<uint32_t>(layout.labels.size()));
}

// ---- the layouter -------------------------------------------------------------------------------------------

Layouter::Layouter(FontLibrary& fonts) : impl_(new Impl(fonts)) {}
Layouter::~Layouter() = default;

std::shared_ptr<const Layout> Layouter::LayOut(const std::shared_ptr<const Flow>& flow, const LayoutParams& params, const std::atomic<bool>* cancel) {
    Impl& r = *impl_;
    std::shared_ptr<Layout> layout = std::make_shared<Layout>();
    layout->flow = flow;
    layout->chunks = static_cast<uint32_t>(flow->chunks.size());
    r.SetEmoji(r.fonts.Emoji());
    layout->emoji = r.emoji;
    if (r.emoji) r.MeasureBands(*flow);
    r.TakeStyles(*flow, *layout);

    // The chunks of the flow, with what is kept of them from the last one: the same ones at its start, then
    // the same ones at its end.
    std::vector<Impl::Kept> parts;
    parts.reserve(flow->chunks.size() + flow->notes.size());
    std::vector<Impl::Kept>& old = r.kept;
    size_t head = 0, tail = 0;
    while (head < old.size() && head < flow->chunks.size() && old[head].chunk == flow->chunks[head]) head++;
    while (tail < old.size() - head && tail < flow->chunks.size() - head &&
           old[old.size() - 1 - tail].chunk == flow->chunks[flow->chunks.size() - 1 - tail]) {
        tail++;
    }
    for (size_t i = 0; i < flow->chunks.size(); i++) {
        if (i < head) parts.push_back(std::move(old[i]));
        else if (i >= flow->chunks.size() - tail) parts.push_back(std::move(old[old.size() - (flow->chunks.size() - i)]));
        else parts.push_back(Impl::Facts(flow->chunks[i]));
    }

    // Notes count in the order of their first references, those a note refers to after it.
    std::vector<uint32_t> endnotes;
    const auto refer = [&](const std::vector<uint32_t>& ids) {
        for (const uint32_t id : ids) {
            const auto note = flow->notes.find(id);
            if (note == flow->notes.end() || !layout->noteNumbers.emplace(id, static_cast<uint32_t>(layout->noteIds.size() + 1)).second) continue;
            layout->noteIds.push_back(id);
            const auto keptNote = r.keptNotes.find(note->second.get());
            if (id >= kEndnotes) endnotes.push_back(static_cast<uint32_t>(parts.size()));
            if (keptNote != r.keptNotes.end()) parts.push_back(std::move(keptNote->second));
            else parts.push_back(Impl::Facts(note->second));
        }
    };
    for (size_t i = 0; i < flow->chunks.size(); i++) refer(parts[i].noteMarks);
    for (size_t i = flow->chunks.size(); i < parts.size(); i++) {
        const std::vector<uint32_t> ids = parts[i].noteMarks;   // `parts` grows
        refer(ids);
    }

    std::vector<std::vector<float>> pushes;
    r.Number(*flow, parts, flow->chunks.size(), *layout, pushes);

    // Each part in its section's width, unless it is laid out so already.
    bool cancelled = false;
    size_t section = 0;
    for (size_t i = 0; i < parts.size() && !cancelled; i++) {
        float width = params.sheetWidth - 2 * params.sheetMargin, maxHeight = 1e6f;
        if (flow->paged) {
            if (i >= flow->chunks.size()) section = flow->sections.size() - 1;
            while (i < flow->chunks.size() && section + 1 < flow->sections.size() &&
                   (flow->sections[section + 1].chunk < i || (flow->sections[section + 1].chunk == i && flow->sections[section + 1].node == 0))) {
                section++;
            }
            const Section& s = flow->sections[section];
            width = s.width - s.margin.left - s.margin.right;
            maxHeight = s.height - s.margin.top - s.margin.bottom - 24;
        }
        ChunkNumbers numbers;
        numbers.notes = &layout->noteNumbers;
        numbers.note = i >= flow->chunks.size() ? static_cast<uint32_t>(i - flow->chunks.size() + 1) : 0;
        numbers.pushes = std::move(pushes[i]);
        uint64_t key = numbers.note;
        for (const uint32_t id : parts[i].noteMarks) {
            const auto number = layout->noteNumbers.find(id);
            key = key * 0x9E3779B97F4A7C15ull + (number != layout->noteNumbers.end() ? number->second : 0) + 1;
        }
        for (const uint32_t media : parts[i].ownSized) key = key * 0x9E3779B97F4A7C15ull + flow->media[media].key;
        if (!numbers.pushes.empty()) {
            key ^= HashBytes(std::string_view(reinterpret_cast<const char*>(numbers.pushes.data()), numbers.pushes.size() * sizeof(float)));
        }
        Impl::Kept& kept = parts[i];
        if (kept.layout && kept.layout->width == width && kept.layout->numbers == key && kept.maxHeight == maxHeight) continue;
        if (cancel && cancel->load(std::memory_order_relaxed)) cancelled = true;
        else {
            std::shared_ptr<ChunkLayout> made = r.composer.Compose(*flow, kept.chunk, width, maxHeight, numbers);
            made->numbers = key;
            kept.layout = std::move(made);
            kept.maxHeight = maxHeight;
        }
    }

    if (!cancelled) {
        layout->parts.reserve(parts.size());
        for (const Impl::Kept& kept : parts) layout->parts.push_back(kept.layout);
        Paginator paginator(*layout);
        if (flow->paged) paginator.Pages(endnotes);
        else paginator.Sheets(params);
    }
    r.keptNotes.clear();
    for (size_t i = flow->chunks.size(); i < parts.size(); i++) r.keptNotes.emplace(parts[i].chunk.get(), std::move(parts[i]));
    parts.resize(flow->chunks.size());
    r.kept = std::move(parts);
    if (cancelled) return nullptr;
    return layout;
}

std::shared_ptr<const Layout> Layouter::LayOutBand(const Layout& body, uint32_t band, float width, int page, int pages) {
    const std::shared_ptr<const Flow>& flow = body.flow;
    std::shared_ptr<Layout> layout = std::make_shared<Layout>();
    layout->flow = flow;
    layout->emoji = body.emoji;
    impl_->SetEmoji(body.emoji);
    impl_->TakeStyles(*flow, *layout);
    ChunkNumbers numbers;
    numbers.page = page;
    numbers.pages = pages;
    layout->parts.push_back(impl_->composer.Compose(*flow, flow->bands[band], width, 1e6f, numbers));
    layout->chunks = 1;
    layout->partLabels = {0, 0};
    return layout;
}

// ---- inside a line ---------------------------------------------------------------------------------------------

std::string_view TextOf(const ChunkLayout& part, const Span& span) {
    if (span.object != kNone) return part.TextOf(span.object);
    return part.chunk->Text(span.begin, span.end);
}

namespace {

// Where the text position `at` in or at the end of a span is.
float XIn(const Layout& layout, const ChunkLayout& part, const Span& span, uint32_t at) {
    if (at >= span.end) return span.fromRight ? span.x : span.x + span.width;
    float x = span.fromRight ? span.x + span.width : span.x;
    if (span.object != kNone || part.chunk->text[span.begin] == '\t') return x;
    Walk(part, span, layout.FaceOf(span), [&](uint32_t begin, uint32_t length, uint32_t, float advance) {
        if (begin + length > at) return false;
        x += span.fromRight ? -advance : advance;
        return true;
    });
    return x;
}

} // namespace

float XOf(const Layout& layout, const ChunkLayout& part, const Line& line, uint32_t at) {
    if (line.mixed) {
        // In the span that has it, else behind the one that ends last before it.
        const Span* before = nullptr;
        for (uint32_t i = line.spanBegin; i < line.spanEnd; i++) {
            const Span& span = part.spans[i];
            if (at >= span.begin && at < span.end) return XIn(layout, part, span, at);
            if (span.end <= at && (!before || span.end > before->end)) before = &span;
        }
        return before ? XIn(layout, part, *before, at) : line.x;
    }
    float x = line.spanBegin < line.spanEnd ? part.spans[line.spanBegin].x : line.x;
    for (uint32_t i = line.spanBegin; i < line.spanEnd; i++) {
        const Span& span = part.spans[i];
        if (at < span.begin) return x;
        if (at >= span.end) {
            x = span.x + span.width;
            continue;
        }
        return XIn(layout, part, span, at);
    }
    return x;
}

void Stretches(const Layout& layout, const ChunkLayout& part, const Line& line, uint32_t begin, uint32_t end,
               std::vector<std::pair<float, float>>& stretches) {
    stretches.clear();
    if (!line.mixed) {
        stretches.emplace_back(XOf(layout, part, line, begin), XOf(layout, part, line, end));
        return;
    }
    for (uint32_t i = line.spanBegin; i < line.spanEnd; i++) {
        const Span& span = part.spans[i];
        const uint32_t from = std::max(begin, span.begin), to = std::min(end, span.end);
        if (from >= to) continue;
        const float a = XIn(layout, part, span, from), b = XIn(layout, part, span, to);
        if (!stretches.empty() && std::min(a, b) - stretches.back().second < 0.01f) stretches.back().second = std::max(a, b);
        else stretches.emplace_back(std::min(a, b), std::max(a, b));
    }
}

uint32_t PositionAt(const Layout& layout, const ChunkLayout& part, const Line& line, float x) {
    if (line.spanBegin == line.spanEnd) return line.begin;
    uint32_t at = part.spans[line.spanBegin].begin;
    for (uint32_t i = line.spanBegin; i < line.spanEnd; i++) {
        const Span& span = part.spans[i];
        if (x < span.x) return line.mixed && i == line.spanBegin && span.fromRight ? span.end : at;
        at = span.fromRight ? span.begin : span.end;
        if (x >= span.x + span.width) continue;
        if (span.object != kNone || part.chunk->text[span.begin] == '\t') return x < span.x + span.width / 2 ? span.begin : span.end;
        // From the right the same, seen in a mirror.
        const float to = span.fromRight ? 2 * span.x + span.width - x : x;
        float pen = span.x;
        uint32_t found = span.end;
        Walk(part, span, layout.FaceOf(span), [&](uint32_t begin, uint32_t length, uint32_t, float advance) {
            if (to < pen + advance / 2) {
                found = begin;
                return false;
            }
            pen += advance;
            found = begin + length;
            return true;
        });
        return found;
    }
    return at;
}

} // namespace rgui::doc
