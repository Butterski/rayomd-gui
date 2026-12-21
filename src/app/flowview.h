// SPDX-License-Identifier: Apache-2.0
// An EPUB's or DOCX's pages in the preview pane: draws the layout the build worker made, page by page as
// glyphs, fills and pictures, with their headers and footers. UI thread.
#pragma once

#include "app/flowpaint.h"
#include "app/picturestore.h"
#include "doc/fonts.h"
#include "doc/layout.h"
#include "ui/ui.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <tuple>

namespace rgui {

class Platform;

class FlowView {
public:
    // `fonts` are the build worker's. `requestFrame` runs when a picture came.
    FlowView(Platform& platform, doc::FontLibrary& fonts, std::function<void()> requestFrame);

    void SetLayout(std::shared_ptr<const doc::Layout> layout);
    const std::shared_ptr<const doc::Layout>& Shown() const { return layout_; }
    int PageCount() const { return layout_ ? static_cast<int>(layout_->pages.size()) : 0; }
    double PageWidthPt(int page) const { return layout_->pages[static_cast<size_t>(page)].width; }
    double PageHeightPt(int page) const { return layout_->pages[static_cast<size_t>(page)].height; }

    // Before the pages of a frame are drawn.
    void BeginFrame() { pictures_.BeginFrame(); }
    // Draws page `page` into `rect` (logical px); the clip is what of it shows.
    void DrawPage(ui::Context& ctx, int page, ui::RectF rect);
    // Every picture the frame drew is the one wanted.
    bool Settled() const { return pictures_.Settled(); }

private:
    // The layout of band `band` with the numbers of a page, kept while the document is shown.
    const doc::Layout& Band(uint32_t band, float width, int page, int pages);

    std::shared_ptr<const doc::Layout> layout_;
    doc::Layouter bandLayouter_;
    std::map<std::tuple<uint32_t, int, int, float>, std::shared_ptr<const doc::Layout>> bands_;
    PictureStore pictures_;
};

} // namespace rgui
