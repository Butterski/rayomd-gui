// SPDX-License-Identifier: Apache-2.0
#include "app/flowpaint.h"

#include "common/exact_math.h"
#include "gfx/surface.h"
#include "text/emoji.h"
#include "ui/emojipictures.h"

#include <algorithm>

namespace rgui::app {
namespace {

int Round(float value) { return static_cast<int>(RayoMd::ExactMath::Floor(static_cast<double>(value) + 0.5)); }

uint32_t Premultiplied(doc::Color color) {
    return gfx::Premultiply(static_cast<uint8_t>(color >> 16), static_cast<uint8_t>(color >> 8), static_cast<uint8_t>(color), static_cast<uint8_t>(color >> 24));
}

} // namespace

gfx::RectI FlowPainter::Snap(float x, float y, float w, float h) const {
    // Thin rules keep a whole pixel and their place.
    gfx::RectI rect{Round(x), Round(y), Round(x + w), Round(y + h)};
    if (rect.x1 == rect.x0 && w > 0) rect.x1++;
    if (rect.y1 == rect.y0 && h > 0) rect.y1++;
    return rect;
}

void FlowPainter::Rects(const std::vector<doc::Rect>& rects, uint32_t begin, uint32_t end, float x, float y, float top, float bottom) {
    for (uint32_t i = begin; i < end; i++) {
        const doc::Rect& r = rects[i];
        const float from = std::max(r.y, top), to = std::min(r.y + r.h, bottom);
        if (to <= from) continue;
        list_.FillRect(Snap(x + r.x * scale_, y + from * scale_, r.w * scale_, (to - from) * scale_), Premultiplied(r.color));
    }
}

void FlowPainter::Page(size_t page, float x, float y) {
    const doc::Page& p = layout_.pages[page];
    const gfx::RectI clip = list_.CurrentClip();
    const float left = x + p.left * scale_;
    const float from = (static_cast<float>(clip.y0) - y) / scale_, to = (static_cast<float>(clip.y1) - y) / scale_;   // what of it shows, points
    Rects(layout_.rects, p.rectBegin, p.rectEnd, left, y, from, to);
    const auto draw = [&](const doc::Placed& placed) {
        const doc::ChunkLayout& part = *layout_.parts[placed.part];
        const doc::Item& item = part.items[placed.item];
        const float top = y + placed.y * scale_;
        if (item.kind == doc::Item::Kind::Row) {
            const float end = placed.bottom + placed.shownBelow;
            const float first = std::max(placed.top - placed.shown, from - placed.y), last = std::min(end, to - placed.y);
            Rects(part.rects, item.rectBegin, item.rectEnd, left, top, first, last);
            if (placed.closes) {
                // The bottom edges, at the row's end or where the page cuts it.
                const float shift = end - item.height;
                Rects(part.rects, item.rectEnd, item.closeEnd, left, top + shift * scale_, first - shift, last - shift);
            }
            for (uint32_t line = placed.lineBegin; line < placed.lineEnd; line++) {
                const float bottom = part.lines[line].y + part.lines[line].height;
                if (bottom <= placed.top || (bottom > placed.bottom && placed.bottom < item.height)) continue;
                Lines(part, placed.part, line, line + 1, left, top, from - placed.y, to - placed.y);
            }
        } else {
            Lines(part, placed.part, placed.lineBegin, placed.lineEnd, left, top, from - placed.y, to - placed.y);
        }
    };
    // Those of the flow lie one below the other: the first that shows, then on to the last.
    const auto begin = layout_.placed.begin() + p.placedBegin, end = layout_.placed.begin() + p.footBegin;
    auto at = std::partition_point(begin, end, [&](const doc::Placed& placed) {
        return placed.y + layout_.parts[placed.part]->items[placed.item].height < from - 2000;
    });
    for (; at != end && at->y + at->top < to; ++at) draw(*at);
    for (uint32_t i = p.footBegin; i < p.placedEnd; i++) draw(layout_.placed[i]);
    Flush();
}

void FlowPainter::Band(float x, float y) {
    const doc::ChunkLayout& band = *layout_.parts[0];
    float at = 0;
    for (const doc::Item& item : band.items) {
        if (item.kind != doc::Item::Kind::Paragraph && item.kind != doc::Item::Kind::Row) continue;
        at += item.before;
        Rects(band.rects, item.rectBegin, item.closeEnd, x, y + at * scale_, 0, item.height);
        Lines(band, 0, item.lineBegin, item.lineEnd, x, y + at * scale_, -1e6f, 1e6f);
        at += item.height + item.after;
    }
    Flush();
}

void FlowPainter::Lines(const doc::ChunkLayout& part, uint32_t partIndex, uint32_t begin, uint32_t end, float x, float y, float from, float to) {
    const auto first = part.lines.begin() + begin, last = part.lines.begin() + end;
    auto line = end - begin < 8 ? first : std::partition_point(first, last, [&](const doc::Line& l) { return l.y + l.height < from; });
    for (; line != last; ++line) {
        if (line->y + line->height < from) continue;
        if (line->y > to) break;
        const float baseline = y + (line->y + line->baseline) * scale_;
        const doc::Paragraph& paragraph = part.chunk->paragraphs[line->paragraph];
        if (paragraph.item && line->begin == paragraph.textBegin) Marker(part, partIndex, *line, x, baseline);
        DrawLine(part, partIndex, *line, x, y);
    }
}

void FlowPainter::Marker(const doc::ChunkLayout& part, uint32_t partIndex, const doc::Line& line, float x, float baseline) {
    const auto ordinal = std::lower_bound(part.listItems.begin(), part.listItems.end(), line.paragraph);
    if (partIndex >= layout_.parts.size() || ordinal == part.listItems.end() || *ordinal != line.paragraph) return;
    const doc::Chunk& chunk = *part.chunk;
    const doc::Paragraph& paragraph = chunk.paragraphs[line.paragraph];
    const uint32_t label = layout_.partLabels[partIndex] + static_cast<uint32_t>(ordinal - part.listItems.begin());
    std::string text = doc::MarkerText(layout_, chunk, paragraph, label);
    if (text.empty()) return;
    const doc::Styles& styles = *layout_.flow->styles;
    const doc::ParagraphStyle& style = styles.paragraphs[paragraph.style];
    const std::vector<doc::ListDefinition>& lists = chunk.lists.empty() ? layout_.flow->lists : chunk.lists;
    const uint16_t own = lists[paragraph.list].levels[paragraph.listLevel].style;
    const float size = styles.chars[style.mark].size;
    const doc::CharStyle& look = styles.chars[own != doc::kMarkStyle ? own : style.mark];
    const doc::Typeface& face = layout_.MarkerFace(own != doc::kMarkStyle ? own : style.mark);
    float at = line.x + style.first;
    if (!layout_.flow->paged) {
        // Outside the text, a little before it.
        if (style.fromRight) {
            // At the right of it, a number's full stop at its left.
            at = line.x + line.width + 0.5f * size;
            if (text.back() == '.') text = "." + text.substr(0, text.size() - 1);
        } else {
            at -= (face.Width(text) + 0.5f) * size;
        }
    }
    Text(face, text, size, 0, x + at * scale_, baseline, Premultiplied(look.color));
}

// A span of text from the right, its left edge at `x`: each character left of the one before it, marks on their letter.
void FlowPainter::FromRight(const doc::ChunkLayout& part, const doc::Span& span, float x, float baseline, uint32_t color) {
    const float pixels = span.size * scale_;
    Take(pixels, color);
    const doc::Typeface& face = layout_.FaceOf(span);
    float pen = x + span.width * scale_, behind = pen;
    doc::Walk(part, span, face, [&](uint32_t at, uint32_t, uint32_t cp, float advance) {
        if (advance > 0) {
            behind = pen;
            pen -= advance * scale_;
        }
        if (cp == doc::kPicture) {
            Emoji(part, face, *part.EmojiAt(at), pixels, pen, baseline, color);
            return true;
        }
        const doc::Glyph& glyph = face.Find(cp);
        if (cp != ' ' && (glyph.advance > 0 || glyph.id != face.Latin()[' '].id)) {
            glyphs_.push_back({&face.FaceAt(glyph.face), glyph.id, advance > 0 ? pen : behind, baseline});
        }
        return true;
    });
}

// The same from the left: its text as runs of glyphs between the emoji.
void FlowPainter::FromLeft(const doc::ChunkLayout& part, const doc::Span& span, float x, float baseline, uint32_t color) {
    const doc::Typeface& face = layout_.FaceOf(span);
    const doc::Chunk& chunk = *part.chunk;
    const doc::PlacedEmoji* const last = part.emoji.data() + part.emoji.size();
    uint32_t at = span.begin;
    for (const doc::PlacedEmoji* emoji = part.EmojiFrom(at); emoji != last && emoji->begin < span.end; emoji++) {
        x = Text(face, chunk.Text(at, emoji->begin), span.size, span.space, x, baseline, color);
        Emoji(part, face, *emoji, span.size * scale_, x, baseline, color);
        x += emoji->advance * span.size * scale_;
        at = emoji->end;
    }
    Text(face, chunk.Text(at, span.end), span.size, span.space, x, baseline, color);
}

void FlowPainter::Emoji(const doc::ChunkLayout& part, const doc::Typeface& face, const doc::PlacedEmoji& emoji, float pixels, float x, float baseline, uint32_t color) {
    const std::string_view text = part.chunk->Text(emoji.begin, emoji.end);
    if (emoji_ && emoji_->Draw(list_, text, x, baseline, pixels, 0, color)) return;
    const doc::Glyph& glyph = face.Find(text::FirstCharacter(text));
    Take(pixels, color);
    glyphs_.push_back({&face.FaceAt(glyph.face), glyph.id, x, baseline});
}

float FlowPainter::Text(const doc::Typeface& face, std::string_view text, float size, float space, float x, float baseline, uint32_t color) {
    const float pixels = size * scale_;
    Take(pixels, color);
    const doc::Glyph* const latin = face.Latin();
    float pen = x;
    for (size_t i = 0; i < text.size();) {
        const unsigned char byte = static_cast<unsigned char>(text[i]);
        if (byte == ' ') {
            pen += latin[' '].advance * pixels + space * scale_;
            i++;
            continue;
        }
        size_t length = 1;
        const doc::Glyph& glyph = byte < 0x80 ? latin[byte] : face.Find(doc::CharacterAt(text, i, length));
        if (glyph.advance > 0 || glyph.id != latin[' '].id) glyphs_.push_back({&face.FaceAt(glyph.face), glyph.id, pen, baseline});
        pen += glyph.advance * pixels;
        i += length;
    }
    return pen;
}

void FlowPainter::Take(float pixels, uint32_t color) {
    if (pixels == size_ && color == color_) return;
    Flush();
    size_ = pixels;
    color_ = color;
}

void FlowPainter::Flush() {
    if (!glyphs_.empty()) list_.Glyphs(glyphs_.data(), glyphs_.size(), size_, color_);
    glyphs_.clear();
}

void FlowPainter::DrawObject(const doc::ChunkLayout& part, const doc::Span& span, float x, float baseline) {
    const doc::Object& object = part.chunk->objects[span.object];
    const doc::CharStyle& style = layout_.flow->styles->chars[span.style];
    if (object.kind == doc::ObjectKind::Picture) {
        const float height = span.size;
        const gfx::RectF rect{x + (span.x + object.left) * scale_, baseline - (height + span.rise) * scale_,
                              (span.width - object.left - object.right) * scale_, height * scale_};
        const gfx::RectI whole = Snap(rect.x, rect.y, rect.w, rect.h);
        if (whole.Intersect(list_.CurrentClip()).Empty()) return;
        bool failed = object.media >= layout_.flow->media.size();
        const gfx::Image* const image = failed ? nullptr : pictures_.Picture(layout_.flow->media[object.media], whole.Width(), whole.Height(), failed);
        if (image) list_.DrawImage(*image, {static_cast<float>(whole.x0), static_cast<float>(whole.y0), static_cast<float>(whole.Width()), static_cast<float>(whole.Height())}, 255);
        else if (failed) list_.StrokeRect(whole, std::max(1, Round(scale_ * 0.75f)), Premultiplied(0xFFC8C8C8u));
        return;
    }
    if (const doc::Formula* const formula = part.FormulaOf(span.object)) {
        const uint32_t color = Premultiplied(style.color);
        for (const gfx::RectF& rule : formula->rules) {
            list_.FillRect(Snap(x + (span.x + rule.x) * scale_, baseline + rule.y * scale_, rule.w * scale_, rule.h * scale_), color);
        }
        Flush();
        // Runs of one size are one command.
        for (const doc::FormulaGlyph& glyph : formula->glyphs) {
            const float pixels = glyph.size * scale_;
            Take(pixels, color);
            glyphs_.push_back({glyph.source, glyph.glyph, x + (span.x + glyph.x) * scale_, baseline + glyph.y * scale_});
        }
        Flush();
        return;
    }
    float left = object.kind == doc::ObjectKind::Label ? object.left : 0;
    if (object.kind == doc::ObjectKind::Label && object.right < 0) {
        // Its box hangs at the right: the text ends where that does.
        left = object.width - layout_.FaceOf(span).Width(part.TextOf(span.object)) * span.size;
    }
    Text(layout_.FaceOf(span), part.TextOf(span.object), span.size, 0, x + (span.x + left) * scale_, baseline - span.rise * scale_, Premultiplied(style.color));
}

void FlowPainter::DrawLine(const doc::ChunkLayout& part, uint32_t partIndex, const doc::Line& line, float x, float y) {
    const doc::Styles& styles = *layout_.flow->styles;
    const float baseline = y + (line.y + line.baseline) * scale_;
    for (uint32_t i = line.spanBegin; i < line.spanEnd; i++) {
        const doc::Span& span = part.spans[i];
        const doc::CharStyle& style = styles.chars[span.style];
        if (!style.fill || span.object != doc::kNone) continue;
        const doc::Face& face = layout_.FaceOf(span).First();
        const float top = baseline - (span.rise + face.Ascent() * span.size) * scale_;
        list_.FillRect(Snap(x + span.x * scale_, top, span.width * scale_, (face.Ascent() + face.Descent()) * span.size * scale_), Premultiplied(style.fill));
    }
    const doc::Paragraph& paragraph = part.chunk->paragraphs[line.paragraph];
    const doc::TextPosition first{partIndex, line.paragraph, line.begin}, last{partIndex, line.paragraph, line.end};
    if (selection_ != 0 && first < selectionEnd_ && (selectionBegin_ < last || (line.begin == line.end && selectionBegin_ < selectionEnd_ && !(last < selectionBegin_)))) {
        const bool beyond = last < selectionEnd_;
        doc::Stretches(layout_, part, line, selectionBegin_ < first ? line.begin : selectionBegin_.at, beyond ? line.end : selectionEnd_.at, stretches_);
        if (beyond && line.end == paragraph.textEnd && !stretches_.empty()) stretches_.back().second += line.height * 0.25f;   // the paragraph's end is selected too
        for (const std::pair<float, float>& stretch : stretches_) {
            if (stretch.second <= stretch.first) continue;
            list_.FillRect(Snap(x + stretch.first * scale_, y + line.y * scale_, (stretch.second - stretch.first) * scale_, line.height * scale_), selection_);
        }
    }
    for (uint32_t i = line.spanBegin; i < line.spanEnd; i++) {
        const doc::Span& span = part.spans[i];
        const doc::CharStyle& style = styles.chars[span.style];
        const uint32_t color = Premultiplied(style.color);
        const float base = baseline - span.rise * scale_;
        if (span.object != doc::kNone) DrawObject(part, span, x, baseline);
        else if (span.fromRight) FromRight(part, span, x + span.x * scale_, base, color);
        else if (part.chunk->text[span.begin] != '\t') {
            FromLeft(part, span, x + span.x * scale_, base, color);
        }
        if ((style.underline || style.strike) && span.object == doc::kNone) {
            const doc::Face& face = layout_.FaceOf(span).First();
            const auto rule = [&](float middle, float width) {
                const float thick = std::max(1.0f, width * span.size * scale_);
                list_.FillRect(Snap(x + span.x * scale_, base - middle * span.size * scale_ - thick / 2, span.width * scale_, thick), color);
            };
            if (style.underline) rule(-face.Underline(), face.UnderlineWidth());
            if (style.strike) rule(face.Strike(), face.StrikeWidth());
        }
    }
}

} // namespace rgui::app
