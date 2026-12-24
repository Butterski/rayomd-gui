// SPDX-License-Identifier: Apache-2.0
// Numbers of a PDF brought into the ranges that drawing works in: files hold any double.
#pragma once

#include "common/exact_math.h"

#include <cstdint>

namespace rgui::pdf {

inline bool Finite(double v) {
    return v == v && v - v == 0;
}

// `v` within [lo, hi]; a NaN gives lo.
inline double Within(double v, double lo, double hi) {
    return v > lo ? (v < hi ? v : hi) : lo;
}

// A user-space coordinate as a float, kept in float's range.
inline float ToFloat(double v) {
    if (v > 1e30) return 1e30f;
    if (v < -1e30) return -1e30f;
    return static_cast<float>(v);
}

// A share of 0 to 1 as a byte.
inline uint8_t ToByte(double v) {
    if (!(v > 0)) return 0;
    if (v >= 1) return 255;
    return static_cast<uint8_t>(RayoMd::ExactMath::LRound(v * 255.0));
}

} // namespace rgui::pdf
