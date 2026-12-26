// SPDX-License-Identifier: Apache-2.0
#include "app/flowview.h"

#include "app/platform.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace rgui {
namespace {

constexpr size_t kMaxBands = 256;

float HeightOf(const doc::ChunkLayout& part) {
    float height = 0;
    for (const doc::Item& item : part.items) {
        if (item.kind == doc::Item::Kind::Paragraph || item.kind == doc::Item::Kind::Row) height += item.before + item.height + item.after;
    }
    return height;
}

} // namespace

std::string OpenableUrl(std::string_view address) {
    const auto starts = [address](std::string_view scheme) {
        return address.size() > scheme.size() && std::equal(scheme.begin(), scheme.end(), address.begin(), [](char a, char b) { return a == (b >= 'A' && b <= 'Z' ? b + 32 : b); });
    };
    const std::string_view scheme = starts("https://") ? "https://" : starts("http://") ? "http://" : starts("mailto:") ? "mailto:" : std::string_view();
    if (scheme.empty() || address.size() > 8192) return {};
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string url(scheme);
    for (const char c : address.substr(scheme.size())) {
        const unsigned char byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7F) return {};
        if (byte > 0x20 && byte < 0x7F && std::strchr("\"<>\\^`{|}'", c) == nullptr) {
            url += c;
            continue;
        }
        url += '%';
        url += kHex[byte >> 4];
        url += kHex[byte & 15];
    }
    return url;
}

FlowView::FlowView(Platform& platform, doc::FontLibrary& fonts, ui::TextEditor& editor, std::function<void()> requestFrame)
    : platform_(platform), page_(editor), bandLayouter_(fonts), pictures_(platform, std::move(requestFrame)) {}

void FlowView::SetLayout(std::shared_ptr<const doc::Layout> layout, std::shared_ptr<const doc::PageMap> map, uint64_t revision) {
    // Headers and footers are the same chunks from build to build unless they changed.
    if (!layout_ || !layout || layout_->flow->bands != layout->flow->bands || layout_->flow->styles != layout->flow->styles ||
        layout_->emoji != layout->emoji) {
        bands_.clear();
    }
    layout_ = std::move(layout);
    page_.SetMap(map, revision);
    map_ = std::move(map);
}

bool FlowView::Keys(ui::Context& ctx, ui::RectF pane, float viewPoints) {
    id_ = ctx.MakeId("##flowpage");
    page_.Sync(&ctx);
    if (!layout_ || !layout_->flow->paged) return false;
    const bool focused = ctx.FocusBehavior(id_) && ctx.KeysAllowed();
    std::string pasted;
    if (ctx.TakeClipboard(id_, pasted)) {
        page_.Paste(std::move(pasted));
        follow_ = true;
    }
    if (!focused) {
        preedit_.clear();
        return false;
    }
    const uint64_t moves = page_.Moves();
    const std::vector<InputEvent>& events = ctx.Events();
    for (size_t i = 0; i < events.size(); i++) {
        if (ctx.IsConsumed(i)) continue;
        const InputEvent& event = events[i];
        switch (event.type) {
        case InputEvent::Type::KeyDown:
            if (!page_.Key(event.key, event.mods, &ctx, viewPoints)) break;
            ctx.ConsumeEvent(i);
            follow_ = true;
            break;
        case InputEvent::Type::Text:
            preedit_.clear();
            page_.Type(event.text);
            ctx.ConsumeEvent(i);
            follow_ = true;
            break;
        case InputEvent::Type::Preedit:
            preedit_ = event.text;
            preeditCursor_ = event.preeditCursor;
            ctx.ConsumeEvent(i);
            break;
        default: break;
        }
    }
    if (page_.Moves() != moves) follow_ = true;
    // Text input stays on while the caret is out of view; DrawPage tells its place.
    ctx.SetTextInputRect({pane.x, pane.y, 1, 16});
    if (!follow_ || !page_.Current()) return false;
    follow_ = false;
    return true;
}

bool FlowView::CaretPlace(int& page, float& top, float& height) const {
    const std::shared_ptr<const doc::PageMap>& map = page_.Map();
    if (!map || !page_.Caret().Valid()) return false;
    const doc::LinePlace place = map->Place(page_.Caret());
    if (!place.Valid()) return false;
    page = static_cast<int>(place.page);
    top = place.y;
    height = map->Of().parts[page_.Caret().part]->lines[place.line].height;
    return true;
}

bool FlowView::PointOf(const std::vector<PageRect>& pages, float x, float y, uint32_t& page, float& px, float& py) const {
    const PageRect* best = nullptr;
    float away = 1e9f;
    for (const PageRect& shown : pages) {
        const float far = y < shown.rect.y ? shown.rect.y - y : y > shown.rect.Bottom() ? y - shown.rect.Bottom() : 0;
        if (far >= away) continue;
        away = far;
        best = &shown;
    }
    if (!best || best->rect.w <= 0) return false;
    const float scale = layout_->pages[static_cast<size_t>(best->page)].width / best->rect.w;
    page = static_cast<uint32_t>(best->page);
    px = (x - best->rect.x) * scale;
    py = (y - best->rect.y) * scale;
    return true;
}

// Follows the link at `hit`: an address in the browser, a place in the document on the page.
void FlowView::Open(const doc::Layout& layout, const doc::PageMap::Hit& hit, Pointed& pointed) {
    const doc::Chunk& chunk = *layout.parts[hit.part]->chunk;
    const doc::Link& link = chunk.links[hit.link];
    const std::string_view target = chunk.Text(link.begin, link.end);
    if (!target.empty() && target[0] == '#') {
        const doc::PageMap& map = *map_;
        const doc::TextPosition to = map.Anchor(target.substr(1));
        const doc::LinePlace place = to.Valid() ? map.Place(to) : doc::LinePlace();
        if (place.Valid()) pointed.page = place.page + static_cast<double>(place.y) / layout.pages[place.page].height;
        return;
    }
    const std::string url = OpenableUrl(target);
    if (!url.empty()) platform_.OpenUrl(url);
}

FlowView::Pointed FlowView::Pointer(ui::Context& ctx, ui::RectF pane, const std::vector<PageRect>& pages) {
    Pointed pointed;
    if (!layout_ || pages.empty()) return pointed;
    const bool editing = layout_->flow->paged && page_.Map() != nullptr;
    if (!map_) map_ = std::make_shared<const doc::PageMap>(layout_);
    const ui::Id id = ctx.MakeId("##flowpage");
    const ui::Interaction in = ctx.Interact(id, pane, editing ? static_cast<uint32_t>(ui::kInteractFocusable) : 0u);
    const ui::PointerInput& pointer = ctx.Pointer();
    const bool control = (ctx.Mods() & kModCtrl) != 0, shift = (ctx.Mods() & kModShift) != 0;
    const doc::Layout& layout = map_->Of();
    uint32_t page = 0;
    float x = 0, y = 0;
    if (in.hovered && !in.held && PointOf(pages, pointer.x, pointer.y, page, x, y)) {
        const doc::PageMap::Hit hit = map_->HitAt(page, x, y);
        if (hit.link != doc::kNone && (!editing || control)) ctx.SetCursor(Cursor::Hand);
        else if (editing) ctx.SetCursor(Cursor::IBeam);
    }
    if (in.pressed && PointOf(pages, pointer.pressX, pointer.pressY, page, x, y)) {
        press_ = Press{page, x, y, in.clickCount, shift, control};
        preedit_.clear();
    }
    if (!editing) {
        // A link is followed when the button comes up where it went down.
        if (in.clicked && press_) {
            const doc::PageMap::Hit hit = map_->HitAt(press_->page, press_->x, press_->y);
            if (hit.link != doc::kNone) Open(layout, hit, pointed);
        }
        if (in.released || in.clicked) press_.reset();
        return pointed;
    }
    if (press_ && page_.Current()) {
        const Press press = *press_;
        press_.reset();
        const doc::PageMap::Hit hit = map_->HitAt(press.page, press.x, press.y);
        const auto objectAt = [&]() -> const doc::Object* { return hit.object != doc::kNone ? &layout.parts[hit.part]->chunk->objects[hit.object] : nullptr; };
        if (press.control && hit.link != doc::kNone) {
            Open(layout, hit, pointed);
        } else if (press.clicks == 1 && hit.position.Valid() && hit.position.at <= layout.parts[hit.position.part]->chunk->paragraphs[hit.position.paragraph].textBegin + 3 &&
                   map_->ParagraphOf(hit.position).task && hit.part != doc::kNone && page_.ToggleTask(hit.position)) {
            // The box itself was pressed.
        } else if (press.clicks == 2 && objectAt() &&
                   (objectAt()->kind == doc::ObjectKind::Picture || objectAt()->kind == doc::ObjectKind::Formula)) {
            // What is written as something else is edited where it is written.
            const doc::Run* run = nullptr;
            for (const doc::Run& r : layout.parts[hit.part]->chunk->runs) {
                if (r.object == hit.object) run = &r;
            }
            size_t begin = 0, end = 0;
            if (run && map_->SourceRange({hit.part, hit.position.paragraph, run->begin}, run->end, begin, end)) pointed.reveal = {begin, end};
        } else {
            page_.Press(hit.position, press.clicks, press.extend);
        }
    } else if (in.held && !in.pressed) {
        // A drag selects, and scrolls beyond the pane's edges.
        if (PointOf(pages, pointer.x, pointer.y, page, x, y)) page_.Drag(map_->At(page, x, y));
        if (pointer.y < pane.y) pointed.scroll = std::max(-40.0f, (pointer.y - pane.y) / 4);
        else if (pointer.y > pane.Bottom()) pointed.scroll = std::min(40.0f, (pointer.y - pane.Bottom()) / 4);
        if (pointed.scroll != 0) ctx.RequestAnimation();
    }
    return pointed;
}

const doc::Layout& FlowView::Band(uint32_t band, float width, int page, int pages) {
    const auto key = std::make_tuple(band, page, pages, width);
    const auto found = bands_.find(key);
    if (found != bands_.end()) return *found->second;
    if (bands_.size() >= kMaxBands) bands_.clear();
    return *bands_.emplace(key, bandLayouter_.LayOutBand(*layout_, band, width, page, pages)).first->second;
}

void FlowView::DrawPage(ui::Context& ctx, int index, ui::RectF rect) {
    const doc::Page& page = layout_->pages[static_cast<size_t>(index)];
    const gfx::RectI device = ctx.ToDevice(rect);
    const float scale = static_cast<float>(device.Width()) / page.width;
    const float x = static_cast<float>(device.x0), y = static_cast<float>(device.y0);
    app::FlowPainter painter(ctx.List(), *layout_, pictures_, ctx.Emoji(), scale);
    doc::TextPosition begin, end;
    const bool mine = page_.Map() && &page_.Map()->Of() == layout_.get();
    const ui::DerivedColors& colors = ctx.GetTokens().colors;
    const bool focused = Focused(ctx);
    if (mine && page_.Selection(begin, end)) painter.SetSelection(begin, end, ctx.Color(colors.accent.WithAlpha(focused ? 0.32 : 0.18)));
    painter.Page(static_cast<size_t>(index), x, y);
    if (!layout_->flow->paged) return;
    if (mine && focused && page_.Caret().Valid()) {
        const doc::TextPosition caret = page_.Caret();
        const doc::LinePlace place = page_.Map()->Place(caret);
        if (place.page == static_cast<uint32_t>(index)) {
            const doc::Line& line = layout_->parts[caret.part]->lines[place.line];
            // As high as the text it is in, not as the space around it.
            const float top = place.y + std::max(0.0f, line.height - line.spare - (line.baseline + line.baseline * 0.25f));
            const float height = line.height - line.spare - (top - place.y);
            const float at = page_.Map()->X(caret, place);
            const ui::RectF where{rect.x + at * scale / static_cast<float>(ctx.Scale()), rect.y + top * scale / static_cast<float>(ctx.Scale()),
                                  ctx.SnapToDevice(std::max(1.0f, 1.0f * scale / static_cast<float>(ctx.Scale()))), height * scale / static_cast<float>(ctx.Scale())};
            float after = where.x;
            if (!preedit_.empty()) {
                // The input method's text, not in the document yet, over the line.
                const float size = line.baseline * 0.9f * scale / static_cast<float>(ctx.Scale());
                const float width = ctx.TextWidth(preedit_, size);
                ctx.FillRect({where.x, where.y, width, where.h}, ui::Rgba{255, 255, 255, 255});
                ctx.DrawText(preedit_, where.x, where.y + where.h * 0.78f, size, ui::Rgba{0, 0, 0, 255});
                ctx.FillRect({where.x, where.Bottom() - 1, width, 1}, colors.accent);
                const std::string_view before(preedit_.data(), preeditCursor_ >= 0 ? std::min<size_t>(preedit_.size(), static_cast<size_t>(preeditCursor_)) : preedit_.size());
                after += ctx.TextWidth(before, size);
            }
            ctx.FillRect({after, where.y, where.w, where.h}, ui::Rgba{0, 0, 0, 255});
            ctx.SetTextInputRect({after, where.y, where.w, where.h});
        }
    }
    const doc::Section& section = layout_->flow->sections[page.section];
    const bool first = section.titlePage && (index == 0 || layout_->pages[static_cast<size_t>(index) - 1].section != page.section);
    const uint32_t header = first ? section.firstHeader : section.header, footer = first ? section.firstFooter : section.footer;
    const float width = section.width - section.margin.left - section.margin.right;
    const int pages = static_cast<int>(layout_->pages.size());
    const auto draw = [&](uint32_t band, bool foot) {
        if (band == doc::kNone) return;
        const doc::Layout& laid = Band(band, width, page.number, pages);
        const float top = foot ? page.height - section.footerAt - HeightOf(*laid.parts[0]) : section.headerAt;
        app::FlowPainter(ctx.List(), laid, pictures_, ctx.Emoji(), scale).Band(x + page.left * scale, y + top * scale);
    };
    draw(header, false);
    draw(footer, true);
}

} // namespace rgui
