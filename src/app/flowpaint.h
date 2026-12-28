// SPDX-License-Identifier: Apache-2.0
// Draws pages of an EPUB's or DOCX's Layout into a display list: fills and rules, text as glyphs, pictures
// from a store. Only what the clip shows costs anything.
#pragma once

#include "doc/layout.h"
#include "doc/pagemap.h"
#include "gfx/geometry.h"
#include "ui/displaylist.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace rgui::ui {
class EmojiPictures;
}

namespace rgui::app {

// Where pictures come from at the size they are shown.
class PictureSource {
public:
    // The picture of `media` for a rectangle of `width` x `height` device pixels, or nullptr while it is
    // not there; `failed` tells that it never will be. It stays valid until the frame is drawn.
    virtual const gfx::Image* Picture(const doc::Media& media, int width, int height, bool& failed) = 0;

protected:
    ~PictureSource() = default;
};

class FlowPainter {
public:
    // `layout`, `pictures` and `emoji` must outlive the painter's frame. `emoji`: of the emoji the layout has as pictures,
    // which are text without it. `scale`: device pixels a point.
    FlowPainter(ui::DisplayList& list, const doc::Layout& layout, PictureSource& pictures, ui::EmojiPictures* emoji, float scale)
        : list_(list), layout_(layout), pictures_(pictures), emoji_(emoji), scale_(scale) {}

    // The text [begin, end) is drawn on `color` (premultiplied).
    void SetSelection(const doc::TextPosition& begin, const doc::TextPosition& end, uint32_t color) {
        selectionBegin_ = begin;
        selectionEnd_ = end;
        selection_ = color;
    }
    // Draws page `page`, its top left corner at (x, y) device pixels, without its background.
    void Page(size_t page, float x, float y);
    // Draws a band's layout (Layouter::LayOutBand), the top left of its text at (x, y) device pixels.
    void Band(float x, float y);

private:
    void Rects(const std::vector<doc::Rect>& rects, uint32_t begin, uint32_t end, float x, float y, float top, float bottom);
    void Lines(const doc::ChunkLayout& part, uint32_t partIndex, uint32_t begin, uint32_t end, float x, float y, float from, float to);
    void DrawLine(const doc::ChunkLayout& part, uint32_t partIndex, const doc::Line& line, float x, float y);
    void Marker(const doc::ChunkLayout& part, uint32_t partIndex, const doc::Line& line, float x, float baseline);
    void DrawObject(const doc::ChunkLayout& part, const doc::Span& span, float x, float baseline);
    void FromRight(const doc::ChunkLayout& part, const doc::Span& span, float x, float baseline, uint32_t color);
    void FromLeft(const doc::ChunkLayout& part, const doc::Span& span, float x, float baseline, uint32_t color);
    // Returns where the pen is behind it.
    float Text(const doc::Typeface& face, std::string_view text, float size, float space, float x, float baseline, uint32_t color);
    // An emoji of the text, `pixels` to the em.
    void Emoji(const doc::ChunkLayout& part, const doc::Typeface& face, const doc::PlacedEmoji& emoji, float pixels, float x, float baseline, uint32_t color);
    // The glyphs to come have this size and colour.
    void Take(float pixels, uint32_t color);
    void Flush();
    gfx::RectI Snap(float x, float y, float w, float h) const;

    ui::DisplayList& list_;
    const doc::Layout& layout_;
    PictureSource& pictures_;
    ui::EmojiPictures* const emoji_;
    const float scale_;
    std::vector<ui::GlyphInstance> glyphs_;   // of one size and colour, not drawn yet
    float size_ = 0;
    uint32_t color_ = 0;
    doc::TextPosition selectionBegin_, selectionEnd_;
    uint32_t selection_ = 0;                  // 0: nothing is selected
    std::vector<std::pair<float, float>> stretches_;
};

} // namespace rgui::app
