// SPDX-License-Identifier: Apache-2.0
// The kernels of image rows: samples to pixels, pixels to the mean of squares, masks. As those of
// gfx/kernels.h, whose Kernels holds them, each is defined exactly, and its SSE2 and AVX2 forms
// give the bytes of the C++ reference for every input, any n including 0 and any alignment. A
// pixel is 0xAARRGGBB; bits and samples below a byte come most significant first; mul255 as in
// gfx/kernels.h.
//
// bitsToPixels: dst[i] = colors[bit i].
// countBits: counts[i >> shift] += bit i, i below n, shift 1 to 6. Bits past n may be anything.
// meanOfFour: channel c of dst[i] = (S + 2) >> 2, S the sum of c of above[2 i], above[2 i + 1], below[2 i] and
//   below[2 i + 1].
// addPixels: sums[4 i + c] += channel c of src[i], c from blue to alpha.
// meanPixels: the mean of squares: channel c of dst[i] = (S + half) >> 2 shift, S the sum of
//   sums[4 j + c] over the 2^shift columns j of cell i and half = 1 << (2 shift - 1); shift 1 to 6
//   and no sum over 2^shift 255.
// grayToPixels: dst[i] = 0xFF, src[i], src[i], src[i].
// unpackSamples: dst[i] = sample i of 1, 2 or 4 bits, or the upper byte of sample i of 16.
// invertSamples: dst[i] = 255 - src[i].
// clearKeyed: pixels[i] = 0 where each of the four bytes at codes + 4 i lies within the bytes of
//   `low` and `high` (the first byte against the lowest).
// premultiply: with a the lowest byte of mask[i]: alpha a, and channels mul255(c, a) of pixels[i],
//   whose own alpha is taken as 255.
// premultiplyMatte: the same for colours blended with `matte` beforehand (ISO 32000-1 section
//   11.6.5.3): channels max(0, min(a, c - mul255(matte_c, 255 - a))).
// commonBits: the bits that all n pixels have (all ones for none), by whose alpha they are opaque or not.
// doubleSamples: dst[i] = src[i / 2].
// interleaveInks: dst[4 i + p] = planes[p][i], four planes.
// invertedInks: dst[4 i] on = 255 - red, 255 - green, 255 - blue of src[i], black[i].
// planesToPixels: dst[i] = 0xFF, planes[0][i], planes[1][i], planes[2][i] (red to blue).
// multiplyInks: alpha 0xFF, and channels mul255(c ^ flipColors, black[i] ^ flipBlack) of pixels[i]; each flip is 0 or
//   0xFF, for amounts of light stored as amounts of ink.
// pixelsToRgb: dst[3 i] on = red, green, blue of src[i].
// dequantize: out[i] = levels[i] * divisors[i], saturated to 16 bits, for the 64 coefficients of a JPEG's block.
// reduceBlock: a JPEG's block of 8 x 8 dequantized coefficients, row by row, at 1/2^shift, shift 1 or 2: each sample
//   the mean of a square of the inverse transform's, by weights of 15 bits down the columns (4 bits kept behind the point,
//   saturated to 16) and then along the rows, plus 128, clamped.
// addLeft: row[i] += row[i - distance] (modulo 256), i from distance to size - 1 in order. In SSE2
//   only: the sums run through the row, and wider registers gain nothing.
#pragma once

#include <cstddef>
#include <cstdint>

namespace rgui::gfx {

struct ImageKernels {
    void (*bitsToPixels)(const uint8_t* bits, const uint32_t* colors, uint32_t* dst, size_t n);
    void (*countBits)(const uint8_t* bits, uint16_t* counts, size_t n, int shift);
    void (*meanOfFour)(const uint32_t* above, const uint32_t* below, uint32_t* dst, size_t cells);
    void (*addPixels)(const uint32_t* src, uint16_t* sums, size_t n);
    void (*meanPixels)(const uint16_t* sums, uint32_t* dst, size_t cells, int shift);
    void (*grayToPixels)(const uint8_t* src, uint32_t* dst, size_t n);
    void (*unpackSamples)(const uint8_t* packed, int bits, uint8_t* dst, size_t n);
    void (*invertSamples)(const uint8_t* src, uint8_t* dst, size_t n);
    void (*clearKeyed)(const uint8_t* codes, uint32_t low, uint32_t high, uint32_t* pixels, size_t n);
    void (*premultiply)(uint32_t* pixels, const uint32_t* mask, size_t n);
    void (*premultiplyMatte)(uint32_t* pixels, const uint32_t* mask, uint32_t matte, size_t n);
    uint32_t (*commonBits)(const uint32_t* pixels, size_t n);
    void (*doubleSamples)(const uint8_t* src, uint8_t* dst, size_t n);
    void (*interleaveInks)(const uint8_t* const* planes, uint8_t* dst, size_t n);
    void (*invertedInks)(const uint32_t* src, const uint8_t* black, uint8_t* dst, size_t n);
    void (*planesToPixels)(const uint8_t* const* planes, uint32_t* dst, size_t n);
    void (*multiplyInks)(uint32_t* pixels, const uint8_t* black, uint8_t flipColors, uint8_t flipBlack, size_t n);
    void (*pixelsToRgb)(const uint32_t* src, uint8_t* dst, size_t n);
    void (*dequantize)(const int16_t* levels, const uint16_t* divisors, int16_t* out);
    void (*reduceBlock)(const int16_t* coefficients, uint8_t* out, size_t stride, int shift);
    void (*addLeft)(uint8_t* row, size_t size, size_t distance);
};

// The three sets, for the tables of gfx/kernels.cpp and the tests; AVX2 needs a CPU with it.
extern const ImageKernels kImageScalar;
extern const ImageKernels kImageSse2;
extern const ImageKernels kImageAvx2;

} // namespace rgui::gfx
