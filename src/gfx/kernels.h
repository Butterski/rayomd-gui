// SPDX-License-Identifier: Apache-2.0
// The pixel and JPEG kernels. Every kernel's arithmetic is defined exactly, so the C++ scalar
// reference and the x86-64 code (the assembly of gfx/x86_64/*.S, the intrinsics of
// gfx/kernels_simd.cpp and gfx/kernels_color.cpp) produce the same bytes for every input.
// mul255(a, b) = (t + (t >> 8)) >> 8 with t = a * b + 128.
//
// accumulate_row: for i in [0, width): acc += cells[2i]; v = (acc << 9) - cells[2i+1] (int32,
//   wrapping); a = v >> 9 (arithmetic); m = |a| as (a ^ (a >> 31)) - (a >> 31). NonZero:
//   alpha[i] = min(m, 255). EvenOdd (evenOdd != 0): m &= 511; if (m > 256) m = 512 - m;
//   alpha[i] = min(m, 255). Sets cells[2i] = cells[2i+1] = 0. Returns the OR of all alpha bytes.
// blend_solid: per pixel and channel c (A, R, G, B): s = mul255(color_c, cov), sa =
//   mul255(color_a, cov); dst_c = s + mul255(dst_c, 255 - sa).
// blend_span: the same with a premultiplied src pixel per destination pixel.
// idct_islow: the IJG "islow" integer IDCT (Loeffler-Ligtenberg-Moschytz, CONST_BITS 13,
//   PASS1_BITS 2, the 12 FIX_* constants), columns then rows, rounding by adding 1 << (n - 1)
//   before each arithmetic shift, int32 wrapping arithmetic, the pass-1 results saturated to
//   int16 (as SIMD implementations hold them). Input: the dequantized 8x8 block in natural
//   order. Output: clamp(x + 128, 0, 255), row r at out + r * stride.
// ycc_to_bgra: with cb' = Cb - 128, cr' = Cr - 128: R = Y + ((91881 cr' + 32768) >> 16),
//   G = Y + ((-22554 cb' - 46802 cr' + 32768) >> 16), B = Y + ((116130 cb' + 32768) >> 16),
//   each clamped to 0..255, alpha 255. planes[0..2] are Y, Cb, Cr, n samples each.
// bilinear_row: for i in [0, n): x = xs[i], w0 = ws[i] & 0xFFFF, w1 = ws[i] >> 16 (w0 + w1 =
//   256), y0 = 256 - wy1 (wy1 in 0..255); per channel c, with a = rowA[x], b = rowA[x + 1],
//   p = rowB[x], q = rowB[x + 1]: v = (a_c y0 + p_c y1) w0 + (b_c y0 + q_c y1) w1, dst[i]_c =
//   (v + 32768) >> 16. Reads rowA and rowB only at xs[i] and xs[i] + 1.
// blend_mask: blend_solid of each of h rows, row r of dst at dst + r * dstStride (pixels) under
//   coverage at mask + r * maskStride (bytes), w pixels each (a glyph or icon mask drawn whole).
// transpose_pixels: dst[x * dstStride + y] = src[y * srcStride + x] for x in [0, w), y in [0, h); a negative
//   stride, from the last row on, mirrors that side. The two do not overlap.
// reverse_pixels: dst[i] = src[n - 1 - i] for i in [0, n). The two do not overlap.
// blend_over: blend_solid of n pixels under full coverage, for a premultiplied colour (no channel above
//   its alpha).
// rgb_to_bgra: dst[i] = 0xFF, src[3i], src[3i + 1], src[3i + 2] as 0xAARRGGBB. Reads 3n bytes.
// cmyk_to_bgra: four inks a pixel, 0 to 255, as the colours of printing inks on paper, opaque. In
//   unsigned 16-bit words, m(a, b) = (a b) >> 16 and mix(a, b, t) = a - m(a, t) + m(b, t): with
//   t = 257 ink, per channel the eight solid colours of kInk (128 a level) are mixed by yellow,
//   magenta and cyan into p, w = m(m(65535 - tc, 65535 - tm), 65535 - ty) is what the paper
//   shows, q = m(p, 6554) + m(w, kBlack) the colour under full black, and the channel is
//   (mix(p, q, tk) + 64) >> 7.
#pragma once

#include "gfx/kernels_image.h"

#include <cstddef>
#include <cstdint>

extern "C" {

uint32_t rgui_accumulate_row_scalar(int32_t* cells, uint8_t* alpha, size_t width, uint32_t evenOdd);
void rgui_blend_solid_scalar(uint32_t* dst, const uint8_t* coverage, size_t n, uint32_t color);
void rgui_blend_span_scalar(uint32_t* dst, const uint32_t* src, const uint8_t* coverage, size_t n);
void rgui_idct_islow_scalar(const int16_t* coefficients, uint8_t* out, size_t stride);
void rgui_ycc_to_bgra_scalar(const uint8_t* const* planes, uint32_t* dst, size_t n);
void rgui_bilinear_row_scalar(const uint32_t* rowA, const uint32_t* rowB, uint32_t wy1, const int32_t* xs,
                              const uint32_t* ws, size_t n, uint32_t* dst);
void rgui_blend_mask_scalar(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w,
                            size_t h, uint32_t color);
void rgui_transpose_pixels_scalar(const uint32_t* src, ptrdiff_t srcStride, uint32_t* dst, ptrdiff_t dstStride, size_t w,
                                  size_t h);
void rgui_reverse_pixels_scalar(uint32_t* dst, const uint32_t* src, size_t n);
void rgui_blend_over_scalar(uint32_t* dst, size_t n, uint32_t color);
void rgui_rgb_to_bgra_scalar(const uint8_t* src, uint32_t* dst, size_t n);
void rgui_cmyk_to_bgra_scalar(const uint8_t* src, uint32_t* dst, size_t n);

// The x86-64 assembly (gfx/x86_64/*.S): same signatures and results, any n including 0, any
// pointer alignment. The avx2 variants need a CPU with AVX2.
uint32_t rgui_accumulate_row_sse2(int32_t* cells, uint8_t* alpha, size_t width, uint32_t evenOdd);
uint32_t rgui_accumulate_row_avx2(int32_t* cells, uint8_t* alpha, size_t width, uint32_t evenOdd);
void rgui_blend_span_sse2(uint32_t* dst, const uint32_t* src, const uint8_t* coverage, size_t n);
void rgui_blend_span_avx2(uint32_t* dst, const uint32_t* src, const uint8_t* coverage, size_t n);
void rgui_idct_islow_sse2(const int16_t* coefficients, uint8_t* out, size_t stride);
void rgui_ycc_to_bgra_sse2(const uint8_t* const* planes, uint32_t* dst, size_t n);
void rgui_ycc_to_bgra_avx2(const uint8_t* const* planes, uint32_t* dst, size_t n);

// The intrinsics (gfx/kernels_simd.cpp, gfx/kernels_color.cpp): same signatures and results, any n including 0, any
// pointer alignment. The avx2 variants need a CPU with AVX2.
void rgui_bilinear_row_sse2(const uint32_t* rowA, const uint32_t* rowB, uint32_t wy1, const int32_t* xs,
                            const uint32_t* ws, size_t n, uint32_t* dst);
void rgui_bilinear_row_avx2(const uint32_t* rowA, const uint32_t* rowB, uint32_t wy1, const int32_t* xs,
                            const uint32_t* ws, size_t n, uint32_t* dst);
void rgui_blend_solid_sse2(uint32_t* dst, const uint8_t* coverage, size_t n, uint32_t color);
void rgui_blend_solid_avx2(uint32_t* dst, const uint8_t* coverage, size_t n, uint32_t color);
void rgui_blend_over_sse2(uint32_t* dst, size_t n, uint32_t color);
void rgui_blend_over_avx2(uint32_t* dst, size_t n, uint32_t color);
void rgui_blend_mask_sse2(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h,
                          uint32_t color);
void rgui_blend_mask_avx2(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h,
                          uint32_t color);
void rgui_transpose_pixels_sse2(const uint32_t* src, ptrdiff_t srcStride, uint32_t* dst, ptrdiff_t dstStride, size_t w,
                                size_t h);
void rgui_transpose_pixels_avx2(const uint32_t* src, ptrdiff_t srcStride, uint32_t* dst, ptrdiff_t dstStride, size_t w,
                                size_t h);
void rgui_reverse_pixels_sse2(uint32_t* dst, const uint32_t* src, size_t n);
void rgui_reverse_pixels_avx2(uint32_t* dst, const uint32_t* src, size_t n);
void rgui_rgb_to_bgra_sse2(const uint8_t* src, uint32_t* dst, size_t n);
void rgui_rgb_to_bgra_avx2(const uint8_t* src, uint32_t* dst, size_t n);
void rgui_cmyk_to_bgra_sse2(const uint8_t* src, uint32_t* dst, size_t n);
void rgui_cmyk_to_bgra_avx2(const uint8_t* src, uint32_t* dst, size_t n);

} // extern "C"

namespace rgui::gfx {

// cmyk_to_bgra's constants, red, green and blue: the colours of solid inks as programs for print
// show them, by cyan (4), magenta (2) and yellow (1), and what black adds to a tenth of paper.
inline constexpr uint16_t kInk[3][8] = {
    {255 * 128, 255 * 128, 236 * 128, 237 * 128, 0, 0, 46 * 128, 54 * 128},
    {255 * 128, 242 * 128, 0, 28 * 128, 174 * 128, 166 * 128, 49 * 128, 54 * 128},
    {255 * 128, 0, 140 * 128, 36 * 128, 239 * 128, 81 * 128, 146 * 128, 57 * 128}};
inline constexpr uint16_t kBlack[3] = {1216, 704, 832};

struct Kernels {
    uint32_t (*accumulateRow)(int32_t* cells, uint8_t* alpha, size_t width, uint32_t evenOdd);
    void (*blendSolid)(uint32_t* dst, const uint8_t* coverage, size_t n, uint32_t color);
    void (*blendSpan)(uint32_t* dst, const uint32_t* src, const uint8_t* coverage, size_t n);
    void (*yccToBgra)(const uint8_t* const* planes, uint32_t* dst, size_t n);
    void (*bilinearRow)(const uint32_t* rowA, const uint32_t* rowB, uint32_t wy1, const int32_t* xs, const uint32_t* ws,
                        size_t n, uint32_t* dst);
    void (*blendMask)(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h,
                      uint32_t color);
    void (*transposePixels)(const uint32_t* src, ptrdiff_t srcStride, uint32_t* dst, ptrdiff_t dstStride, size_t w,
                            size_t h);
    void (*reversePixels)(uint32_t* dst, const uint32_t* src, size_t n);
    void (*blendOver)(uint32_t* dst, size_t n, uint32_t color);
    void (*rgbToBgra)(const uint8_t* src, uint32_t* dst, size_t n);
    void (*cmykToBgra)(const uint8_t* src, uint32_t* dst, size_t n);
    ImageKernels image;  // gfx/kernels_image.h
    const char* isa;     // "scalar", "sse2" or "avx2"
};

// The fastest kernels this CPU runs, chosen once: avx2 when the CPU (and OS) support AVX2,
// otherwise sse2.
const Kernels& ActiveKernels();
// The C++ references.
const Kernels& ScalarKernels();

// One 8x8 block through the IDCT kernel (sse2).
void IdctBlock(const int16_t* coefficients, uint8_t* out, size_t stride);

} // namespace rgui::gfx
