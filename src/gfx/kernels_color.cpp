// SPDX-License-Identifier: Apache-2.0
// Rows of image samples as pixels (definitions in kernels.h): SSE2, and AVX2 compiled for its
// functions alone.
#include "gfx/kernels.h"

#include <cstring>

#include <immintrin.h>

#define RGUI_AVX2 __attribute__((target("avx2")))

namespace {

using rgui::gfx::kBlack;
using rgui::gfx::kInk;

inline __m128i Word(uint16_t v) { return _mm_set1_epi16(static_cast<short>(v)); }

// a - (a t >> 16) + (b t >> 16)
inline __m128i Mix(__m128i a, __m128i b, __m128i t) {
    return _mm_add_epi16(_mm_sub_epi16(a, _mm_mulhi_epu16(a, t)), _mm_mulhi_epu16(b, t));
}

// Eight pixels of inks: each 257 times, so that full ink is 65,535.
struct Inks {
    __m128i c, m, y, k, paper;
};

inline __m128i Channel(const Inks& inks, int channel) {
    const uint16_t* ink = kInk[channel];
    const __m128i paper = Mix(Word(ink[0]), Word(ink[1]), inks.y), magenta = Mix(Word(ink[2]), Word(ink[3]), inks.y);
    const __m128i cyan = Mix(Word(ink[4]), Word(ink[5]), inks.y), blue = Mix(Word(ink[6]), Word(ink[7]), inks.y);
    const __m128i plain = Mix(Mix(paper, magenta, inks.m), Mix(cyan, blue, inks.m), inks.c);
    const __m128i black = _mm_add_epi16(_mm_mulhi_epu16(plain, Word(6554)), _mm_mulhi_epu16(inks.paper, Word(kBlack[channel])));
    return _mm_srli_epi16(_mm_add_epi16(Mix(plain, black, inks.k), Word(64)), 7);
}

inline void CmykEight(const uint8_t* src, uint32_t* dst) {
    const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
    const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 16));
    const __m128i byte = _mm_set1_epi32(0xFF);
    const auto ink = [&](int shift) {
        const __m128i count = _mm_cvtsi32_si128(shift);
        const __m128i v = _mm_packs_epi32(_mm_and_si128(_mm_srl_epi32(a, count), byte), _mm_and_si128(_mm_srl_epi32(b, count), byte));
        return _mm_or_si128(v, _mm_slli_epi16(v, 8));
    };
    Inks inks{ink(0), ink(8), ink(16), ink(24), {}};
    const __m128i ones = _mm_set1_epi16(-1);
    inks.paper = _mm_mulhi_epu16(_mm_mulhi_epu16(_mm_xor_si128(inks.c, ones), _mm_xor_si128(inks.m, ones)), _mm_xor_si128(inks.y, ones));
    const __m128i red = _mm_or_si128(Channel(inks, 0), Word(0xFF00));
    const __m128i rest = _mm_or_si128(Channel(inks, 2), _mm_slli_epi16(Channel(inks, 1), 8));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_unpacklo_epi16(rest, red));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 4), _mm_unpackhi_epi16(rest, red));
}

RGUI_AVX2 inline __m256i Word256(uint16_t v) { return _mm256_set1_epi16(static_cast<short>(v)); }

RGUI_AVX2 inline __m256i Mix(__m256i a, __m256i b, __m256i t) {
    return _mm256_add_epi16(_mm256_sub_epi16(a, _mm256_mulhi_epu16(a, t)), _mm256_mulhi_epu16(b, t));
}

struct Inks256 {
    __m256i c, m, y, k, paper;
};

RGUI_AVX2 inline __m256i Channel(const Inks256& inks, int channel) {
    const uint16_t* ink = kInk[channel];
    const __m256i paper = Mix(Word256(ink[0]), Word256(ink[1]), inks.y), magenta = Mix(Word256(ink[2]), Word256(ink[3]), inks.y);
    const __m256i cyan = Mix(Word256(ink[4]), Word256(ink[5]), inks.y), blue = Mix(Word256(ink[6]), Word256(ink[7]), inks.y);
    const __m256i plain = Mix(Mix(paper, magenta, inks.m), Mix(cyan, blue, inks.m), inks.c);
    const __m256i black = _mm256_add_epi16(_mm256_mulhi_epu16(plain, Word256(6554)), _mm256_mulhi_epu16(inks.paper, Word256(kBlack[channel])));
    return _mm256_srli_epi16(_mm256_add_epi16(Mix(plain, black, inks.k), Word256(64)), 7);
}

RGUI_AVX2 inline __m256i Ink256(__m256i a, __m256i b, int shift) {
    const __m256i byte = _mm256_set1_epi32(0xFF);
    const __m128i count = _mm_cvtsi32_si128(shift);
    const __m256i v = _mm256_packs_epi32(_mm256_and_si256(_mm256_srl_epi32(a, count), byte), _mm256_and_si256(_mm256_srl_epi32(b, count), byte));
    return _mm256_or_si256(v, _mm256_slli_epi16(v, 8));
}

} // namespace

extern "C" {

void rgui_rgb_to_bgra_sse2(const uint8_t* src, uint32_t* dst, size_t n) {
    const __m128i low = _mm_set1_epi32(0xFF), middle = _mm_set1_epi32(0xFF00), opaque = _mm_set1_epi32(static_cast<int>(0xFF000000u));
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
    for (; i + 8 <= n; i += 8) CmykEight(src + 4 * i, dst + i);
    if (i == n) return;
    uint8_t last[32] = {};
    uint32_t out[8];
    std::memcpy(last, src + 4 * i, 4 * (n - i));
    CmykEight(last, out);
    std::memcpy(dst + i, out, (n - i) * sizeof(uint32_t));
}

RGUI_AVX2 void rgui_cmyk_to_bgra_avx2(const uint8_t* src, uint32_t* dst, size_t n) {
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m256i a = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + 4 * i));
        const __m256i b = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + 4 * i + 32));
        Inks256 inks{Ink256(a, b, 0), Ink256(a, b, 8), Ink256(a, b, 16), Ink256(a, b, 24), {}};
        const __m256i ones = _mm256_set1_epi16(-1);
        inks.paper = _mm256_mulhi_epu16(_mm256_mulhi_epu16(_mm256_xor_si256(inks.c, ones), _mm256_xor_si256(inks.m, ones)),
                                        _mm256_xor_si256(inks.y, ones));
        const __m256i red = _mm256_or_si256(Channel(inks, 0), Word256(0xFF00));
        const __m256i rest = _mm256_or_si256(Channel(inks, 2), _mm256_slli_epi16(Channel(inks, 1), 8));
        // Pixels 0 to 7 are the low halves of both lanes, as packs left them.
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_unpacklo_epi16(rest, red));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i + 8), _mm256_unpackhi_epi16(rest, red));
    }
    rgui_cmyk_to_bgra_sse2(src + 4 * i, dst + i, n - i);
}

} // extern "C"
