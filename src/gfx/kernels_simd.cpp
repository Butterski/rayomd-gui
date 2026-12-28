// SPDX-License-Identifier: Apache-2.0
// The kernels written with intrinsics (definitions in kernels.h): SSE2, the x86-64 baseline, and
// AVX2 compiled for its functions alone, which ActiveKernels picks once.
#include "gfx/kernels.h"
#include "gfx/simd.h"


#include <cstring>

// For the SSE2 steps that the AVX2 rows end with: left out of line, they cost a glyph ten times as much.
#define RGUI_INLINE __attribute__((always_inline)) inline

namespace {

using rgui::gfx::Load;
using rgui::gfx::Load256;
using rgui::gfx::LoadHalf;
using rgui::gfx::Mul255Words;
using rgui::gfx::Store;
using rgui::gfx::Store256;
using rgui::gfx::StoreHalf;

// bilinear_row's channels are 16-bit: a column's vertical blend a_c y0 + p_c y1 is at most
// 255 * 256 = 65,280, exact in a 16-bit lane. Biased by -32768 it is a signed word, so pmaddwd
// with the pair (w0, w1) gives v - 32768 * 256 exactly; kBias adds that back with the rounding
// 32768, and the sum stays within [32768, 16,744,448] before the shift.
constexpr int kBias = 32768 * 256 + 32768;

inline __m128i LoadPair(const uint32_t* p) {
    return _mm_loadl_epi64(reinterpret_cast<const __m128i*>(p));
}

// Two pixels' interleaved columns, (a, b) of rowA and (p, q) of rowB at x0 in the low half and
// x1 in the high half: the four channels of each, rounded, as dwords.
inline void BlendTwo(__m128i top, __m128i bottom, __m128i y0, __m128i y1, __m128i w0, __m128i w1, __m128i& r0,
                     __m128i& r1) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i sign = _mm_set1_epi16(-32768);
    const __m128i bias = _mm_set1_epi32(kBias);
    __m128i v0 = _mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(top, zero), y0),
                               _mm_mullo_epi16(_mm_unpacklo_epi8(bottom, zero), y1));
    __m128i v1 = _mm_add_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(top, zero), y0),
                               _mm_mullo_epi16(_mm_unpackhi_epi8(bottom, zero), y1));
    v0 = _mm_xor_si128(v0, sign);
    v1 = _mm_xor_si128(v1, sign);
    v0 = _mm_unpacklo_epi16(v0, _mm_srli_si128(v0, 8));
    v1 = _mm_unpacklo_epi16(v1, _mm_srli_si128(v1, 8));
    r0 = _mm_srli_epi32(_mm_add_epi32(_mm_madd_epi16(v0, w0), bias), 16);
    r1 = _mm_srli_epi32(_mm_add_epi32(_mm_madd_epi16(v1, w1), bias), 16);
}

// One pixel, for the tails.
inline uint32_t BlendOne(const uint32_t* rowA, const uint32_t* rowB, int32_t x, uint32_t w, __m128i y0,
                         __m128i y1) {
    const __m128i weights = _mm_set1_epi32(static_cast<int>(w));
    __m128i r0, r1;
    BlendTwo(LoadPair(rowA + x), LoadPair(rowB + x), y0, y1, weights, weights, r0, r1);
    const __m128i packed = _mm_packs_epi32(r0, r0);
    return static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(packed, packed)));
}

RGUI_AVX2 inline __m256i LoadFour(const uint32_t* row, const int32_t* xs) {
    const __m128i lo = _mm_unpacklo_epi64(LoadPair(row + xs[0]), LoadPair(row + xs[1]));
    const __m128i hi = _mm_unpacklo_epi64(LoadPair(row + xs[2]), LoadPair(row + xs[3]));
    return _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
}

// Four pixels as words, in the lane order of _mm256_packs_epi32: pixels 0, 1 in the low lane, 2,
// 3 in the high lane.
RGUI_AVX2 inline __m256i BlendFour(const uint32_t* rowA, const uint32_t* rowB, const int32_t* xs, const uint32_t* ws,
                                   __m256i y0, __m256i y1) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i sign = _mm256_set1_epi16(-32768);
    const __m256i bias = _mm256_set1_epi32(kBias);
    const __m256i top = LoadFour(rowA, xs);
    const __m256i bottom = LoadFour(rowB, xs);
    // v02: pixels 0 and 2 (the low halves of the lanes), v13: pixels 1 and 3.
    __m256i v02 = _mm256_add_epi16(_mm256_mullo_epi16(_mm256_unpacklo_epi8(top, zero), y0),
                                   _mm256_mullo_epi16(_mm256_unpacklo_epi8(bottom, zero), y1));
    __m256i v13 = _mm256_add_epi16(_mm256_mullo_epi16(_mm256_unpackhi_epi8(top, zero), y0),
                                   _mm256_mullo_epi16(_mm256_unpackhi_epi8(bottom, zero), y1));
    v02 = _mm256_xor_si256(v02, sign);
    v13 = _mm256_xor_si256(v13, sign);
    v02 = _mm256_unpacklo_epi16(v02, _mm256_srli_si256(v02, 8));
    v13 = _mm256_unpacklo_epi16(v13, _mm256_srli_si256(v13, 8));
    const __m256i w = _mm256_castsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(ws)));
    const __m256i w02 = _mm256_permutevar8x32_epi32(w, _mm256_setr_epi32(0, 0, 0, 0, 2, 2, 2, 2));
    const __m256i w13 = _mm256_permutevar8x32_epi32(w, _mm256_setr_epi32(1, 1, 1, 1, 3, 3, 3, 3));
    const __m256i r02 = _mm256_srli_epi32(_mm256_add_epi32(_mm256_madd_epi16(v02, w02), bias), 16);
    const __m256i r13 = _mm256_srli_epi32(_mm256_add_epi32(_mm256_madd_epi16(v13, w13), bias), 16);
    return _mm256_packs_epi32(r02, r13);
}

// mul255 of sixteen pairs of bytes, and of the lower eight.
inline __m128i Mul255Bytes(__m128i a, __m128i b) {
    const __m128i zero = _mm_setzero_si128();
    return _mm_packus_epi16(Mul255Words(_mm_unpacklo_epi8(a, zero), _mm_unpacklo_epi8(b, zero)),
                            Mul255Words(_mm_unpackhi_epi8(a, zero), _mm_unpackhi_epi8(b, zero)));
}
inline __m128i Mul255Eight(__m128i a, __m128i b) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i words = Mul255Words(_mm_unpacklo_epi8(a, zero), _mm_unpacklo_epi8(b, zero));
    return _mm_packus_epi16(words, words);
}

// blend_solid's arithmetic (kernels.h) on channel words: 255 - sa is sa ^ 255, and s + d is kept to its low byte as
// the reference keeps it.
// Two pixels as words (b g r a b g r a) under their coverage on each pixel's four words. The alpha of
// an opaque colour's s is the coverage itself.
template <bool kOpaque>
RGUI_INLINE __m128i BlendWords(__m128i d, __m128i cov, __m128i color) {
    const __m128i s = Mul255Words(color, cov);
    const __m128i alpha = kOpaque ? cov : _mm_shufflehi_epi16(_mm_shufflelo_epi16(s, 0xFF), 0xFF);
    const __m128i keep = _mm_xor_si128(alpha, _mm_set1_epi16(0xFF));
    return _mm_and_si128(_mm_add_epi16(s, Mul255Words(d, keep)), _mm_set1_epi16(0xFF));
}

// Four pixels under the four coverage bytes in the low dword of `cov`.
template <bool kOpaque>
RGUI_INLINE __m128i BlendFour(__m128i px, __m128i cov, __m128i color) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i x = _mm_unpacklo_epi8(cov, cov);  // c0 c0 c1 c1 c2 c2 c3 c3
    const __m128i y = _mm_unpacklo_epi16(x, x);      // c0 x4, c1 x4, c2 x4, c3 x4
    const __m128i lo = BlendWords<kOpaque>(_mm_unpacklo_epi8(px, zero), _mm_unpacklo_epi8(y, zero), color);
    const __m128i hi = BlendWords<kOpaque>(_mm_unpackhi_epi8(px, zero), _mm_unpackhi_epi8(y, zero), color);
    return _mm_packus_epi16(lo, hi);
}

// Two pixels in the low half of `px`, their coverage in the low word of `cov`.
template <bool kOpaque>
RGUI_INLINE __m128i BlendPair(__m128i px, __m128i cov, __m128i color) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i x = _mm_unpacklo_epi8(cov, cov);
    const __m128i y = _mm_unpacklo_epi8(_mm_unpacklo_epi16(x, x), zero);
    const __m128i lo = BlendWords<kOpaque>(_mm_unpacklo_epi8(px, zero), y, color);
    return _mm_packus_epi16(lo, lo);
}

// One row, 4 pixels at a time, then 2 and 1.
template <bool kOpaque>
RGUI_INLINE void BlendRow(uint32_t* d, const uint8_t* m, size_t w, __m128i color) {
    size_t i = 0;
    for (; i + 4 <= w; i += 4) {
        uint32_t c4;
        std::memcpy(&c4, m + i, 4);
        const __m128i px = _mm_loadu_si128(reinterpret_cast<const __m128i*>(d + i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(d + i),
                         BlendFour<kOpaque>(px, _mm_cvtsi32_si128(static_cast<int>(c4)), color));
    }
    if (w - i >= 2) {
        uint16_t c2;
        std::memcpy(&c2, m + i, 2);
        const __m128i px = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(d + i));
        _mm_storel_epi64(reinterpret_cast<__m128i*>(d + i), BlendPair<kOpaque>(px, _mm_cvtsi32_si128(c2), color));
        i += 2;
    }
    if (i < w) {
        const __m128i px = _mm_cvtsi32_si128(static_cast<int>(d[i]));
        d[i] = static_cast<uint32_t>(_mm_cvtsi128_si32(BlendPair<kOpaque>(px, _mm_cvtsi32_si128(m[i]), color)));
    }
}

inline __m128i ColorWords(uint32_t color) {
    return _mm_unpacklo_epi8(_mm_set1_epi32(static_cast<int>(color)), _mm_setzero_si128());
}

template <bool kOpaque>
void BlendRows(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h, uint32_t color) {
    const __m128i c = ColorWords(color);
    for (size_t r = 0; r < h; r++) BlendRow<kOpaque>(dst + r * dstStride, mask + r * maskStride, w, c);
}

RGUI_AVX2 inline __m256i Mul255Bytes(__m256i a, __m256i b) {
    const __m256i zero = _mm256_setzero_si256();
    return _mm256_packus_epi16(Mul255Words(_mm256_unpacklo_epi8(a, zero), _mm256_unpacklo_epi8(b, zero)),
                               Mul255Words(_mm256_unpackhi_epi8(a, zero), _mm256_unpackhi_epi8(b, zero)));
}

template <bool kOpaque>
RGUI_AVX2 inline __m256i BlendWords(__m256i d, __m256i cov, __m256i color) {
    const __m256i s = Mul255Words(color, cov);
    const __m256i alpha = kOpaque ? cov : _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(s, 0xFF), 0xFF);
    const __m256i keep = _mm256_xor_si256(alpha, _mm256_set1_epi16(0xFF));
    return _mm256_and_si256(_mm256_add_epi16(s, Mul255Words(d, keep)), _mm256_set1_epi16(0xFF));
}

// transpose_pixels' tiles, a side the pixels of a register: rows of src into columns of dst.
inline void TransposeFour(const uint32_t* src, ptrdiff_t srcStride, uint32_t* dst, ptrdiff_t dstStride) {
    const auto row = [&](ptrdiff_t y) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + y * srcStride)); };
    const auto put = [&](ptrdiff_t x, __m128i v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + x * dstStride), v); };
    const __m128i r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3);
    const __m128i a = _mm_unpacklo_epi32(r0, r1), b = _mm_unpacklo_epi32(r2, r3);
    const __m128i c = _mm_unpackhi_epi32(r0, r1), d = _mm_unpackhi_epi32(r2, r3);
    put(0, _mm_unpacklo_epi64(a, b));
    put(1, _mm_unpackhi_epi64(a, b));
    put(2, _mm_unpacklo_epi64(c, d));
    put(3, _mm_unpackhi_epi64(c, d));
}

RGUI_AVX2 inline void TransposeEight(const uint32_t* src, ptrdiff_t srcStride, uint32_t* dst, ptrdiff_t dstStride) {
    // Four columns at a time, the rows below in the high lanes, so that no step crosses the lanes.
    for (ptrdiff_t half = 0; half < 8; half += 4) {
        __m256i r[4];
        for (ptrdiff_t y = 0; y < 4; y++) {
            const uint32_t* const top = src + y * srcStride + half;
            r[y] = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(top))),
                                           _mm_loadu_si128(reinterpret_cast<const __m128i*>(top + 4 * srcStride)), 1);
        }
        const __m256i a = _mm256_unpacklo_epi32(r[0], r[1]), b = _mm256_unpacklo_epi32(r[2], r[3]);
        const __m256i c = _mm256_unpackhi_epi32(r[0], r[1]), d = _mm256_unpackhi_epi32(r[2], r[3]);
        uint32_t* const out = dst + half * dstStride;
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out), _mm256_unpacklo_epi64(a, b));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + dstStride), _mm256_unpackhi_epi64(a, b));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + 2 * dstStride), _mm256_unpacklo_epi64(c, d));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + 3 * dstStride), _mm256_unpackhi_epi64(c, d));
    }
}

template <bool kOpaque>
RGUI_AVX2 void BlendRowsAvx2(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h,
                             uint32_t color) {
    const __m256i zero = _mm256_setzero_si256();
    const __m128i c128 = ColorWords(color);
    const __m256i c = _mm256_broadcastsi128_si256(c128);
    // Coverage bytes c0..c7 (in every quadword) to words, each on its pixel's four channels, in
    // the order the pixels unpack within the lanes: lo = c0 c1 | c4 c5, hi = c2 c3 | c6 c7.
    const __m256i spreadLo = _mm256_setr_epi8(0, -128, 0, -128, 0, -128, 0, -128, 1, -128, 1, -128, 1, -128, 1, -128,
                                              4, -128, 4, -128, 4, -128, 4, -128, 5, -128, 5, -128, 5, -128, 5, -128);
    const __m256i spreadHi = _mm256_setr_epi8(2, -128, 2, -128, 2, -128, 2, -128, 3, -128, 3, -128, 3, -128, 3, -128,
                                              6, -128, 6, -128, 6, -128, 6, -128, 7, -128, 7, -128, 7, -128, 7, -128);
    for (size_t r = 0; r < h; r++) {
        uint32_t* d = dst + r * dstStride;
        const uint8_t* m = mask + r * maskStride;
        size_t i = 0;
        for (; i + 8 <= w; i += 8) {
            int64_t c8;
            std::memcpy(&c8, m + i, 8);
            const __m256i cov = _mm256_set1_epi64x(c8);
            const __m256i px = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(d + i));
            const __m256i lo = BlendWords<kOpaque>(_mm256_unpacklo_epi8(px, zero), _mm256_shuffle_epi8(cov, spreadLo), c);
            const __m256i hi = BlendWords<kOpaque>(_mm256_unpackhi_epi8(px, zero), _mm256_shuffle_epi8(cov, spreadHi), c);
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(d + i), _mm256_packus_epi16(lo, hi));
        }
        BlendRow<kOpaque>(d + i, m + i, w - i, c128);
    }
}

} // namespace

extern "C" {

void rgui_transpose_pixels_sse2(const uint32_t* src, ptrdiff_t srcStride, uint32_t* dst, ptrdiff_t dstStride, size_t w,
                                size_t h) {
    const ptrdiff_t wide = static_cast<ptrdiff_t>(w & ~size_t(3)), high = static_cast<ptrdiff_t>(h & ~size_t(3));
    for (ptrdiff_t y = 0; y < high; y += 4) {
        for (ptrdiff_t x = 0; x < wide; x += 4) TransposeFour(src + y * srcStride + x, srcStride, dst + x * dstStride + y, dstStride);
    }
    rgui_transpose_pixels_scalar(src + wide, srcStride, dst + wide * dstStride, dstStride, w & 3, h & ~size_t(3));
    rgui_transpose_pixels_scalar(src + high * srcStride, srcStride, dst + high, dstStride, w, h & 3);
}

RGUI_AVX2 void rgui_transpose_pixels_avx2(const uint32_t* src, ptrdiff_t srcStride, uint32_t* dst, ptrdiff_t dstStride,
                                          size_t w, size_t h) {
    const ptrdiff_t wide = static_cast<ptrdiff_t>(w & ~size_t(7)), high = static_cast<ptrdiff_t>(h & ~size_t(7));
    for (ptrdiff_t y = 0; y < high; y += 8) {
        for (ptrdiff_t x = 0; x < wide; x += 8) TransposeEight(src + y * srcStride + x, srcStride, dst + x * dstStride + y, dstStride);
    }
    rgui_transpose_pixels_sse2(src + wide, srcStride, dst + wide * dstStride, dstStride, w & 7, h & ~size_t(7));
    rgui_transpose_pixels_sse2(src + high * srcStride, srcStride, dst + high, dstStride, w, h & 7);
}

void rgui_reverse_pixels_sse2(uint32_t* dst, const uint32_t* src, size_t n) {
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i px = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + n - 4 - i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), _mm_shuffle_epi32(px, 0x1B));
    }
    rgui_reverse_pixels_scalar(dst + i, src, n - i);
}

RGUI_AVX2 void rgui_reverse_pixels_avx2(uint32_t* dst, const uint32_t* src, size_t n) {
    const __m256i backwards = _mm256_setr_epi32(7, 6, 5, 4, 3, 2, 1, 0);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i px = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + n - 8 - i));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_permutevar8x32_epi32(px, backwards));
    }
    rgui_reverse_pixels_sse2(dst + i, src, n - i);
}

void rgui_blend_mask_sse2(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h,
                          uint32_t color) {
    (color >> 24 == 255 ? BlendRows<true> : BlendRows<false>)(dst, dstStride, mask, maskStride, w, h, color);
}

void rgui_blend_mask_avx2(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h,
                          uint32_t color) {
    (color >> 24 == 255 ? BlendRowsAvx2<true> : BlendRowsAvx2<false>)(dst, dstStride, mask, maskStride, w, h, color);
}

void rgui_blend_solid_sse2(uint32_t* dst, const uint8_t* coverage, size_t n, uint32_t color) {
    const __m128i c = ColorWords(color);
    if (color >> 24 == 255) {
        BlendRow<true>(dst, coverage, n, c);
    } else {
        BlendRow<false>(dst, coverage, n, c);
    }
}

void rgui_blend_solid_avx2(uint32_t* dst, const uint8_t* coverage, size_t n, uint32_t color) {
    if (n < 8) return rgui_blend_solid_sse2(dst, coverage, n, color);
    rgui_blend_mask_avx2(dst, 0, coverage, 0, n, 1, color);
}

// s + mul255(d, 255 - sa) = (257 (d (255 - sa) + 255 s + 128)) >> 16 while s <= sa, which keeps the sum
// under 65,536: the colour is one constant with the rounding.
void rgui_blend_over_sse2(uint32_t* dst, size_t n, uint32_t color) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i keep = _mm_set1_epi16(static_cast<short>(255 - (color >> 24)));
    const __m128i s = _mm_add_epi16(_mm_mullo_epi16(ColorWords(color), _mm_set1_epi16(255)), _mm_set1_epi16(128));
    const auto blend = [&](__m128i words) {
        return _mm_mulhi_epu16(_mm_add_epi16(_mm_mullo_epi16(words, keep), s), _mm_set1_epi16(257));
    };
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i px = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i),
                         _mm_packus_epi16(blend(_mm_unpacklo_epi8(px, zero)), blend(_mm_unpackhi_epi8(px, zero))));
    }
    for (; i < n; i++) {
        const __m128i px = _mm_unpacklo_epi8(_mm_cvtsi32_si128(static_cast<int>(dst[i])), zero);
        dst[i] = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(blend(px), zero)));
    }
}

RGUI_AVX2 void rgui_blend_over_avx2(uint32_t* dst, size_t n, uint32_t color) {
    const __m256i zero = _mm256_setzero_si256(), up = _mm256_set1_epi16(257);
    const __m256i keep = _mm256_set1_epi16(static_cast<short>(255 - (color >> 24)));
    const __m256i words = _mm256_broadcastsi128_si256(ColorWords(color));
    const __m256i s = _mm256_add_epi16(_mm256_mullo_epi16(words, _mm256_set1_epi16(255)), _mm256_set1_epi16(128));
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i px = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(dst + i));
        const __m256i lo = _mm256_add_epi16(_mm256_mullo_epi16(_mm256_unpacklo_epi8(px, zero), keep), s);
        const __m256i hi = _mm256_add_epi16(_mm256_mullo_epi16(_mm256_unpackhi_epi8(px, zero), keep), s);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i),
                            _mm256_packus_epi16(_mm256_mulhi_epu16(lo, up), _mm256_mulhi_epu16(hi, up)));
    }
    rgui_blend_over_sse2(dst + i, n - i, color);
}

// blend_span under full coverage: s + mul255(d, 255 - sa), kept to its low byte.
void rgui_span_over_sse2(uint32_t* dst, const uint32_t* src, size_t n) {
    const __m128i zero = _mm_setzero_si128(), ones = _mm_set1_epi32(-1);
    const auto blend = [&](__m128i s, __m128i d) {
        const __m128i k = _mm_xor_si128(s, ones);
        const auto keep = [](__m128i w) { return _mm_shufflehi_epi16(_mm_shufflelo_epi16(w, 0xFF), 0xFF); };
        const __m128i lo = Mul255Words(_mm_unpacklo_epi8(d, zero), keep(_mm_unpacklo_epi8(k, zero)));
        const __m128i hi = Mul255Words(_mm_unpackhi_epi8(d, zero), keep(_mm_unpackhi_epi8(k, zero)));
        return _mm_add_epi8(s, _mm_packus_epi16(lo, hi));
    };
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i s = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        const __m128i d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), blend(s, d));
    }
    for (; i < n; i++) {
        const __m128i s = _mm_cvtsi32_si128(static_cast<int>(src[i]));
        const __m128i d = _mm_cvtsi32_si128(static_cast<int>(dst[i]));
        dst[i] = static_cast<uint32_t>(_mm_cvtsi128_si32(blend(s, d)));
    }
}

RGUI_AVX2 void rgui_span_over_avx2(uint32_t* dst, const uint32_t* src, size_t n) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i alphaLo =
        _mm256_broadcastsi128_si256(_mm_setr_epi8(3, -1, 3, -1, 3, -1, 3, -1, 7, -1, 7, -1, 7, -1, 7, -1));
    const __m256i alphaHi =
        _mm256_broadcastsi128_si256(_mm_setr_epi8(11, -1, 11, -1, 11, -1, 11, -1, 15, -1, 15, -1, 15, -1, 15, -1));
    const __m256i full = _mm256_set1_epi16(255);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i s = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i));
        const __m256i d = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(dst + i));
        const __m256i keepLo = _mm256_xor_si256(_mm256_shuffle_epi8(s, alphaLo), full);
        const __m256i keepHi = _mm256_xor_si256(_mm256_shuffle_epi8(s, alphaHi), full);
        const __m256i kept = _mm256_packus_epi16(Mul255Words(_mm256_unpacklo_epi8(d, zero), keepLo),
                                                 Mul255Words(_mm256_unpackhi_epi8(d, zero), keepHi));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_add_epi8(s, kept));
    }
    rgui_span_over_sse2(dst + i, src + i, n - i);
}

void rgui_mul_row_sse2(uint8_t* out, const uint8_t* a, const uint8_t* b, size_t n) {
    size_t i = 0;
    for (; i + 16 <= n; i += 16) Store(out + i, Mul255Bytes(Load(a + i), Load(b + i)));
    if (n - i >= 8) {
        StoreHalf(out + i, Mul255Eight(LoadHalf(a + i), LoadHalf(b + i)));
        i += 8;
    }
    rgui_mul_row_scalar(out + i, a + i, b + i, n - i);
}

RGUI_AVX2 void rgui_mul_row_avx2(uint8_t* out, const uint8_t* a, const uint8_t* b, size_t n) {
    size_t i = 0;
    for (; i + 32 <= n; i += 32) Store256(out + i, Mul255Bytes(Load256(a + i), Load256(b + i)));
    rgui_mul_row_sse2(out + i, a + i, b + i, n - i);
}

void rgui_mul_row_by_sse2(uint8_t* out, const uint8_t* a, uint8_t k, size_t n) {
    const __m128i by = _mm_set1_epi8(static_cast<char>(k));
    size_t i = 0;
    for (; i + 16 <= n; i += 16) Store(out + i, Mul255Bytes(Load(a + i), by));
    if (n - i >= 8) {
        StoreHalf(out + i, Mul255Eight(LoadHalf(a + i), by));
        i += 8;
    }
    rgui_mul_row_by_scalar(out + i, a + i, k, n - i);
}

RGUI_AVX2 void rgui_mul_row_by_avx2(uint8_t* out, const uint8_t* a, uint8_t k, size_t n) {
    const __m256i by = _mm256_set1_epi8(static_cast<char>(k));
    size_t i = 0;
    for (; i + 32 <= n; i += 32) Store256(out + i, Mul255Bytes(Load256(a + i), by));
    rgui_mul_row_by_sse2(out + i, a + i, k, n - i);
}

void rgui_mul_row_by_alpha_sse2(uint8_t* out, const uint8_t* a, const uint32_t* p, size_t n) {
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m128i alphas = _mm_packs_epi32(_mm_srli_epi32(Load(p + i), 24), _mm_srli_epi32(Load(p + i + 4), 24));
        const __m128i words = _mm_unpacklo_epi8(LoadHalf(a + i), _mm_setzero_si128());
        const __m128i scaled = Mul255Words(words, alphas);
        StoreHalf(out + i, _mm_packus_epi16(scaled, scaled));
    }
    rgui_mul_row_by_alpha_scalar(out + i, a + i, p + i, n - i);
}

RGUI_AVX2 void rgui_mul_row_by_alpha_avx2(uint8_t* out, const uint8_t* a, const uint32_t* p, size_t n) {
    // The alphas come out of the packs by fours of each lane.
    const __m256i order = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        const __m256i a0 = _mm256_srli_epi32(Load256(p + i), 24), a1 = _mm256_srli_epi32(Load256(p + i + 8), 24);
        const __m256i a2 = _mm256_srli_epi32(Load256(p + i + 16), 24), a3 = _mm256_srli_epi32(Load256(p + i + 24), 24);
        const __m256i packed = _mm256_packus_epi16(_mm256_packs_epi32(a0, a1), _mm256_packs_epi32(a2, a3));
        const __m256i alphas = _mm256_permutevar8x32_epi32(packed, order);
        Store256(out + i, Mul255Bytes(Load256(a + i), alphas));
    }
    rgui_mul_row_by_alpha_sse2(out + i, a + i, p + i, n - i);
}

void rgui_bilinear_row_sse2(const uint32_t* rowA, const uint32_t* rowB, uint32_t wy1, const int32_t* xs,
                            const uint32_t* ws, size_t n, uint32_t* dst) {
    const __m128i y1 = _mm_set1_epi16(static_cast<short>(wy1));
    const __m128i y0 = _mm_set1_epi16(static_cast<short>(256 - wy1));
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i w = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ws + i));
        __m128i r0, r1, r2, r3;
        BlendTwo(_mm_unpacklo_epi64(LoadPair(rowA + xs[i]), LoadPair(rowA + xs[i + 1])),
                 _mm_unpacklo_epi64(LoadPair(rowB + xs[i]), LoadPair(rowB + xs[i + 1])), y0, y1,
                 _mm_shuffle_epi32(w, 0x00), _mm_shuffle_epi32(w, 0x55), r0, r1);
        BlendTwo(_mm_unpacklo_epi64(LoadPair(rowA + xs[i + 2]), LoadPair(rowA + xs[i + 3])),
                 _mm_unpacklo_epi64(LoadPair(rowB + xs[i + 2]), LoadPair(rowB + xs[i + 3])), y0, y1,
                 _mm_shuffle_epi32(w, 0xAA), _mm_shuffle_epi32(w, 0xFF), r2, r3);
        const __m128i out = _mm_packus_epi16(_mm_packs_epi32(r0, r1), _mm_packs_epi32(r2, r3));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), out);
    }
    for (; i < n; i++) dst[i] = BlendOne(rowA, rowB, xs[i], ws[i], y0, y1);
}

RGUI_AVX2 void rgui_bilinear_row_avx2(const uint32_t* rowA, const uint32_t* rowB, uint32_t wy1, const int32_t* xs,
                                      const uint32_t* ws, size_t n, uint32_t* dst) {
    const __m256i y1 = _mm256_set1_epi16(static_cast<short>(wy1));
    const __m256i y0 = _mm256_set1_epi16(static_cast<short>(256 - wy1));
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i lo = BlendFour(rowA, rowB, xs + i, ws + i, y0, y1);      // pixels 0 1 | 2 3
        const __m256i hi = BlendFour(rowA, rowB, xs + i + 4, ws + i + 4, y0, y1);  // pixels 4 5 | 6 7
        // Bytes 0 1 4 5 | 2 3 6 7, put in order by 64-bit quarters.
        const __m256i out = _mm256_permute4x64_epi64(_mm256_packus_epi16(lo, hi), 0xD8);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), out);
    }
    const __m128i y1s = _mm256_castsi256_si128(y1);
    const __m128i y0s = _mm256_castsi256_si128(y0);
    for (; i < n; i++) dst[i] = BlendOne(rowA, rowB, xs[i], ws[i], y0s, y1s);
}

} // extern "C"
