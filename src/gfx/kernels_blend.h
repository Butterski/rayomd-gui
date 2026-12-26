// SPDX-License-Identifier: Apache-2.0
// The kernels of transparency groups: blend modes, masks, layers over what is under them. As those of
// gfx/kernels.h, whose Kernels holds them, each is defined exactly, and its SSE2 and AVX2 forms give the
// bytes of the C++ reference for every input, any n including 0 and any alignment.
//
// modes[m]: dst[i] = src[i] over dst[i] in blend mode m (ISO 32000-1 section 11.3.5), both premultiplied,
//   by channels c, alpha too, with s and sa of src, d and da of dst:
//     (s (255 - da) + d (255 - sa) + B) / 255, rounded and at most 255, where B is as many 255ths of
//   sa da times the mode's function of the colours s / sa and d / da. In whole numbers, modulo 2^16:
//     Multiply s d, Screen s da + d sa - s d, Darken min(s da, d sa), Lighten the greater,
//     HardLight 2 s d where 2 s <= sa, else sa da - 2 (da - d) (sa - s), Overlay the same by 2 d <= da,
//     Difference s da + d sa - 2 min(s da, d sa) and Exclusion s da + d sa - 2 s d, whose alpha is Screen's.
//   ColorDodge, ColorBurn and SoftLight in floats, as kernels_blend.cpp has them; Hue, Saturation, Color and
//   Luminosity in C++ alone, being rare. Normal is span_over. A pixel of src that is 0 leaves dst as it is.
// between: channel c of dst[i] = (d (255 - k) + s k) / 255, rounded, k = share[i]; equal pixels stay.
// scale: out[i] = mul255(c, share[i]) for each channel c of src[i].
// luminosity: out[i] = (77 R + 151 G + 28 B + 128) >> 8 of src[i] over the opaque colour `ground`: channels
//   c + mul255(ground_c, 255 - sa), kept to their low byte.
#pragma once

#include <cstddef>
#include <cstdint>

namespace rgui::gfx {

enum class BlendMode : uint8_t {
    Normal, Multiply, Screen, Overlay, Darken, Lighten, ColorDodge, ColorBurn, HardLight, SoftLight, Difference, Exclusion,
    Hue, Saturation, Color, Luminosity,
};
inline constexpr size_t kBlendModes = 16;

struct BlendKernels {
    void (*modes[kBlendModes])(uint32_t* dst, const uint32_t* src, size_t n);  // by BlendMode
    void (*between)(uint32_t* dst, const uint32_t* src, const uint8_t* share, size_t n);
    void (*scale)(uint32_t* out, const uint32_t* src, const uint8_t* share, size_t n);
    void (*luminosity)(uint8_t* out, const uint32_t* src, uint32_t ground, size_t n);
};

// The three sets, for the tables of gfx/kernels.cpp and the tests; AVX2 needs a CPU with it.
extern const BlendKernels kBlendScalar;
extern const BlendKernels kBlendSse2;
extern const BlendKernels kBlendAvx2;

} // namespace rgui::gfx
