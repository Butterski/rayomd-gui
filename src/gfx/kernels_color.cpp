// SPDX-License-Identifier: Apache-2.0
// Rows of image samples as pixels (definitions in kernels.h): SSE2, and AVX2 compiled for its
// functions alone.
#include "gfx/kernels.h"
#include "gfx/simd.h"

#include "gfx/simd.h"

#include <cstring>

namespace {

using rgui::gfx::InkCurve;
using rgui::gfx::kInkCurves;

// cmyk_to_bgra of a register of inks: what the three channels share of a pixel (kernels.h).
struct Inks {
    __m128i y1, m1, my, c1, cy, cm, cmy;
    __m128i keep, dark;
};

inline __m128i Word(int v) { return _mm_set1_epi16(static_cast<short>(v)); }

inline __m128i Channel(const Inks& ink, const InkCurve& curve) {
    __m128i v = _mm_add_epi16(Word(curve.paper), _mm_mulhi_epi16(ink.y1, Word(curve.y)));
    v = _mm_add_epi16(v, _mm_mulhi_epi16(ink.m1, Word(curve.m)));
    v = _mm_add_epi16(v, _mm_mulhi_epi16(ink.my, Word(curve.my)));
    v = _mm_add_epi16(v, _mm_mulhi_epi16(ink.c1, Word(curve.c)));
    v = _mm_add_epi16(v, _mm_mulhi_epi16(ink.cy, Word(curve.cy)));
    v = _mm_add_epi16(v, _mm_mulhi_epi16(ink.cm, Word(curve.cm)));
    v = _mm_add_epi16(v, _mm_mulhi_epi16(ink.cmy, Word(curve.cmy)));
    const __m128i lit = _mm_mulhi_epu16(_mm_slli_epi16(v, 2), ink.keep);
    return _mm_add_epi16(_mm_add_epi16(lit, _mm_mulhi_epu16(ink.dark, Word(curve.black))), Word(118));
}

// Eight pixels.
inline void ConvertInks(const uint8_t* src, uint32_t* dst) {
    const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
    const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 16));
    const __m128i a1 = _mm_unpacklo_epi8(a, b), b1 = _mm_unpackhi_epi8(a, b);
    const __m128i a2 = _mm_unpacklo_epi8(a1, b1), b2 = _mm_unpackhi_epi8(a1, b1);
    const __m128i cm8 = _mm_unpacklo_epi8(a2, b2), yk8 = _mm_unpackhi_epi8(a2, b2);
    // A byte beside itself is 257 times it.
    const __m128i c = _mm_unpacklo_epi8(cm8, cm8), m = _mm_unpackhi_epi8(cm8, cm8);
    const __m128i y = _mm_unpacklo_epi8(yk8, yk8), k = _mm_unpackhi_epi8(yk8, yk8), ones = Word(-1);
    Inks ink;
    ink.y1 = _mm_srli_epi16(y, 1);
    ink.m1 = _mm_srli_epi16(m, 1);
    ink.c1 = _mm_srli_epi16(c, 1);
    ink.my = _mm_mulhi_epu16(m, ink.y1);
    ink.cy = _mm_mulhi_epu16(c, ink.y1);
    ink.cm = _mm_mulhi_epu16(c, ink.m1);
    ink.cmy = _mm_mulhi_epu16(m, ink.cy);
    ink.keep = _mm_xor_si128(_mm_mulhi_epu16(k, Word(58982)), ones);
    const __m128i light = _mm_mulhi_epu16(_mm_xor_si128(c, ones), _mm_xor_si128(m, ones));
    ink.dark = _mm_mulhi_epu16(_mm_mulhi_epu16(light, _mm_xor_si128(y, ones)), k);
    const __m128i high = Word(0xFF00);
    const __m128i red = _mm_or_si128(_mm_srli_epi16(Channel(ink, kInkCurves[0]), 8), high);
    const __m128i green = _mm_and_si128(Channel(ink, kInkCurves[1]), high);
    const __m128i rest = _mm_or_si128(green, _mm_srli_epi16(Channel(ink, kInkCurves[2]), 8));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_unpacklo_epi16(rest, red));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 4), _mm_unpackhi_epi16(rest, red));
}

struct Inks256 {
    __m256i y1, m1, my, c1, cy, cm, cmy;
    __m256i keep, dark;
};

RGUI_AVX2 inline __m256i Word256(int v) { return _mm256_set1_epi16(static_cast<short>(v)); }

RGUI_AVX2 inline __m256i Channel(const Inks256& ink, const InkCurve& curve) {
    __m256i v = _mm256_add_epi16(Word256(curve.paper), _mm256_mulhi_epi16(ink.y1, Word256(curve.y)));
    v = _mm256_add_epi16(v, _mm256_mulhi_epi16(ink.m1, Word256(curve.m)));
    v = _mm256_add_epi16(v, _mm256_mulhi_epi16(ink.my, Word256(curve.my)));
    v = _mm256_add_epi16(v, _mm256_mulhi_epi16(ink.c1, Word256(curve.c)));
    v = _mm256_add_epi16(v, _mm256_mulhi_epi16(ink.cy, Word256(curve.cy)));
    v = _mm256_add_epi16(v, _mm256_mulhi_epi16(ink.cm, Word256(curve.cm)));
    v = _mm256_add_epi16(v, _mm256_mulhi_epi16(ink.cmy, Word256(curve.cmy)));
    const __m256i lit = _mm256_mulhi_epu16(_mm256_slli_epi16(v, 2), ink.keep);
    return _mm256_add_epi16(_mm256_add_epi16(lit, _mm256_mulhi_epu16(ink.dark, Word256(curve.black))), Word256(118));
}

// Sixteen pixels: of each lane the four of `a`'s and the four of `b`'s, which the last step parts again.
RGUI_AVX2 inline void ConvertInks256(const uint8_t* src, uint32_t* dst) {
    const __m256i a = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src));
    const __m256i b = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + 32));
    const __m256i a1 = _mm256_unpacklo_epi8(a, b), b1 = _mm256_unpackhi_epi8(a, b);
    const __m256i a2 = _mm256_unpacklo_epi8(a1, b1), b2 = _mm256_unpackhi_epi8(a1, b1);
    const __m256i cm8 = _mm256_unpacklo_epi8(a2, b2), yk8 = _mm256_unpackhi_epi8(a2, b2);
    const __m256i c = _mm256_unpacklo_epi8(cm8, cm8), m = _mm256_unpackhi_epi8(cm8, cm8);
    const __m256i y = _mm256_unpacklo_epi8(yk8, yk8), k = _mm256_unpackhi_epi8(yk8, yk8), ones = Word256(-1);
    Inks256 ink;
    ink.y1 = _mm256_srli_epi16(y, 1);
    ink.m1 = _mm256_srli_epi16(m, 1);
    ink.c1 = _mm256_srli_epi16(c, 1);
    ink.my = _mm256_mulhi_epu16(m, ink.y1);
    ink.cy = _mm256_mulhi_epu16(c, ink.y1);
    ink.cm = _mm256_mulhi_epu16(c, ink.m1);
    ink.cmy = _mm256_mulhi_epu16(m, ink.cy);
    ink.keep = _mm256_xor_si256(_mm256_mulhi_epu16(k, Word256(58982)), ones);
    const __m256i light = _mm256_mulhi_epu16(_mm256_xor_si256(c, ones), _mm256_xor_si256(m, ones));
    ink.dark = _mm256_mulhi_epu16(_mm256_mulhi_epu16(light, _mm256_xor_si256(y, ones)), k);
    const __m256i high = Word256(0xFF00);
    const __m256i red = _mm256_or_si256(_mm256_srli_epi16(Channel(ink, kInkCurves[0]), 8), high);
    const __m256i green = _mm256_and_si256(Channel(ink, kInkCurves[1]), high);
    const __m256i rest = _mm256_or_si256(green, _mm256_srli_epi16(Channel(ink, kInkCurves[2]), 8));
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst), _mm256_unpacklo_epi16(rest, red));
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + 8), _mm256_unpackhi_epi16(rest, red));
}

} // namespace

extern "C" {

void rgui_rgb_to_bgra_sse2(const uint8_t* src, uint32_t* dst, size_t n) {
    const __m128i low = _mm_set1_epi32(0xFF), middle = _mm_set1_epi32(0xFF00);
    const __m128i opaque = _mm_set1_epi32(static_cast<int>(0xFF000000u));
    size_t i = 0;
    // Four pixels are 12 bytes, a load 16.
    for (; i + 6 <= n; i += 4) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 3 * i));
        const __m128i p = _mm_unpacklo_epi64(_mm_unpacklo_epi32(v, _mm_srli_si128(v, 3)),
                                             _mm_unpacklo_epi32(_mm_srli_si128(v, 6), _mm_srli_si128(v, 9)));
        const __m128i red = _mm_slli_epi32(_mm_and_si128(p, low), 16), blue = _mm_and_si128(_mm_srli_epi32(p, 16), low);
        const __m128i out = _mm_or_si128(_mm_or_si128(red, blue), _mm_or_si128(_mm_and_si128(p, middle), opaque));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), out);
    }
    rgui_rgb_to_bgra_scalar(src + 3 * i, dst + i, n - i);
}

RGUI_AVX2 void rgui_rgb_to_bgra_avx2(const uint8_t* src, uint32_t* dst, size_t n) {
    const __m256i order = _mm256_broadcastsi128_si256(_mm_setr_epi8(2, 1, 0, -1, 5, 4, 3, -1, 8, 7, 6, -1, 11, 10, 9, -1));
    const __m256i opaque = _mm256_set1_epi32(static_cast<int>(0xFF000000u));
    size_t i = 0;
    for (; i + 10 <= n; i += 8) {
        const __m128i lo = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 3 * i));
        const __m128i hi = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 3 * i + 12));
        const __m256i v = _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_or_si256(_mm256_shuffle_epi8(v, order), opaque));
    }
    rgui_rgb_to_bgra_sse2(src + 3 * i, dst + i, n - i);
}

void rgui_cmyk_to_bgra_sse2(const uint8_t* src, uint32_t* dst, size_t n) {
    size_t i = 0;
    for (; i + 8 <= n; i += 8) ConvertInks(src + 4 * i, dst + i);
    if (i == n) return;
    uint8_t last[32] = {};
    uint32_t out[8];
    std::memcpy(last, src + 4 * i, 4 * (n - i));
    ConvertInks(last, out);
    std::memcpy(dst + i, out, (n - i) * sizeof(uint32_t));
}

RGUI_AVX2 void rgui_cmyk_to_bgra_avx2(const uint8_t* src, uint32_t* dst, size_t n) {
    size_t i = 0;
    for (; i + 16 <= n; i += 16) ConvertInks256(src + 4 * i, dst + i);
    rgui_cmyk_to_bgra_sse2(src + 4 * i, dst + i, n - i);
}

} // extern "C"
