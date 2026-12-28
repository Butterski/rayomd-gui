// SPDX-License-Identifier: Apache-2.0
#include "doc/pagemap.h"

#include "text/unicode.h"

#include <algorithm>

namespace rgui::doc {
namespace {

uint32_t Decode(std::string_view text, uint32_t at, uint32_t& length) {
    size_t bytes = 1;
    const uint32_t cp = CharacterAt(text, at, bytes);
    length = static_cast<uint32_t>(bytes);
    return cp;
}

// A character the one before it carries: marks, joiners, variation selectors.
bool Extends(uint32_t cp) {
    return cp >= 0x300 && cp != 0x3000 && (text::CellWidth(cp) == 0 || cp == 0x200D) && cp != 0x200B;
}

// The end of the character at `at`, what it carries included, or of the emoji it begins.
uint32_t CharacterEnd(const ChunkLayout& part, uint32_t at, uint32_t end) {
    if (const PlacedEmoji* const emoji = part.EmojiAt(at)) return emoji->end;
    const std::string_view text = part.chunk->text;
    uint32_t length = 1;
    uint32_t cp = Decode(text, at, length);
    at += length;
    while (at < end) {
        const uint32_t next = Decode(text, at, length);
        if (!Extends(next) && cp != 0x200D) break;
        cp = next;
        at += length;
    }
    return at;
}

uint32_t CharacterStart(const ChunkLayout& part, uint32_t begin, uint32_t at) {
    const std::string_view text = part.chunk->text;
    for (;;) {
        do at--;
        while (at > begin && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80);
        if (const PlacedEmoji* const emoji = part.EmojiAt(at)) return emoji->begin;
        uint32_t length = 1;
        if (at <= begin || !Extends(Decode(text, at, length))) return at;
    }
}

bool WordCharacter(uint32_t cp) {
    return (cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || cp == '_' ||
           (cp >= 0x80 && cp != 0xFFFC && !text::IsWhiteSpace(cp) && !(cp >= 0x2010 && cp <= 0x203A));
}

} // namespace

PageMap::PageMap(std::shared_ptr<const Layout> layout, Ghost ghost, std::shared_ptr<const ReferenceWriter> references)
    : layout_(std::move(layout)), ghost_(ghost), references_(std::move(references)) {
    const Layout& l = *layout_;
    partStart_.assign(l.parts.size() + 1, 0);
    for (const Placed& placed : l.placed) {
        if (!placed.repeated) partStart_[placed.part + 1]++;
    }
    for (size_t i = 1; i < partStart_.size(); i++) partStart_[i] += partStart_[i - 1];
    entries_.resize(partStart_.back());
    std::vector<uint32_t> next(partStart_.begin(), partStart_.end() - 1);
    for (uint32_t page = 0; page < l.pages.size(); page++) {
        for (uint32_t i = l.pages[page].placedBegin; i < l.pages[page].placedEnd; i++) {
            if (!l.placed[i].repeated) entries_[next[l.placed[i].part]++] = {i, page};
        }
    }
    // Pages come in the text's order; only a frame at a page's foot does not, and stays by itself.
    for (size_t part = 0; part < l.parts.size(); part++) {
        const auto begin = entries_.begin() + partStart_[part], end = entries_.begin() + partStart_[part + 1];
        const auto before = [&](const Entry& a, const Entry& b) {
            const Placed &x = l.placed[a.placed], &y = l.placed[b.placed];
            return x.item != y.item ? x.item < y.item : x.lineBegin != y.lineBegin ? x.lineBegin < y.lineBegin : x.top < y.top;
        };
        if (!std::is_sorted(begin, end, before)) std::sort(begin, end, before);
    }
}

// ---- on the page -------------------------------------------------------------------------------------

const Item& PageMap::ItemOfLine(const ChunkLayout& part, uint32_t line, uint32_t& index) const {
    // Items without lines (boxes, breaks) name the line after them.
    auto found = std::upper_bound(part.items.begin(), part.items.end(), line, [](uint32_t at, const Item& item) { return at < item.lineEnd; });
    while (found != part.items.end() && found->lineBegin == found->lineEnd) ++found;
    if (found == part.items.end()) --found;
    index = static_cast<uint32_t>(found - part.items.begin());
    return *found;
}

uint32_t PageMap::LineOf(const TextPosition& p) const {
    const ChunkLayout& part = *layout_->parts[p.part];
    // Lines go through the paragraphs in their order.
    const auto begin = std::partition_point(part.lines.begin(), part.lines.end(), [&](const Line& line) { return line.paragraph < p.paragraph; });
    const auto end = std::partition_point(begin, part.lines.end(), [&](const Line& line) { return line.paragraph == p.paragraph; });
    if (begin == end) return kNone;
    auto line = std::partition_point(begin, end, [&](const Line& l) { return l.end <= p.at; });
    if (line == end) --line;
    return static_cast<uint32_t>(line - part.lines.begin());
}

LinePlace PageMap::Place(const TextPosition& p) const {
    LinePlace place;
    if (!p.Valid() || p.part >= layout_->parts.size()) return place;
    const uint32_t line = LineOf(p);
    if (line == kNone) return place;
    const ChunkLayout& part = *layout_->parts[p.part];
    uint32_t index = 0;
    const Item& item = ItemOfLine(part, line, index);
    const auto begin = entries_.begin() + partStart_[p.part], end = entries_.begin() + partStart_[p.part + 1];
    auto entry = std::partition_point(begin, end, [&](const Entry& e) { return layout_->placed[e.placed].item < index; });
    const float bottom = part.lines[line].y + part.lines[line].height;
    for (; entry != end && layout_->placed[entry->placed].item == index; ++entry) {
        const Placed& placed = layout_->placed[entry->placed];
        const bool here = item.kind == Item::Kind::Row ? bottom > placed.top && (bottom <= placed.bottom || placed.bottom >= item.height)
                                                       : line >= placed.lineBegin && line < placed.lineEnd;
        if (!here) continue;
        place.page = entry->page;
        place.line = line;
        place.y = placed.y + part.lines[line].y;
        break;
    }
    return place;
}

float PageMap::X(const TextPosition& p, const LinePlace& place) const {
    const ChunkLayout& part = *layout_->parts[p.part];
    return layout_->pages[place.page].left + XOf(*layout_, part, part.lines[place.line], p.at);
}

TextPosition PageMap::At(uint32_t page, float x, float y, bool* exact) const {
    return Outside(NearestTo(page, x, y, exact), Side::Near);
}

TextPosition PageMap::Outside(TextPosition p, Side side) const {
    if (!p.Valid()) return p;
    const Paragraph& paragraph = ParagraphOf(p);
    const std::vector<Piece>& pieces = ChunkOf(p).pieces;
    const auto begin = pieces.begin() + paragraph.pieceBegin, end = pieces.begin() + paragraph.pieceEnd;
    auto first = std::partition_point(begin, end, [&](const Piece& piece) { return piece.end <= p.at; });
    if (first == end || first->copied || first->begin > p.at) return p;
    // The thing's texts, each in the style of its own, all name its source.
    auto last = first;
    const auto same = [&](const Piece& piece) { return !piece.copied && piece.source == last->source && piece.sourceEnd == last->sourceEnd; };
    while (first != begin && same(*(first - 1))) --first;
    while (last + 1 != end && same(*(last + 1))) ++last;
    if (first->begin == p.at) return p;
    if (side == Side::Near) side = p.at - first->begin <= last->end - p.at ? Side::Begin : Side::End;
    p.at = side == Side::Begin ? first->begin : last->end;
    return p;
}

TextPosition PageMap::NearestTo(uint32_t page, float x, float y, bool* exact) const {
    TextPosition best;
    if (exact) *exact = false;
    if (page >= layout_->pages.size()) return best;
    const Page& p = layout_->pages[page];
    const float left = x - p.left;
    float bestDown = 1e9f, bestAcross = 1e9f;
    const Line* bestLine = nullptr;
    for (uint32_t i = p.placedBegin; i < p.placedEnd; i++) {
        const Placed& placed = layout_->placed[i];
        if (placed.repeated) continue;
        const ChunkLayout& part = *layout_->parts[placed.part];
        const Item& item = part.items[placed.item];
        const bool row = item.kind == Item::Kind::Row;
        // Far away blocks are passed over whole.
        const float top = placed.y + placed.top, bottom = placed.y + placed.bottom;
        const float away = y < top ? top - y : y > bottom ? y - bottom : 0;
        if (away > bestDown) continue;
        for (uint32_t k = placed.lineBegin; k < placed.lineEnd; k++) {
            const Line& line = part.lines[k];
            if (row && (line.y + line.height <= placed.top || (line.y + line.height > placed.bottom && placed.bottom < item.height))) continue;
            const float lineTop = placed.y + line.y, lineBottom = lineTop + line.height;
            float down = y < lineTop ? lineTop - y : y > lineBottom ? y - lineBottom : 0;
            const float across = left < line.x ? line.x - left : left > line.x + line.width ? left - line.x - line.width : 0;
            // In a row a point belongs to the cell above or below it, not to the line beside.
            if (row && across == 0 && away == 0) down = std::min(down, 0.5f);
            if (down > bestDown || (down == bestDown && across >= bestAcross)) continue;
            bestDown = down;
            bestAcross = across;
            bestLine = &line;
            best = {placed.part, line.paragraph, 0};
        }
    }
    if (!bestLine) return best;
    const ChunkLayout& part = *layout_->parts[best.part];
    best.at = PositionAt(*layout_, part, *bestLine, left);
    if (exact && bestDown == 0 && bestLine->spanBegin < bestLine->spanEnd) {
        const Span &first = part.spans[bestLine->spanBegin], &last = part.spans[bestLine->spanEnd - 1];
        *exact = left >= first.x && left < last.x + last.width;
    }
    return best;
}

PageMap::Hit PageMap::HitAt(uint32_t page, float x, float y) const {
    Hit hit;
    bool exact = false;
    const TextPosition at = NearestTo(page, x, y, &exact);
    hit.position = Outside(at, Side::Near);
    if (!at.Valid() || !exact) return hit;
    const ChunkLayout& part = *layout_->parts[at.part];
    LinePlace place = Place(at);
    if (!place.Valid()) return hit;
    const float left = x - layout_->pages[page].left;
    // The position at a wrapped line's end is the next line's: look at the lines beside it too.
    for (uint32_t line = place.line > 0 ? place.line - 1 : 0; line <= place.line; line++) {
        const Line& l = part.lines[line];
        if (l.paragraph != at.paragraph) continue;
        for (uint32_t i = l.spanBegin; i < l.spanEnd; i++) {
            const Span& span = part.spans[i];
            if (left < span.x || left >= span.x + span.width) continue;
            if (at.at < span.begin || at.at > span.end) continue;
            hit.part = at.part;
            hit.link = span.link;
            hit.object = span.object;
        }
    }
    return hit;
}

TextPosition PageMap::Anchor(std::string_view name) const {
    for (uint32_t part = 0; part < layout_->chunks; part++) {
        const Chunk& chunk = *layout_->parts[part]->chunk;
        for (const doc::Anchor& anchor : chunk.anchors) {
            if (chunk.Text(anchor.begin, anchor.end) != name || anchor.paragraph >= chunk.paragraphs.size()) continue;
            return {part, anchor.paragraph, chunk.paragraphs[anchor.paragraph].textBegin};
        }
    }
    return {};
}

// ---- in reading order ----------------------------------------------------------------------------------

bool PageMap::Shown(uint32_t part, uint32_t paragraph) const {
    return Place({part, paragraph, layout_->parts[part]->chunk->paragraphs[paragraph].textBegin}).Valid();
}

TextPosition PageMap::First() const {
    for (uint32_t part = 0; part < layout_->parts.size(); part++) {
        const Chunk& chunk = *layout_->parts[part]->chunk;
        for (uint32_t i = 0; i < chunk.paragraphs.size(); i++) {
            if (Shown(part, i)) return {part, i, chunk.paragraphs[i].textBegin};
        }
    }
    return {};
}

TextPosition PageMap::Last() const {
    for (size_t part = layout_->parts.size(); part-- > 0;) {
        const Chunk& chunk = *layout_->parts[part]->chunk;
        for (size_t i = chunk.paragraphs.size(); i-- > 0;) {
            if (Shown(static_cast<uint32_t>(part), static_cast<uint32_t>(i))) {
                return {static_cast<uint32_t>(part), static_cast<uint32_t>(i), chunk.paragraphs[i].textEnd};
            }
        }
    }
    return {};
}

TextPosition PageMap::Next(const TextPosition& p) const {
    if (!p.Valid()) return First();
    const ChunkLayout& laid = *layout_->parts[p.part];
    const Chunk& chunk = *laid.chunk;
    const Paragraph& paragraph = chunk.paragraphs[p.paragraph];
    if (p.at < paragraph.textEnd) return Outside({p.part, p.paragraph, CharacterEnd(laid, p.at, paragraph.textEnd)}, Side::End);
    uint32_t next = p.paragraph + 1;
    for (uint32_t part = p.part; part < layout_->parts.size(); part++, next = 0) {
        const Chunk& c = *layout_->parts[part]->chunk;
        for (; next < c.paragraphs.size(); next++) {
            if (Shown(part, next)) return {part, next, c.paragraphs[next].textBegin};
        }
    }
    return p;
}

TextPosition PageMap::Previous(const TextPosition& p) const {
    if (!p.Valid()) return First();
    const ChunkLayout& laid = *layout_->parts[p.part];
    const Chunk& chunk = *laid.chunk;
    const Paragraph& paragraph = chunk.paragraphs[p.paragraph];
    if (p.at > paragraph.textBegin) return Outside({p.part, p.paragraph, CharacterStart(laid, paragraph.textBegin, p.at)}, Side::Begin);
    size_t before = p.paragraph;
    for (size_t part = p.part + size_t(1); part-- > 0;) {
        const Chunk& c = *layout_->parts[part]->chunk;
        if (part != p.part) before = c.paragraphs.size();
        while (before-- > 0) {
            const uint32_t to = static_cast<uint32_t>(part), index = static_cast<uint32_t>(before);
            if (Shown(to, index)) return {to, index, c.paragraphs[index].textEnd};
        }
    }
    return p;
}

TextPosition PageMap::NextWord(const TextPosition& p) const {
    if (!p.Valid()) return First();
    const ChunkLayout& laid = *layout_->parts[p.part];
    const Chunk& chunk = *laid.chunk;
    const Paragraph& paragraph = chunk.paragraphs[p.paragraph];
    if (p.at >= paragraph.textEnd) return Next(p);
    TextPosition to = p;
    uint32_t length = 1;
    const auto here = [&] { return Decode(chunk.text, to.at, length); };
    const auto skip = [&](auto&& like) {
        while (to.at < paragraph.textEnd && like(here())) to.at = CharacterEnd(laid, to.at, paragraph.textEnd);
    };
    const uint32_t first = here();
    if (WordCharacter(first)) skip(WordCharacter);
    else if (!text::IsWhiteSpace(first)) skip([](uint32_t cp) { return !WordCharacter(cp) && !text::IsWhiteSpace(cp); });
    skip([](uint32_t cp) { return text::IsWhiteSpace(cp) || cp == 0x200B; });
    return Outside(to, Side::End);
}

TextPosition PageMap::PreviousWord(const TextPosition& p) const {
    if (!p.Valid()) return First();
    const ChunkLayout& laid = *layout_->parts[p.part];
    const Chunk& chunk = *laid.chunk;
    const Paragraph& paragraph = chunk.paragraphs[p.paragraph];
    if (p.at <= paragraph.textBegin) return Previous(p);
    TextPosition to = p;
    uint32_t length = 1;
    const auto before = [&] { return CharacterStart(laid, paragraph.textBegin, to.at); };
    const auto skip = [&](auto&& like) {
        while (to.at > paragraph.textBegin && like(Decode(chunk.text, before(), length))) to.at = before();
    };
    skip([](uint32_t cp) { return text::IsWhiteSpace(cp) || cp == 0x200B; });
    if (to.at == paragraph.textBegin) return to;
    if (WordCharacter(Decode(chunk.text, before(), length))) skip(WordCharacter);
    else skip([](uint32_t cp) { return !WordCharacter(cp) && !text::IsWhiteSpace(cp); });
    return Outside(to, Side::Begin);
}

void PageMap::Word(const TextPosition& p, TextPosition& begin, TextPosition& end) const {
    const ChunkLayout& laid = *layout_->parts[p.part];
    const Chunk& chunk = *laid.chunk;
    const Paragraph& paragraph = chunk.paragraphs[p.paragraph];
    begin = end = p;
    if (paragraph.textBegin == paragraph.textEnd) return;
    uint32_t length = 1;
    uint32_t from = p.at;
    if (from == paragraph.textEnd || (from > paragraph.textBegin && text::IsWhiteSpace(Decode(chunk.text, from, length)))) {
        from = CharacterStart(laid, paragraph.textBegin, from);
    }
    const uint32_t at = Decode(chunk.text, from, length);
    const bool word = WordCharacter(at), space = text::IsWhiteSpace(at);
    const auto alike = [&](uint32_t cp) { return WordCharacter(cp) == word && text::IsWhiteSpace(cp) == space; };
    begin.at = from;
    end.at = CharacterEnd(laid, from, paragraph.textEnd);
    while (begin.at > paragraph.textBegin) {
        const uint32_t before = CharacterStart(laid, paragraph.textBegin, begin.at);
        if (!alike(Decode(chunk.text, before, length))) break;
        begin.at = before;
    }
    while (end.at < paragraph.textEnd && alike(Decode(chunk.text, end.at, length))) end.at = CharacterEnd(laid, end.at, paragraph.textEnd);
    begin = Outside(begin, Side::Begin);
    end = Outside(end, Side::End);
}

TextPosition PageMap::LineStart(const TextPosition& p) const {
    const LinePlace place = Place(p);
    if (!place.Valid()) return p;
    return Outside({p.part, p.paragraph, layout_->parts[p.part]->lines[place.line].begin}, Side::End);
}

TextPosition PageMap::LineEnd(const TextPosition& p) const {
    const LinePlace place = Place(p);
    if (!place.Valid()) return p;
    const Line& line = layout_->parts[p.part]->lines[place.line];
    const Paragraph& paragraph = ParagraphOf(p);
    uint32_t end = line.end;
    // Before the space or line break a wrapped line ends with, which belongs to the caret's next line.
    if (end < paragraph.textEnd && end > line.begin) end = CharacterStart(*layout_->parts[p.part], paragraph.textBegin, end);
    return Outside({p.part, p.paragraph, end}, Side::Begin);
}

TextPosition PageMap::Vertical(const TextPosition& p, float x, int down) const {
    LinePlace place = Place(p);
    if (!place.Valid()) return p;
    TextPosition at = p;
    const int step = down < 0 ? -1 : 1;
    for (int n = down < 0 ? -down : down; n > 0; n--) {
        const Line& line = layout_->parts[at.part]->lines[place.line];
        const float middle = place.y + line.height / 2;
        TextPosition best;
        LinePlace bestPlace;
        float bestDown = 1e9f, bestAcross = 1e9f;
        // The nearest line that lies wholly further on: on this page, else on the next one with text.
        for (int64_t page = place.page; page >= 0 && page < static_cast<int64_t>(layout_->pages.size()) && !best.Valid(); page += step) {
            const Page& q = layout_->pages[static_cast<size_t>(page)];
            const float left = x - q.left;
            for (uint32_t i = q.placedBegin; i < q.placedEnd; i++) {
                const Placed& placed = layout_->placed[i];
                if (placed.repeated) continue;
                const ChunkLayout& part = *layout_->parts[placed.part];
                const Item& item = part.items[placed.item];
                const bool row = item.kind == Item::Kind::Row;
                for (uint32_t k = placed.lineBegin; k < placed.lineEnd; k++) {
                    const Line& l = part.lines[k];
                    if (row && (l.y + l.height <= placed.top || (l.y + l.height > placed.bottom && placed.bottom < item.height))) continue;
                    const float top = placed.y + l.y, center = top + l.height / 2;
                    if (page == static_cast<int64_t>(place.page) &&
                        (step > 0 ? top + l.height * 0.25f <= middle : top + l.height * 0.75f >= middle)) {
                        continue;
                    }
                    const float far = step > 0 ? center : q.height - center;
                    const float across = left < l.x ? l.x - left : left > l.x + l.width ? left - l.x - l.width : 0;
                    // Lines beside each other in a row count as one height.
                    if (far > bestDown + 3 || (far > bestDown - 3 && across >= bestAcross)) continue;
                    bestDown = std::min(bestDown, far);
                    bestAcross = across;
                    best = {placed.part, l.paragraph, PositionAt(*layout_, part, l, left)};
                    if (best.at == l.end && l.end < part.chunk->paragraphs[l.paragraph].textEnd && l.end > l.begin) {
                        best.at = CharacterStart(part, l.begin, l.end);
                    }
                    bestPlace = {static_cast<uint32_t>(page), k, top};
                }
            }
        }
        if (!best.Valid()) return at == p ? (down < 0 ? First() : Last()) : at;
        at = best;
        place = bestPlace;
    }
    return Outside(at, Side::Near);
}

// ---- in the Markdown --------------------------------------------------------------------------------------

size_t PageMap::WithoutGhost(size_t built) const {
    if (ghost_.at == kNoSource || built <= ghost_.at) return built;
    return built >= ghost_.at + ghost_.bytes ? built - ghost_.bytes : ghost_.at;
}

size_t PageMap::WithGhost(size_t source) const {
    return ghost_.at == kNoSource || source <= ghost_.at ? source : source + ghost_.bytes;
}

// Where the offsets of p's paragraph count from.
size_t PageMap::BaseOf(const TextPosition& p) const {
    const Flow& flow = *layout_->flow;
    if (p.part >= layout_->chunks) {
        const auto note = flow.noteSources.find(layout_->noteIds[p.part - layout_->chunks]);
        return note != flow.noteSources.end() ? note->second.source : kNoSource;
    }
    const size_t markup = flow.chunkMarkup[p.part] + ParagraphOf(p).markup;
    const auto after = std::partition_point(flow.sources.begin(), flow.sources.end(), [&](const Source& s) { return s.begin <= markup; });
    if (after == flow.sources.begin() || markup >= (after - 1)->end) return kNoSource;
    return (after - 1)->source;
}

size_t PageMap::SourceOf(const TextPosition& p) const {
    if (!p.Valid()) return kNoSource;
    const size_t base = BaseOf(p);
    const Paragraph& paragraph = ParagraphOf(p);
    if (base == kNoSource || !paragraph.sourced) return kNoSource;
    const std::vector<Piece>& pieces = ChunkOf(p).pieces;
    const auto begin = pieces.begin() + paragraph.pieceBegin, end = pieces.begin() + paragraph.pieceEnd;
    // The piece the character before `p` is in, or that ends there.
    auto piece = std::partition_point(begin, end, [&](const Piece& a) { return a.begin < p.at; });
    if (piece != begin) {
        --piece;
        if (p.at < piece->end) return WithoutGhost(base + (piece->copied ? piece->source + (p.at - piece->begin) : piece->source));
        // Behind text that is not the document's, before what follows it.
        if (p.at == piece->end || piece + 1 == end) return WithoutGhost(base + piece->sourceEnd);
        ++piece;
    }
    return WithoutGhost(base + (piece != end ? piece->source : paragraph.source));
}

bool PageMap::SourceRange(const TextPosition& from, uint32_t to, size_t& begin, size_t& end) const {
    const size_t base = BaseOf(from);
    const Paragraph& paragraph = ParagraphOf(from);
    if (base == kNoSource || !paragraph.sourced) return false;
    const std::vector<Piece>& pieces = ChunkOf(from).pieces;
    const auto start = pieces.begin() + paragraph.pieceBegin, stop = pieces.begin() + paragraph.pieceEnd;
    const auto first = std::partition_point(start, stop, [&](const Piece& a) { return a.end <= from.at; });
    const auto behind = std::partition_point(first, stop, [&](const Piece& a) { return a.begin < to; });
    if (first == behind) return false;
    const Piece& last = *(behind - 1);
    begin = WithoutGhost(base + first->source + (first->copied && from.at > first->begin ? from.at - first->begin : 0));
    end = WithoutGhost(base + (last.copied && to < last.end ? last.source + (to - last.begin) : last.sourceEnd));
    return true;
}

bool PageMap::ParagraphRange(const TextPosition& p, size_t& begin, size_t& end) const {
    const size_t base = BaseOf(p);
    const Paragraph& paragraph = ParagraphOf(p);
    if (base == kNoSource || !paragraph.sourced) return false;
    begin = WithoutGhost(base + paragraph.source);
    end = WithoutGhost(base + paragraph.sourceEnd);
    return true;
}

TextPosition PageMap::InParagraph(uint32_t part, uint32_t index, uint32_t relative) const {
    const Chunk& chunk = *layout_->parts[part]->chunk;
    const Paragraph& paragraph = chunk.paragraphs[index];
    const auto begin = chunk.pieces.begin() + paragraph.pieceBegin, end = chunk.pieces.begin() + paragraph.pieceEnd;
    // The last piece that starts at or before the offset.
    auto piece = std::partition_point(begin, end, [&](const Piece& a) { return a.source <= relative; });
    TextPosition p{part, index, paragraph.textBegin};
    if (piece == begin) {
        if (piece != end) p.at = piece->begin;
        return p;
    }
    --piece;
    if (relative >= piece->sourceEnd) p.at = piece->end;
    else p.at = piece->copied ? piece->begin + (relative - piece->source) : piece->begin;
    return Outside(p, Side::Begin);
}

// Among the paragraphs whose markup is the block's: the one whose content has the offset, else the last
// before it. They stand in the order of the Markdown, but a caption does not: its words lie in the Markdown of
// its picture, or behind its table.
TextPosition PageMap::InBlock(const Source& block, uint32_t firstPart, size_t markupBase, bool note, uint32_t relative) const {
    TextPosition best, first;
    uint32_t bestEnd = 0, bestSize = kNone;   // where the content of `best` ends, its size when it has the offset
    for (uint32_t part = firstPart; part < layout_->parts.size(); part++) {
        const Chunk& chunk = *layout_->parts[part]->chunk;
        if (!note && part >= layout_->chunks) break;   // the notes come behind the text
        const size_t base = note ? markupBase : layout_->flow->chunkMarkup[part];
        if (!note && base >= block.end) break;
        auto paragraph = std::partition_point(chunk.paragraphs.begin(), chunk.paragraphs.end(),
                                              [&](const Paragraph& p) { return !note && base + p.markup < block.begin; });
        for (; paragraph != chunk.paragraphs.end() && (note || base + paragraph->markup < block.end); ++paragraph) {
            if (!paragraph->sourced) continue;
            const uint32_t index = static_cast<uint32_t>(paragraph - chunk.paragraphs.begin());
            if (!first.Valid()) first = InParagraph(part, index, 0);
            if (paragraph->source > relative) {
                if (!references_) return best.Valid() ? best : first;
                continue;
            }
            const bool has = relative <= paragraph->sourceEnd;
            const uint32_t size = has ? paragraph->sourceEnd - paragraph->source : kNone;
            if (size < bestSize || (bestSize == kNone && paragraph->sourceEnd >= bestEnd)) {
                best = InParagraph(part, index, relative);
                bestEnd = paragraph->sourceEnd;
                bestSize = size;
            }
            if (has && !references_) return best;
        }
        if (note) break;
    }
    return best.Valid() ? best : first;
}

TextPosition PageMap::PositionOf(size_t source) const {
    const Flow& flow = *layout_->flow;
    source = WithGhost(source);
    const auto after = std::partition_point(flow.sources.begin(), flow.sources.end(), [&](const Source& s) { return s.source <= source; });
    const Source* const block = after != flow.sources.begin() ? &*(after - 1) : nullptr;
    const auto inBody = [&](const Source& s) {
        const auto part = std::partition_point(flow.chunkMarkup.begin(), flow.chunkMarkup.end(), [&](size_t at) { return at <= s.begin; });
        const uint32_t first = part == flow.chunkMarkup.begin() ? 0 : static_cast<uint32_t>(part - flow.chunkMarkup.begin() - 1);
        const size_t relative = std::min(source - std::min(source, s.source), s.sourceEnd - s.source);
        return InBlock(s, first, 0, false, static_cast<uint32_t>(relative));
    };
    // A note's definition lies between the blocks or, behind a list, in the lines of one. Its end is its own unless
    // something else begins there.
    const std::pair<const uint32_t, Source>* found = nullptr;
    for (const auto& note : flow.noteSources) {
        if (source >= note.second.source && source <= note.second.sourceEnd && (!found || note.second.source > found->second.source)) found = &note;
    }
    if (found && (!block || block->source < found->second.source)) {
        const auto number = layout_->noteNumbers.find(found->first);
        if (number != layout_->noteNumbers.end()) {
            return InBlock(found->second, layout_->chunks + number->second - 1, 0, true, static_cast<uint32_t>(source - found->second.source));
        }
    }
    if (block) return inBody(*block);
    return !flow.sources.empty() ? inBody(flow.sources.front()) : TextPosition();
}

} // namespace rgui::doc
