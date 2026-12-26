// SPDX-License-Identifier: Apache-2.0
#include "gfx/mesh.h"

#include "gfx/budget.h"
#include "gfx/kernels.h"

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
    double dc[3];

    Side(const MeshPoint& upper, const MeshPoint& lower) : from(upper) {
        const double height = lower.y - upper.y, inverse = height > 0 ? 1 / height : 0;
        dx = (lower.x - upper.x) * inverse;
        for (int i = 0; i < 3; i++) dc[i] = static_cast<double>(lower.c[i] - upper.c[i]) * inverse;
    }
    double X(double y) const { return from.x + (y - from.y) * dx; }
    double C(int i, double y) const { return static_cast<double>(from.c[i]) + (y - from.y) * dc[i]; }
};

} // namespace

MeshPainter::MeshPainter(uint32_t* pixels, const RectI& area, const uint32_t* steps, float last, WorkBudget& budget)
    : pixels_(pixels), area_(area), steps_(steps), last_(last), budget_(budget) {}

void MeshPainter::Triangle(const MeshPoint& a, const MeshPoint& b, const MeshPoint& c) {
    const double sum = a.x + a.y + b.x + b.y + c.x + c.y;
    if (!budget_.Take(budget_.geometry, 1, WorkBudget::Stop::Geometry) || !(sum - sum == 0)) return;
    const MeshPoint *top = &a, *middle = &b, *bottom = &c;
    if (middle->y < top->y) std::swap(top, middle);
    if (bottom->y < middle->y) std::swap(middle, bottom);
    if (middle->y < top->y) std::swap(top, middle);
    const int first = FirstPixel(top->y, area_.y0, area_.y1), end = FirstPixel(bottom->y, area_.y0, area_.y1);
    if (first >= end) return;
    const Kernels& kernels = ActiveKernels();
    const Side whole(*top, *bottom), upper(*top, *middle), lower(*middle, *bottom);
    const bool wholeIsLeft = whole.X(middle->y) <= middle->x;
    uint64_t drawn = 0;
    for (int row = first; row < end; row++) {
        const double y = row + 0.5;
        const Side& other = y < middle->y ? upper : lower;
        const Side &left = wholeIsLeft ? whole : other, &right = wholeIsLeft ? other : whole;
        const double x0 = left.X(y), x1 = right.X(y);
        const int from = FirstPixel(x0, area_.x0, area_.x1), to = FirstPixel(x1, area_.x0, area_.x1);
        if (from >= to) continue;
        const double inverse = 1 / (x1 - x0), in = from + 0.5 - x0;
        float start[3], by[3];
        for (int i = 0; i < 3; i++) {
            const double c0 = left.C(i, y), step = (right.C(i, y) - c0) * inverse;
            start[i] = static_cast<float>(c0 + in * step);
            by[i] = static_cast<float>(step);
        }
        const size_t n = static_cast<size_t>(to - from);
        uint32_t* const out = pixels_ + static_cast<size_t>(row - area_.y0) * static_cast<size_t>(area_.Width()) +
                              static_cast<size_t>(from - area_.x0);
        if (steps_) {
            kernels.shadeLine(out, steps_, last_, start[0], by[0], 0, n);
        } else {
            for (float& level : start) level += 0.5f;  // to round
            kernels.shadeChannels(out, start, by, n);
        }
        drawn += n;
    }
    budget_.Take(budget_.pixels, drawn + static_cast<uint64_t>(end - first), WorkBudget::Stop::Pixels);
}

} // namespace rgui::gfx
