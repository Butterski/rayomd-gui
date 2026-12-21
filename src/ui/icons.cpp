// SPDX-License-Identifier: Apache-2.0
// Icon paths and stroke widths copied from Omawrite (src/FooterIconButton.qml, open and save, at
// a7da0b14e501d6aab5b67258564052727ae1d1d9) and Hype (src/AppIcon.qml, the rest, at
// d5f1a3ce6a6c924e4e07e3390c7b28b7120da59d), both MIT, "Copyright (c) 2026 David Heinemeier
// Hansson"; see third_party/omarchy/. Close, maximize, minimize and insert are ours.
#include "ui/icons.h"

#include "gfx/raster.h"
#include "gfx/stroke.h"
#include "gfx/svgpath.h"

#include <cstring>

namespace rgui::ui {

namespace {

const IconInfo kIcons[kIconCount] = {
    {"open", 16, 1.4f, "M2.5 13V3.5H6.5L8.5 5.5H13.5V13Z"},
    {"save", 16, 1.4f, "M2.5 2.5H10.5L13.5 5.5V13.5H2.5Z M5.5 2.5V6H10V2.5 M4.5 13.5V9.5H11.5V13.5"},
    {"export", 24, 1.8f, "M12 3V15 M7 10L12 15L17 10 M4 15V21H20V15"},
    // Hype's "adjust".
    {"options", 24, 1.8f, "M3 6H7 M11 6H21 M7 3V9H11V3Z M3 18H13 M17 18H21 M13 15V21H17V15Z"},
    {"chevron-down", 24, 1.8f, "M6 9L12 15L18 9"},
    {"check", 24, 1.8f, "M5 12.5L10 17.5L19 7"},
    {"close", 24, 1.8f, "M6 6L18 18 M18 6L6 18"},
    {"maximize", 24, 1.8f, "M5 5H19V19H5Z"},
    {"minimize", 24, 1.8f, "M5 12H19"},
    // A plus in a box: the insert list.
    {"insert", 24, 1.8f, "M4.5 4.5H19.5V19.5H4.5Z M12 8V16 M8 12H16"},
    {"bold", 24, 2.2f, "M7 4.5H13C15.5 4.5 17 6 17 8.2C17 10.4 15.5 12 13 12H7Z M7 12H14C16.8 12 18.4 13.4 18.4 15.8C18.4 18.1 16.8 19.5 14 19.5H7Z"},
    {"italic", 24, 1.8f, "M10 4.5H18.5 M5.5 19.5H14 M14.5 4.5L9.5 19.5"},
    {"underline", 24, 1.8f, "M7 4V10.5C7 13.8 8.8 15.5 12 15.5C15.2 15.5 17 13.8 17 10.5V4 M5 20H19"},
    {"strike", 24, 1.8f, "M16.8 7.4C16.3 5.4 14.6 4.2 12 4.2C9.1 4.2 7.2 5.6 7.2 7.8C7.2 9.9 8.8 11 12 12 M4 12H20 M14.8 12.9C16.4 13.6 17.2 14.6 17.2 16.1C17.2 18.4 15.2 19.8 12 19.8C9.2 19.8 7.4 18.6 6.8 16.5"},
    {"code", 24, 1.8f, "M8.5 7L3.5 12L8.5 17 M15.5 7L20.5 12L15.5 17"},
    {"link", 24, 1.8f, "M10 13.2C11.4 15 14.2 15.2 15.9 13.5L18.9 10.5C20.6 8.8 20.6 6.2 18.9 4.6C17.3 2.9 14.7 2.9 13 4.6L11.6 6 M14 10.8C12.6 9 9.8 8.8 8.1 10.5L5.1 13.5C3.4 15.2 3.4 17.8 5.1 19.4C6.7 21.1 9.3 21.1 11 19.4L12.4 18"},
    {"bullets", 24, 1.8f, "M9.5 6H20 M9.5 12H20 M9.5 18H20 M4.5 5.7H4.9V6.3H4.5Z M4.5 11.7H4.9V12.3H4.5Z M4.5 17.7H4.9V18.3H4.5Z"},
    {"numbers", 24, 1.8f, "M10.5 6H20 M10.5 12H20 M10.5 18H20 M4 4.6L5.6 4V8.6 M3.8 15.8C4 14.6 6.6 14.6 6.4 16.3C6.3 17.4 4.4 18.3 3.8 19.6H6.6"},
    {"tasks", 24, 1.8f, "M11.5 6H20 M11.5 12H20 M11.5 18H20 M3.5 6L5.2 7.7L8.3 4.5 M3.5 17L5.2 18.7L8.3 15.5"},
};

class MaskSink final : public gfx::SpanSink {
public:
    explicit MaskSink(IconMask& mask) : mask_(mask) {}
    void Span(int y, int x0, int width, const uint8_t* alpha) override {
        if (y < 0 || y >= mask_.size || x0 < 0 || x0 + width > mask_.size) return;
        std::memcpy(mask_.alpha.data() + static_cast<size_t>(y) * static_cast<size_t>(mask_.size) +
                        static_cast<size_t>(x0),
                    alpha, static_cast<size_t>(width));
    }

private:
    IconMask& mask_;
};

} // namespace

const IconInfo& IconData(Icon icon) {
    const size_t i = static_cast<size_t>(icon);
    return kIcons[i < static_cast<size_t>(kIconCount) ? i : 0];
}

bool RasterizeIcon(Icon icon, int sizePx, IconMask& out) {
    out = IconMask();
    if (sizePx < 1 || sizePx > 512) return false;
    const IconInfo& info = IconData(icon);
    gfx::Path path;
    if (!gfx::ParseSvgPath(info.path, path)) return false;
    const double s = static_cast<double>(sizePx) / info.grid;
    const gfx::Matrix m = gfx::Matrix::Scale(s, s);
    gfx::StrokeStyle style;
    style.width = info.stroke;
    style.cap = gfx::LineCap::Round;
    style.join = gfx::LineJoin::Round;
    gfx::Path outline;
    gfx::StrokeOutline(path, m, style, outline);
    out.size = sizePx;
    out.alpha.assign(static_cast<size_t>(sizePx) * static_cast<size_t>(sizePx), 0);
    gfx::Rasterizer rasterizer;
    rasterizer.Reset({0, 0, sizePx, sizePx});
    rasterizer.AddPath(outline, m);
    MaskSink sink(out);
    rasterizer.Sweep(gfx::FillRule::NonZero, sink);
    return true;
}

const IconMask* IconCache::Get(Icon icon, int sizePx) {
    if (sizePx < 1 || sizePx > 512) return nullptr;
    const uint32_t key = Key(icon, sizePx);
    const auto found = masks_.find(key);
    if (found != masks_.end()) return &found->second;
    IconMask mask;
    RasterizeIcon(icon, sizePx, mask);
    return &masks_.emplace(key, std::move(mask)).first->second;
}

const IconMask* IconCache::Find(Icon icon, int sizePx) const {
    const auto found = masks_.find(Key(icon, sizePx));
    return found != masks_.end() ? &found->second : nullptr;
}

} // namespace rgui::ui
