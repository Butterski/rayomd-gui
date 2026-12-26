// SPDX-License-Identifier: Apache-2.0
#include "text/emoji.h"

#include "common/exact_math.h"
#include "common/text_utils.h"
#include "core/color_tile.h"
#include "core/emoji.h"
#include "core/png_codec.h"
#include "gfx/canvas.h"

#include <emmintrin.h>

#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rgui::text {

using RayoMd::ExactMath::Ceil;
using RayoMd::ExactMath::Floor;
using TinyPdf::Internal::ColorFont;

size_t EmojiLengthAt(std::string_view text, size_t at) { return TinyPdf::Internal::EmojiEnd(text, at) - at; }

bool MayHaveEmoji(std::string_view text) {
    // What EmojiLength looks for: the first bytes of U+0080 to U+00BF, of U+2000 to U+3FFF, where U+20E3 is too, and from
    // U+F000 on, where U+FE0F is.
    size_t i = 0;
    for (; i + 16 <= text.size(); i += 16) {
        const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text.data() + i));
        const __m128i latin = _mm_cmpeq_epi8(bytes, _mm_set1_epi8(static_cast<char>(0xC2)));
        const __m128i signs = _mm_cmpeq_epi8(_mm_and_si128(bytes, _mm_set1_epi8(static_cast<char>(0xFE))), _mm_set1_epi8(static_cast<char>(0xE2)));
        const __m128i last = _mm_cmpeq_epi8(_mm_max_epu8(bytes, _mm_set1_epi8(static_cast<char>(0xEF))), bytes);
        if (_mm_movemask_epi8(_mm_or_si128(_mm_or_si128(latin, signs), last)) != 0) return true;
    }
    for (; i < text.size(); i++) {
        const unsigned char byte = static_cast<unsigned char>(text[i]);
        if (byte == 0xC2 || (byte & 0xFE) == 0xE2 || byte >= 0xEF) return true;
    }
    return false;
}

uint32_t FirstCharacter(std::string_view emoji) {
    uint32_t cp = static_cast<unsigned char>(emoji[0]);
    size_t length = 1;
    if (cp >= 0x80) RayoMd::Text::DecodeUtf8(emoji, 0, cp, length);
    return cp;
}

bool EmojiAround(std::string_view text, size_t at, size_t& begin, size_t& end) {
    // No two characters of an emoji beside each other are ASCII.
    if (at == 0 || at >= text.size() || ((static_cast<unsigned char>(text[at - 1]) | static_cast<unsigned char>(text[at])) & 0x80) == 0) return false;
    for (begin = 0; begin < at; begin = end) {
        const size_t emoji = EmojiLength(text, begin);
        end = begin + std::max<size_t>(emoji, 1);
        if (emoji != 0 && end > at) return true;
    }
    return false;
}

struct EmojiFace::Impl {
    // The glyphs of an emoji, none for one that stays text.
    struct Shape {
        std::vector<uint16_t> glyphs;
        int advance = 0;            // the font's units
    };
    // Emoji looked up; past that all are forgotten.
    static constexpr size_t kMaxShapes = 65536;
    // What all glyphs looked at may take (ColorFont::Glyph::work), as those of a document of the engine: all of Noto's take
    // 10 million.
    static constexpr uint64_t kMaxWork = 16000000;
    // The longest side drawn; what is shown larger is enlarged.
    static constexpr double kMaxSide = 768;

    explicit Impl(const ColorFont& face) : font(face), shaper(face) {}

    const ColorFont& font;
    TinyPdf::Internal::EmojiShaper shaper;
    std::unordered_map<std::string, Shape> shapes;
    uint64_t work = 0;
    TinyPdf::Internal::TileRoom room;
    gfx::Canvas canvas;

    const Shape& ShapeOf(std::string_view emoji) {
        if (shapes.size() >= kMaxShapes) shapes.clear();
        const auto [entry, added] = shapes.try_emplace(std::string(emoji));
        Shape& shape = entry->second;
        if (!added) return shape;
        std::vector<uint16_t> glyphs;
        shaper.Shape(emoji, glyphs);
        int advance = 0;
        for (const uint16_t glyph : glyphs) {
            if (glyph == 0 || work > kMaxWork) return shape;
            const ColorFont::Glyph& look = font.Look(glyph);
            work += look.work;
            if (!look.drawable) return shape;
            advance += font.Advance(glyph);
        }
        shape.glyphs = std::move(glyphs);
        shape.advance = advance;
        return shape;
    }

    // Draws a glyph over `picture`, `scale` pixels to the font's unit, its origin at (x, y) of it.
    bool DrawGlyph(uint16_t glyph, double scale, double x, double y, gfx::Image& picture) {
        const ColorFont::Glyph& look = font.Look(glyph);
        RayoMd::Raster::Image drawn;
        gfx::Matrix place;
        if (look.png.empty()) {
            drawn.width = picture.width;
            drawn.height = picture.height;
            if (!TinyPdf::Internal::DrawColorTile(font, glyph, scale, -x, -y, room, drawn)) return false;
            place = {static_cast<double>(drawn.width), 0, 0, static_cast<double>(drawn.height), 0, 0};
        } else {
            const double width = (look.right - look.left) * scale;
            TinyPdf::Internal::PngParts parts;
            if (!TinyPdf::Internal::ReadPngParts(look.png, parts)) return false;
            // Halved as often as it stays at least as large as it is shown.
            int level = 0;
            while (level < 3 && parts.width >> (level + 1) >= width) level++;
            uint64_t budget = UINT64_MAX;   // Look has seen how large it is
            if (!TinyPdf::Internal::DecodePng(look.png, drawn, budget, level, false, font.Indexes(glyph, false).get())) return false;
            place = {width, 0, 0, (look.top - look.bottom) * scale, x + look.left * scale, y - look.top * scale};
        }
        gfx::Image layer;
        layer.width = drawn.width;
        layer.height = drawn.height;
        layer.pixels = std::move(drawn.pixels);
        layer.opaque = false;
        canvas.DrawImage(layer, place, 255, true);
        return true;
    }
};

EmojiFace::EmojiFace(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
EmojiFace::~EmojiFace() = default;

std::unique_ptr<EmojiFace> EmojiFace::Open() {
    const ColorFont* const font = TinyPdf::Internal::EmojiFont();
    if (font == nullptr) return nullptr;
    return std::unique_ptr<EmojiFace>(new EmojiFace(std::make_unique<Impl>(*font)));
}

float EmojiFace::Advance(std::string_view emoji) {
    return static_cast<float>(impl_->ShapeOf(emoji).advance) / static_cast<float>(impl_->font.UnitsPerEm());
}

bool EmojiFace::Draw(std::string_view emoji, float em, float room, Picture& picture) {
    const Impl::Shape& shape = impl_->ShapeOf(emoji);
    if (shape.glyphs.empty() || !(em > 0)) return false;
    double scale = static_cast<double>(em) / impl_->font.UnitsPerEm(), pen = 0;
    if (room > 0) {
        scale = std::min(scale, static_cast<double>(room) / shape.advance);
        pen = (room - shape.advance * scale) / 2;
    }
    // The box of all its glyphs, y down.
    double left = 1e9, top = 1e9, right = -1e9, bottom = -1e9, at = pen;
    for (const uint16_t glyph : shape.glyphs) {
        const ColorFont::Glyph& look = impl_->font.Look(glyph);
        left = std::min(left, at + look.left * scale);
        right = std::max(right, at + look.right * scale);
        top = std::min(top, -look.top * scale);
        bottom = std::max(bottom, -look.bottom * scale);
        at += impl_->font.Advance(glyph) * scale;
    }
    left = Floor(left);
    top = Floor(top);
    const double width = Ceil(right) - left, height = Ceil(bottom) - top;
    if (!(width >= 1 && height >= 1 && width < 1e6 && height < 1e6)) return false;
    picture.left = static_cast<int>(left);
    picture.top = static_cast<int>(top);
    picture.width = static_cast<int>(width);
    picture.height = static_cast<int>(height);
    const double shrink = std::min(1.0, Impl::kMaxSide / std::max(width, height));
    gfx::Image& image = picture.image;
    image.width = static_cast<int>(Ceil(width * shrink));
    image.height = static_cast<int>(Ceil(height * shrink));
    image.opaque = false;
    gfx::Fill(image.pixels, static_cast<size_t>(image.width) * static_cast<size_t>(image.height), 0);
    impl_->canvas.SetTarget(image.AsSurface());
    for (const uint16_t glyph : shape.glyphs) {
        if (!impl_->DrawGlyph(glyph, scale * shrink, (pen - left) * shrink, -top * shrink, image)) return false;
        pen += impl_->font.Advance(glyph) * scale;
    }
    return true;
}

} // namespace rgui::text
