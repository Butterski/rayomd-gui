// SPDX-License-Identifier: Apache-2.0
// What the files of kernels share: functions compiled for AVX2 in files that are not, unaligned loads and stores, and
// mul255 of words.
#pragma once

#include <immintrin.h>

#define RGUI_AVX2 __attribute__((target("avx2")))

namespace rgui::gfx {

inline __m128i Load(const void* p) { return _mm_loadu_si128(static_cast<const __m128i*>(p)); }
inline __m128i LoadHalf(const void* p) { return _mm_loadl_epi64(static_cast<const __m128i*>(p)); }
inline void Store(void* p, __m128i v) { _mm_storeu_si128(static_cast<__m128i*>(p), v); }
inline void StoreHalf(void* p, __m128i v) { _mm_storel_epi64(static_cast<__m128i*>(p), v); }
RGUI_AVX2 inline __m256i Load256(const void* p) { return _mm256_loadu_si256(static_cast<const __m256i*>(p)); }
RGUI_AVX2 inline void Store256(void* p, __m256i v) { _mm256_storeu_si256(static_cast<__m256i*>(p), v); }

// Mul255 (gfx/surface.h) of words up to 255: t = a b + 128 is at most 65,153, and 257 t >> 16 is t + (t >> 8) >> 8.
inline __m128i Mul255Words(__m128i a, __m128i b) {
    return _mm_mulhi_epu16(_mm_add_epi16(_mm_mullo_epi16(a, b), _mm_set1_epi16(128)), _mm_set1_epi16(257));
}
RGUI_AVX2 inline __m256i Mul255Words(__m256i a, __m256i b) {
    return _mm256_mulhi_epu16(_mm256_add_epi16(_mm256_mullo_epi16(a, b), _mm256_set1_epi16(128)),
                              _mm256_set1_epi16(257));
}

} // namespace rgui::gfx
