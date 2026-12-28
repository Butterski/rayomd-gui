// SPDX-License-Identifier: Apache-2.0
// What fills an area with colours that change from pixel to pixel: gradients, meshes, functions.
#pragma once

#include "gfx/geometry.h"
#include "gfx/surface.h"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace rgui::gfx {

class Shader {
public:
    virtual ~Shader() = default;
    // The premultiplied colours at the centres of the pixels (x0 + i, y), i below n; 0 where it paints
    // nothing. A pixel's depends on its place alone.
    virtual void Row(int y, int x0, int n, uint32_t* out) const = 0;
    // Whether every colour of every row is opaque.
    virtual bool Opaque() const { return false; }
    // Memory it holds, when that is as much as pixels.
    virtual size_t Bytes() const { return 0; }
};

struct WorkBudget;

// Pixels that lie at `area`; `nothing` around them.
class PictureShader final : public Shader {
public:
    PictureShader(const RectI& area, PixelVector pixels, uint32_t nothing)
        : area_(area), nothing_(nothing), pixels_(std::move(pixels)) {}

    uint32_t* Pixels() { return pixels_.data(); }
    void Row(int y, int x0, int n, uint32_t* out) const override;
    size_t Bytes() const override { return pixels_.capacity() * sizeof(uint32_t); }

private:
    RectI area_;
    uint32_t nothing_;
    PixelVector pixels_;
};

// Where the copies of a tile lie along x or y: copy k begins at the whole pixel nearest to origin + k step.
struct TileSteps {
    // `first`: where one of them begins; `step` is at least 1, both finite.
    TileSteps(double first, double step);

    int Start(double k) const;
    // The copy that pixel `at` is in.
    double Find(int at) const;

    double step;
    double origin;  // [0, step)
};

// A tile again and again, upright. It has more columns and rows than the steps are long: what the next copy
// begins with, for copies a pixel longer than others.
class TileShader final : public Shader {
public:
    TileShader(PixelVector tile, int width, const TileSteps& x, const TileSteps& y)
        : tile_(std::move(tile)), width_(width), x_(x), y_(y) {}

    void Row(int y, int x0, int n, uint32_t* out) const override;
    size_t Bytes() const override { return tile_.capacity() * sizeof(uint32_t); }

private:
    PixelVector tile_;
    int width_;
    TileSteps x_, y_;
};

// A tile again and again under any matrix, its pixels mixed; it goes on at its other side.
class TurnedTileShader final : public Shader {
public:
    // `toTile`: from the device's space to the tile's pixels. Rows pay `budget`.
    TurnedTileShader(PixelVector tile, int width, int height, const Matrix& toTile, WorkBudget& budget)
        : tile_(std::move(tile)), width_(width), height_(height), toTile_(toTile), budget_(budget) {}

    void Row(int y, int x0, int n, uint32_t* out) const override;
    size_t Bytes() const override { return tile_.capacity() * sizeof(uint32_t); }

private:
    PixelVector tile_;
    int width_, height_;
    Matrix toTile_;
    WorkBudget& budget_;
};

} // namespace rgui::gfx
