// SPDX-License-Identifier: Apache-2.0
// Rows of gradients (definitions in kernels.h): SSE2, and AVX2 compiled for its functions alone.
#include "gfx/kernels.h"

#include <immintrin.h>

#define RGUI_AVX2 __attribute__((target("avx2")))

namespace {

using rgui::gfx::CirclesRow;

// The indices x .. x + 3 as floats, and x .. x + 7.
inline __m128 From(int x) {
    return _mm_cvtepi32_ps(_mm_add_epi32(_mm_set1_epi32(x), _mm_setr_epi32(0, 1, 2, 3)));
}
RGUI_AVX2 inline __m256 From256(int x) {
    return _mm256_cvtepi32_ps(_mm256_add_epi32(_mm256_set1_epi32(x), _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7)));
}

inline __m128 Line(float from, float by, __m128 x) {
    return _mm_add_ps(_mm_set1_ps(from), _mm_mul_ps(_mm_set1_ps(by), x));
}
RGUI_AVX2 inline __m256 Line256(float from, float by, __m256 x) {
    return _mm256_add_ps(_mm256_set1_ps(from), _mm256_mul_ps(_mm256_set1_ps(by), x));
}

// The steps at four indexes.
inline void Load(uint32_t* dst, const uint32_t* steps, __m128i at) {
    const uint64_t low = static_cast<uint64_t>(_mm_cvtsi128_si64(at));
    const uint64_t high = static_cast<uint64_t>(_mm_cvtsi128_si64(_mm_unpackhi_epi64(at, at)));
    dst[0] = steps[static_cast<uint32_t>(low)];
    dst[1] = steps[low >> 32];
    dst[2] = steps[static_cast<uint32_t>(high)];
    dst[3] = steps[high >> 32];
}
// The steps at `v` cut to [0, last]. One by one: a gather takes twice as long.
inline void Look(uint32_t* dst, const uint32_t* steps, __m128 v, float last) {
    Load(dst, steps, _mm_cvttps_epi32(_mm_min_ps(_mm_max_ps(v, _mm_setzero_ps()), _mm_set1_ps(last))));
}
RGUI_AVX2 inline void Look256(uint32_t* dst, const uint32_t* steps, __m256 v, float last) {
    const __m256i at = _mm256_cvttps_epi32(_mm256_min_ps(_mm256_max_ps(v, _mm256_setzero_ps()), _mm256_set1_ps(last)));
    Load(dst, steps, _mm256_castsi256_si128(at));
    Load(dst + 4, steps, _mm256_extracti128_si256(at, 1));
}

inline __m128 Circles(const CirclesRow& row, __m128 x) {
    const __m128 u = Line(row.u, row.du, x), v = Line(row.v, row.dv, x);
    const __m128 root = _mm_sqrt_ps(_mm_add_ps(_mm_mul_ps(u, u), _mm_mul_ps(v, v)));
    return _mm_add_ps(Line(row.w, row.dw, x), _mm_mul_ps(_mm_set1_ps(row.sign), root));
}
RGUI_AVX2 inline __m256 Circles256(const CirclesRow& row, __m256 x) {
    const __m256 u = Line256(row.u, row.du, x), v = Line256(row.v, row.dv, x);
    const __m256 root = _mm256_sqrt_ps(_mm256_add_ps(_mm256_mul_ps(u, u), _mm256_mul_ps(v, v)));
    return _mm256_add_ps(Line256(row.w, row.dw, x), _mm256_mul_ps(_mm256_set1_ps(row.sign), root));
}

// The channels of pixel i as dwords, `from` and `by` with an opaque fourth; and those of i and i + 4, which
// the packs leave in their lanes.
inline __m128i Channels(__m128 from, __m128 by, size_t i) {
    const __m128 v = _mm_add_ps(from, _mm_mul_ps(by, _mm_set1_ps(static_cast<float>(i))));
    return _mm_cvttps_epi32(_mm_min_ps(_mm_max_ps(v, _mm_setzero_ps()), _mm_set1_ps(255)));
}
RGUI_AVX2 inline __m256i Channels256(__m256 from, __m256 by, size_t i) {
    const __m128 first = _mm_set1_ps(static_cast<float>(i)), second = _mm_set1_ps(static_cast<float>(i + 4));
    const __m256 v = _mm256_add_ps(from, _mm256_mul_ps(by, _mm256_set_m128(second, first)));
    return _mm256_cvttps_epi32(_mm256_min_ps(_mm256_max_ps(v, _mm256_setzero_ps()), _mm256_set1_ps(255)));
}

} // namespace

extern "C" {

void rgui_shade_line_sse2(uint32_t* dst, const uint32_t* steps, float last, float from, float by, int x, size_t n) {
    size_t i = 0;
    for (; i + 4 <= n; i += 4) Look(dst + i, steps, Line(from, by, From(x + static_cast<int>(i))), last);
    rgui_shade_line_scalar(dst + i, steps, last, from, by, x + static_cast<int>(i), n - i);
}

void rgui_shade_circles_sse2(uint32_t* dst, const uint32_t* steps, float last, const CirclesRow* row, int x, size_t n) {
    size_t i = 0;
    for (; i + 4 <= n; i += 4) Look(dst + i, steps, Circles(*row, From(x + static_cast<int>(i))), last);
    rgui_shade_circles_scalar(dst + i, steps, last, row, x + static_cast<int>(i), n - i);
}

RGUI_AVX2 void rgui_shade_circles_avx2(uint32_t* dst, const uint32_t* steps, float last, const CirclesRow* row, int x,
                                       size_t n) {
    size_t i = 0;
    for (; i + 8 <= n; i += 8) Look256(dst + i, steps, Circles256(*row, From256(x + static_cast<int>(i))), last);
    rgui_shade_circles_sse2(dst + i, steps, last, row, x + static_cast<int>(i), n - i);
}

void rgui_shade_channels_sse2(uint32_t* dst, const float* from, const float* by, size_t n) {
    const __m128 f = _mm_setr_ps(from[0], from[1], from[2], 255), b = _mm_setr_ps(by[0], by[1], by[2], 0);
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i lo = _mm_packs_epi32(Channels(f, b, i), Channels(f, b, i + 1));
        const __m128i hi = _mm_packs_epi32(Channels(f, b, i + 2), Channels(f, b, i + 3));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), _mm_packus_epi16(lo, hi));
    }
    for (; i < n; i++) {
        const __m128i words = _mm_packs_epi32(Channels(f, b, i), _mm_setzero_si128());
        dst[i] = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(words, words)));
    }
}

RGUI_AVX2 void rgui_shade_channels_avx2(uint32_t* dst, const float* from, const float* by, size_t n) {
    if (n < 8) return rgui_shade_channels_sse2(dst, from, by, n);
    const __m256 f = _mm256_setr_ps(from[0], from[1], from[2], 255, from[0], from[1], from[2], 255);
    const __m256 b = _mm256_setr_ps(by[0], by[1], by[2], 0, by[0], by[1], by[2], 0);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i lo = _mm256_packs_epi32(Channels256(f, b, i), Channels256(f, b, i + 1));
        const __m256i hi = _mm256_packs_epi32(Channels256(f, b, i + 2), Channels256(f, b, i + 3));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_packus_epi16(lo, hi));
    }
    for (; i < n; i++) {
        const __m128i words = _mm_packs_epi32(_mm256_castsi256_si128(Channels256(f, b, i)), _mm_setzero_si128());
        dst[i] = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(words, words)));
    }
}

} // extern "C"
