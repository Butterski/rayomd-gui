// SPDX-License-Identifier: Apache-2.0
// An EPUB's or DOCX's pages in the preview pane: draws the layout the build worker made, page by page as
// glyphs, fills and pictures, with their headers and footers. A DOCX's page takes the keyboard and the
// pointer and edits the document (PageEditor); an EPUB is for reading. Links open with a click in an EPUB,
// with Ctrl in a DOCX. UI thread.
#pragma once

#include "app/flowpaint.h"
#include "app/pageeditor.h"
#include "app/picturestore.h"
#include "doc/fonts.h"
#include "doc/layout.h"
#include "ui/ui.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace rgui {

class Platform;

class FlowView {
public:
    // `fonts` are the build worker's; `editor` holds the document. `requestFrame` runs when a picture came.
    FlowView(Platform& platform, doc::FontLibrary& fonts, ui::TextEditor& editor, std::function<void()> requestFrame);

    // A build's layout, of the editor's text at `revision`; `map` is a DOCX's, nullptr otherwise.
    void SetLayout(std::shared_ptr<const doc::Layout> layout, std::shared_ptr<const doc::PageMap> map, uint64_t revision);
    const std::shared_ptr<const doc::Layout>& Shown() const { return layout_; }
    int PageCount() const { return layout_ ? static_cast<int>(layout_->pages.size()) : 0; }
    double PageWidthPt(int page) const { return layout_->pages[static_cast<size_t>(page)].width; }
    double PageHeightPt(int page) const { return layout_->pages[static_cast<size_t>(page)].height; }

    PageEditor& Page() { return page_; }
    // Whether the page has the keyboard.
    bool Focused(const ui::Context& ctx) const { return id_ != 0 && ctx.IsFocused(id_); }

    // ---- a frame ----
    // The keys, text and clipboard for the page while it has the focus, before the pages are laid out in the
    // pane, `viewPoints` high at their scale. True when the caret should be brought into view.
    bool Keys(ui::Context& ctx, ui::RectF pane, float viewPoints);
    // The pages of the pane as they are drawn now, and the pane.
    struct PageRect {
        int page = 0;
        ui::RectF rect;
    };
    // The pointer on the pages, after they are drawn. What the pane is to do about it:
    struct Pointed {
        float scroll = 0;                       // a drag beyond the pane's edge scrolls it, logical px
        std::optional<double> page;             // go to this page position (a link within the document)
        std::optional<std::pair<size_t, size_t>> reveal;   // show this part of the Markdown in the editor
    };
    Pointed Pointer(ui::Context& ctx, ui::RectF pane, const std::vector<PageRect>& pages);
    // Before the pages of a frame are drawn.
    void BeginFrame() { pictures_.BeginFrame(); }
    // Draws page `page` into `rect` (logical px); the clip is what of it shows.
    void DrawPage(ui::Context& ctx, int page, ui::RectF rect);
    // The caret's page, its top on it and its height, points; false when it has none.
    bool CaretPlace(int& page, float& top, float& height) const;
    // Every picture the frame drew is the one wanted.
    bool Settled() const { return pictures_.Settled(); }

private:
    // The layout of band `band` with the numbers of a page, kept while the document is shown.
    const doc::Layout& Band(uint32_t band, float width, int page, int pages);

    // A place on a page, from a point of the window: the page under it, or the nearest.
    bool PointOf(const std::vector<PageRect>& pages, float x, float y, uint32_t& page, float& px, float& py) const;
    void Open(const doc::Layout& layout, const doc::PageMap::Hit& hit, Pointed& pointed);

    Platform& platform_;
    std::shared_ptr<const doc::Layout> layout_;
    std::shared_ptr<const doc::PageMap> map_;   // of an EPUB made here, for its links
    PageEditor page_;
    ui::Id id_ = 0;
    std::string preedit_;
    int preeditCursor_ = -1;
    bool follow_ = false;                       // the caret is to be shown once the page has it
    // A press that waits for the page of the text as it is now.
    struct Press {
        uint32_t page = 0;
        float x = 0, y = 0;
        int clicks = 1;
        bool extend = false;
        bool control = false;
    };
    std::optional<Press> press_;
    doc::Layouter bandLayouter_;
    std::map<std::tuple<uint32_t, int, int, float>, std::shared_ptr<const doc::Layout>> bands_;
    PictureStore pictures_;
};

} // namespace rgui
