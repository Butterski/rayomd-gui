// SPDX-License-Identifier: Apache-2.0
// Triangles whose colours run from corner to corner, drawn opaque into pixels of their own: what the
// meshes of a PDF become.
#pragma once

#include "gfx/geometry.h"

#include <cstddef>
#include <cstdint>

namespace rgui::gfx {

struct WorkBudget;

struct MeshPoint {
    double x = 0;
    double y = 0;
    // Blue, green and red in levels; with `inks` cyan, magenta, yellow and black, full at 255; with steps,
    // in the first, the place among them.
    float c[4] = {};
};

class MeshPainter {
public:
    // Draws into the rows of `pixels`, which are those of `area` (no coordinate below 0). With `steps`
    // colours are looked up there, at places cut to [0, last]; with `inks` they are mixed as inks and seen
    // as cmyk_to_bgra (kernels.h) has them. A triangle costs one of `budget`'s geometry, each pixel and row
    // of it one of its pixels.
    MeshPainter(uint32_t* pixels, const RectI& area, const uint32_t* steps, float last, WorkBudget& budget, bool inks = false);

    // The pixels whose centres lie in the triangle; those on an edge that two share belong to one of
    // them. A pixel's colour is the same in any area. Nothing for a corner that is not finite.
    void Triangle(const MeshPoint& a, const MeshPoint& b, const MeshPoint& c);

private:
    uint32_t* pixels_;
    RectI area_;
    const uint32_t* steps_;
    float last_;
    WorkBudget& budget_;
    bool inks_;
};

} // namespace rgui::gfx
