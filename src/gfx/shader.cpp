// SPDX-License-Identifier: Apache-2.0
#include "gfx/shader.h"

#include "common/exact_math.h"
#include "gfx/budget.h"

#include <algorithm>
#include <cstring>

namespace rgui::gfx {

using RayoMd::ExactMath::Floor;

void PictureShader::Row(int y, int x0, int n, uint32_t* out) const {
    const int from = std::clamp(area_.x0 - x0, 0, n), to = std::clamp(area_.x1 - x0, from, n);
    if (y < area_.y0 || y >= area_.y1 || from == to) {
        std::fill(out, out + n, nothing_);
        return;
    }
    std::fill(out, out + from, nothing_);
    const uint32_t* const row = pixels_.data() + static_cast<ptrdiff_t>(y - area_.y0) * area_.Width();
    std::copy(row + (x0 + from - area_.x0), row + (x0 + to - area_.x0), out + from);
    std::fill(out + to, out + n, nothing_);
}

TileSteps::TileSteps(double first, double length) : step(length), origin(first - Floor(first / length) * length) {
    if (!(origin >= 0 && origin < step)) origin = 0;  // so far away that nothing of it is known
}

int TileSteps::Start(double k) const {
    return static_cast<int>(Floor(origin + k * step + 0.5));
}

double TileSteps::Find(int at) const {
    double k = Floor((at + 0.5 - origin) / step);
    while (Start(k) > at) --k;
    while (Start(k + 1) <= at) ++k;
    return k;
}

void TileShader::Row(int y, int x0, int n, uint32_t* out) const {
    const uint32_t* const row = tile_.data() + static_cast<ptrdiff_t>(y - y_.Start(y_.Find(y))) * width_;
    double k = x_.Find(x0);
    int start = x_.Start(k);
    for (int x = x0; x < x0 + n;) {
        const int next = x_.Start(++k), end = std::min(next, x0 + n);
        std::memcpy(out + (x - x0), row + (x - start), static_cast<size_t>(end - x) * sizeof(uint32_t));
        x = end;
        start = next;
    }
}

void TurnedTileShader::Row(int y, int x0, int n, uint32_t* out) const {
    constexpr uint64_t kUnits = 10;  // a pixel, above what every row pays
    if (!budget_.Take(budget_.pixels, kUnits * static_cast<uint64_t>(n), WorkBudget::Stop::Pixels)) {
        std::fill(out, out + n, 0u);
        return;
    }
    // Between the centres of the pixels before and after a place, which is `width_` on the same again.
    const auto between = [](double at, int size, int& from, int& to, uint32_t& share) {
        at -= 0.5;
        at -= Floor(at / size) * size;
        from = std::clamp(static_cast<int>(at), 0, size - 1);
        to = from + 1 < size ? from + 1 : 0;
        share = static_cast<uint32_t>(std::clamp((at - from) * 256, 0.0, 256.0));
    };
    const auto mix = [](uint32_t a, uint32_t b, uint32_t share) {
        const uint32_t even = ((a & 0xFF00FF) * (256 - share) + (b & 0xFF00FF) * share) >> 8 & 0xFF00FF;
        return even | (((a >> 8 & 0xFF00FF) * (256 - share) + (b >> 8 & 0xFF00FF) * share) & 0xFF00FF00);
    };
    for (int i = 0; i < n; ++i) {
        double u = 0, v = 0;
        toTile_.Apply(x0 + i + 0.5, y + 0.5, u, v);
        int left = 0, right = 0, upper = 0, lower = 0;
        uint32_t across = 0, down = 0;
        between(u, width_, left, right, across);
        between(v, height_, upper, lower, down);
        const uint32_t* const above = tile_.data() + static_cast<ptrdiff_t>(upper) * width_;
        const uint32_t* const below = tile_.data() + static_cast<ptrdiff_t>(lower) * width_;
        out[i] = mix(mix(above[left], above[right], across), mix(below[left], below[right], across), down);
    }
}

} // namespace rgui::gfx
