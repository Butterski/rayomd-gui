// SPDX-License-Identifier: Apache-2.0
#include "app/flowview.h"

#include <algorithm>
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

FlowView::FlowView(Platform& platform, doc::FontLibrary& fonts, std::function<void()> requestFrame)
    : bandLayouter_(fonts), pictures_(platform, std::move(requestFrame)) {}

void FlowView::SetLayout(std::shared_ptr<const doc::Layout> layout) {
    // Headers and footers are the same chunks from build to build unless they changed.
    if (!layout_ || !layout || layout_->flow->bands != layout->flow->bands || layout_->flow->styles != layout->flow->styles) bands_.clear();
    layout_ = std::move(layout);
}

const doc::Layout& FlowView::Band(uint32_t band, float width, int page, int pages) {
    const auto key = std::make_tuple(band, page, pages, width);
    const auto found = bands_.find(key);
    if (found != bands_.end()) return *found->second;
    if (bands_.size() >= kMaxBands) bands_.clear();
    return *bands_.emplace(key, bandLayouter_.LayOutBand(layout_->flow, band, width, page, pages)).first->second;
}

void FlowView::DrawPage(ui::Context& ctx, int index, ui::RectF rect) {
    const doc::Page& page = layout_->pages[static_cast<size_t>(index)];
    const gfx::RectI device = ctx.ToDevice(rect);
    const float scale = static_cast<float>(device.Width()) / page.width;
    const float x = static_cast<float>(device.x0), y = static_cast<float>(device.y0);
    app::FlowPainter painter(ctx.List(), *layout_, pictures_, scale);
    painter.Page(static_cast<size_t>(index), x, y);
    if (!layout_->flow->paged) return;
    const doc::Section& section = layout_->flow->sections[page.section];
    const bool first = section.titlePage && (index == 0 || layout_->pages[static_cast<size_t>(index) - 1].section != page.section);
    const uint32_t header = first ? section.firstHeader : section.header, footer = first ? section.firstFooter : section.footer;
    const float width = section.width - section.margin.left - section.margin.right;
    const int pages = static_cast<int>(layout_->pages.size());
    const auto draw = [&](uint32_t band, bool foot) {
        if (band == doc::kNone) return;
        const doc::Layout& laid = Band(band, width, page.number, pages);
        const float top = foot ? page.height - section.footerAt - HeightOf(*laid.parts[0]) : section.headerAt;
        app::FlowPainter(ctx.List(), laid, pictures_, scale).Band(x + page.left * scale, y + top * scale);
    };
    draw(header, false);
    draw(footer, true);
}

} // namespace rgui
