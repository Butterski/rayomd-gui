// SPDX-License-Identifier: Apache-2.0
#include "gfx/mesh.h"

#include "gfx/budget.h"
#include "gfx/kernels.h"

#include <algorithm>
#include <utility>

namespace rgui::gfx {
namespace {

// The first of the pixels lo, lo + 1, ... hi whose centre is at `v` or beyond it.
int FirstPixel(double v, int lo, int hi) {
    v -= 0.5;
    if (!(v > lo)) return lo;
    if (v >= hi) return hi;
    const int whole = static_cast<int>(v);
    return whole + (v > whole);
}

// A side of a triangle, from its upper end, so that both triangles at it get the same numbers.
struct Side {
    const MeshPoint& from;
    double dx;

    Side(const MeshPoint& upper, const MeshPoint& lower) : from(upper) {
        const double height = lower.y - upper.y;
        dx = height > 0 ? (lower.x - upper.x) / height : 0;
    }
    double X(double y) const { return from.x + (y - from.y) * dx; }
};

} // namespace

MeshPainter::MeshPainter(uint32_t* pixels, const RectI& area, const uint32_t* steps, float last, WorkBudget& budget,
                         bool inks)
    : pixels_(pixels), area_(area), steps_(steps), last_(last), budget_(budget), inks_(inks) {}

void MeshPainter::Triangle(const MeshPoint& a, const MeshPoint& b, const MeshPoint& c) {
    const double sum = a.x + a.y + b.x + b.y + c.x + c.y;
    if (!budget_.Take(budget_.geometry, 1, WorkBudget::Stop::Geometry) || !(sum - sum == 0)) return;
    const MeshPoint *top = &a, *middle = &b, *bottom = &c;
    if (middle->y < top->y) std::swap(top, middle);
    if (bottom->y < middle->y) std::swap(middle, bottom);
    if (middle->y < top->y) std::swap(top, middle);
    const int begin = FirstPixel(top->y, area_.y0, area_.y1), end = FirstPixel(bottom->y, area_.y0, area_.y1);
    if (begin >= end) return;
    const Kernels& kernels = ActiveKernels();
    const Side whole(*top, *bottom), upper(*top, *middle), lower(*middle, *bottom);
    const bool wholeIsLeft = whole.X(middle->y) <= middle->x;
    // Over a triangle each channel is a plane: what it gains by a pixel to the right and by a row down.
    const double x1 = middle->x - top->x, y1 = middle->y - top->y, x2 = bottom->x - top->x, y2 = bottom->y - top->y;
    const double area = x1 * y2 - x2 * y1;
    // One with next to no area has the colour of its top: its slopes would be rounding alone.
    const double inverse = area > 1e-6 || area < -1e-6 ? 1 / area : 0;
    double right[4], down[4];
    float by[4];
    for (int i = 0; i < 4; i++) {
        const double c1 = static_cast<double>(middle->c[i] - top->c[i]), c2 = static_cast<double>(bottom->c[i] - top->c[i]);
        right[i] = (c1 * y2 - c2 * y1) * inverse;
        down[i] = (c2 * x1 - c1 * x2) * inverse;
        by[i] = static_cast<float>(right[i]);
    }
    if (!steps_ && !inks_) by[3] = 0;
    uint64_t drawn = 0;
    for (int row = begin; row < end; row++) {
        const double y = row + 0.5;
        const Side& other = y < middle->y ? upper : lower;
        const double wholeX = whole.X(y), otherX = other.X(y);
        const double start = wholeIsLeft ? wholeX : otherX, stop = wholeIsLeft ? otherX : wholeX;
        // Colours are counted from the row's first pixel, in the area or left of it.
        const int own = FirstPixel(start, 0, area_.x1), from = std::max(own, area_.x0);
        const int to = FirstPixel(stop, area_.x0, area_.x1);
        if (from >= to) continue;
        const double x = own + 0.5 - top->x, below = y - top->y, half = steps_ ? 0 : 0.5;  // to round levels
        float first[4];
        for (int i = 0; i < 4; i++) {
            first[i] = static_cast<float>(static_cast<double>(top->c[i]) + half + x * right[i] + below * down[i]);
        }
        if (!inks_) first[3] = 255;
        const size_t n = static_cast<size_t>(to - from);
        uint32_t* const out = pixels_ + static_cast<size_t>(row - area_.y0) * static_cast<size_t>(area_.Width()) +
                              static_cast<size_t>(from - area_.x0);
        if (steps_) {
            kernels.shadeLine(out, steps_, last_, first[0], by[0], from - own, n);
        } else {
            kernels.shadeChannels(out, first, by, from - own, n);
            if (inks_) kernels.cmykToBgra(reinterpret_cast<const uint8_t*>(out), out, n);
        }
        drawn += n;
    }
    budget_.Take(budget_.pixels, drawn + static_cast<uint64_t>(end - begin), WorkBudget::Stop::Pixels);
}

} // namespace rgui::gfx
