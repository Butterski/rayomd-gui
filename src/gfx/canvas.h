// SPDX-License-Identifier: Apache-2.0
// Drawing into a Surface: rectangles, paths, strokes, images and alpha masks, under a stack of
// clips. Colours are premultiplied 0xAARRGGBB (surface.h).
#pragma once

#include "gfx/geometry.h"
#include "gfx/kernels_blend.h"
#include "gfx/path.h"
#include "gfx/raster.h"
#include "gfx/shader.h"
#include "gfx/stroke.h"
#include "gfx/surface.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace rgui::gfx {

// What an area is painted with: a premultiplied colour, or, where `shader` is set, its colours times `alpha`.
struct Paint {
    uint32_t color = 0xFF000000u;
    const Shader* shader = nullptr;
    uint8_t alpha = 255;

    static Paint Solid(uint32_t premultiplied) { return Paint{premultiplied, nullptr, 255}; }
    static Paint Shaded(const Shader& shader, uint8_t alpha) { return Paint{0, &shader, alpha}; }
};

// An image resampled for one placement on a surface: the device rectangle the image covers
// and the premultiplied sample of every pixel in it (Canvas::SampleImage).
struct ImageSamples {
    RectI rect;
    std::vector<uint32_t> pixels;  // rect.Width() per row
    bool opaque = true;
};

// How much of what a layer holds comes through at each pixel: `alpha` within `bounds`, a row
// bounds.Width() long, `outside` anywhere else.
struct MaskPlane {
    RectI bounds;
    uint8_t outside = 0;
    std::vector<uint8_t> alpha;
};

class Canvas {
public:
    Canvas();
    explicit Canvas(const Surface& target);
    ~Canvas();
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    // Draws into `target` from now on, the clip stack reset to the whole surface. The surface's
    // first row is device row `top`: device coordinates (clips, matrices, ClipBounds) are those of
    // a taller surface of which `target` holds rows [top, top + height), so a band of a picture
    // drawn with the same matrices gets the pixels of the same rows of the whole picture.
    void SetTarget(const Surface& target, int top = 0);
    const Surface& Target() const;
    int TargetTop() const;

    // An opaque colour is stored; otherwise blended with full coverage.
    void FillRect(RectI rect, uint32_t color);
    // All the clip lets through.
    void FillClip(const Paint& paint);
    void FillPath(const Path& path, const Matrix& m, FillRule rule, const Paint& paint);
    void StrokePath(const Path& path, const Matrix& m, const StrokeStyle& style, const Paint& paint);

    // The image fills the unit square mapped by `unitSquareToDevice`: the square's point (u, v)
    // is image pixel position (u * width, v * height), v = 0 at the image's first row. Each
    // covered pixel samples the image at its centre mapped back (bilinear with edge clamping when
    // `smooth`, else nearest), times `opacity`. At an integer translation and scale 1 the image's
    // rows are blended as they are, an opaque one with no clip mask copied.
    void DrawImage(const Image& image, const Matrix& unitSquareToDevice, uint8_t opacity, bool smooth);
    // Where DrawImage copies `image` row by row when the clip has no mask: an opaque, complete
    // image at full opacity, scale 1 and an integer translation, its device rectangle in
    // `rect` (before clipping); false for any other drawing.
    static bool CopiedImageRect(const Image& image, const Matrix& unitSquareToDevice, uint8_t opacity, RectI& rect);
    // The samples DrawImage takes, taken once for every pixel the image's square covers in the
    // surface (whatever the clip): drawing them again with the same matrix, surface size and top
    // only blends, the sampling (most of an image's cost) done. Each row is sampled from its
    // first pixel, so the bytes may differ from DrawImage's by rounding. False (`out` empty)
    // when the image covers nothing. Costs the budget one pixel per sample.
    bool SampleImage(const Image& image, const Matrix& unitSquareToDevice, bool smooth, ImageSamples& out);
    // Draws `samples` taken by SampleImage with this matrix, under the clip, times `opacity`.
    void DrawSamples(const ImageSamples& samples, const Matrix& unitSquareToDevice, uint8_t opacity);

    // `paint` through the alpha of `image`, placed and sampled as DrawImage does.
    void DrawStencil(const Image& image, const Matrix& unitSquareToDevice, const Paint& paint, bool smooth);

    // An 8-bit coverage mask (glyphs, icons) in `color`: alpha row r starts at alpha + r * stride
    // and covers dst.y0 + r; dst's size is the mask's.
    void DrawMask(const uint8_t* alpha, int stride, RectI dst, uint32_t color);
    void DrawMask(const uint8_t* alpha, int stride, RectI dst, const Paint& paint);

    // Premultiplied pixels over what is there, times `opacity`: dst's row r starts at pixels + r * stride.
    void DrawPixels(const uint32_t* pixels, int stride, RectI dst, uint8_t opacity);

    // Clips: a rectangle intersects the current clip; a path is rasterized into an 8-bit mask
    // over its bounds within the current clip, times any mask already there. A path that is an
    // upright rectangle gives the same coverage without a mask, wherever its edges lie. PopClip
    // restores what was before the matching push.
    void PushClipRect(RectI rect);
    void PushClipPath(const Path& path, const Matrix& m, FillRule rule);
    void PopClip();
    RectI ClipBounds() const;
    // The same intersections made in the top clip itself, which the next PopClip removes whole:
    // no new entry and, for a path, at most one new mask (none when the top clip had its own,
    // which takes the product in place). With only the surface's clip, they push.
    void IntersectClipRect(RectI rect);
    void IntersectClipPath(const Path& path, const Matrix& m, FillRule rule);
    // Clip entries pushed (the surface's own not counted), and bytes of masks in use.
    size_t ClipDepth() const;
    size_t MaskBytes() const;

    // Layers: what is drawn between BeginLayer and its end goes into pixels of its own, over `bounds` within
    // the clip, under that rectangle as the only clip. An Isolated layer starts with nothing, OnBackdrop
    // with what is under it; a Mask one does not care for the clip, only for the surface's columns.
    // False, nothing begun, where there is nothing to cover, past kMaxLayers or 4 times the surface's
    // pixels and 4 M held by all, and without budget: a layer costs the pixels it covers and
    // something a row, its end twice the pixels, from BlendMode::Hue on eight times.
    enum class Layer : uint8_t { Isolated, OnBackdrop, Mask, Tile };
    static constexpr size_t kMaxLayers = 16;
    bool BeginLayer(const RectI& bounds, Layer kind);
    // Draws the layer on what it lies on, under the clip there, times `opacity` and `mask` (nullptr:
    // none): an Isolated one in `mode`, one OnBackdrop in the place of its backdrop.
    void EndLayer(BlendMode mode, uint8_t opacity, const MaskPlane* mask);
    // Makes the layer a mask instead: the luminosity of its pixels over the opaque `ground`, or their
    // alpha; through `transfer`, 256 bytes, when given. mask.outside stays.
    void EndLayerAsMask(bool luminosity, uint32_t ground, const uint8_t* transfer, MaskPlane& mask);
    // A layer that lies on nothing: a surface of its own, of any size, which begins clear and is the one
    // SurfaceBounds tells of. EndTile gives its pixels, premultiplied, a row `width` long. Limits and costs
    // are those of layers.
    bool BeginTile(int width, int height);
    void EndTile(PixelVector& pixels);
    // The surface's rectangle, whatever layer is drawn into; within a tile the tile's.
    const RectI& SurfaceBounds() const;

    // The budget every later drawing call spends (gfx/budget.h; nullptr: unlimited): fills and
    // strokes through the rasterizer and stroker, rectangles, masks and copied images one pixel
    // per pixel written. Once it is stopped, drawing and clip calls draw nothing (a clip path
    // then clips everything away).
    void SetBudget(WorkBudget* budget);
    // Frees scratch buffers grown beyond about `bytes`: after an unusually large page.
    void Trim(size_t bytes);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// p[0..n) = v.
void FillPixels(uint32_t* p, size_t n, uint32_t v);

} // namespace rgui::gfx
