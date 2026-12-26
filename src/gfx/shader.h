// SPDX-License-Identifier: Apache-2.0
// What fills an area with colours that change from pixel to pixel: gradients, meshes, functions.
#pragma once

#include <cstddef>
#include <cstdint>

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

} // namespace rgui::gfx
