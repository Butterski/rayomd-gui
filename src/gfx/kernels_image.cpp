// SPDX-License-Identifier: Apache-2.0
// The kernels of image rows (definitions in kernels_image.h): the C++ references, SSE2, and AVX2
// compiled for its functions alone.
#include "gfx/kernels_image.h"

#include "gfx/simd.h"
#include "gfx/surface.h"

#include <algorithm>
#include <cstring>

namespace rgui::gfx {
namespace {

inline uint32_t BitAt(const uint8_t* bits, size_t i) {
    return bits[i >> 3] >> (7 - (i & 7)) & 1u;
}

inline uint32_t Load32(const void* p) {
    uint32_t v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

inline void Store32(void* p, __m128i v) {
    const int low = _mm_cvtsi128_si32(v);
    std::memcpy(p, &low, sizeof low);
}

// ---- bitsToPixels ----

void BitsToPixelsScalar(const uint8_t* bits, const uint32_t* colors, uint32_t* dst, size_t n) {
    for (size_t i = 0; i < n; i++) dst[i] = colors[BitAt(bits, i)];
}

void BitsToPixelsSse2(const uint8_t* bits, const uint32_t* colors, uint32_t* dst, size_t n) {
    const __m128i clear = _mm_set1_epi32(static_cast<int>(colors[0])),
                  change = _mm_set1_epi32(static_cast<int>(colors[0] ^ colors[1]));
    const __m128i high = _mm_setr_epi32(0x80, 0x40, 0x20, 0x10), low = _mm_setr_epi32(8, 4, 2, 1);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m128i byte = _mm_set1_epi32(bits[i >> 3]);
        const __m128i a = _mm_cmpeq_epi32(_mm_and_si128(byte, high), high),
                      b = _mm_cmpeq_epi32(_mm_and_si128(byte, low), low);
        Store(dst + i, _mm_xor_si128(clear, _mm_and_si128(a, change)));
        Store(dst + i + 4, _mm_xor_si128(clear, _mm_and_si128(b, change)));
    }
    BitsToPixelsScalar(bits + (i >> 3), colors, dst + i, n - i);
}

RGUI_AVX2 void BitsToPixelsAvx2(const uint8_t* bits, const uint32_t* colors, uint32_t* dst, size_t n) {
    const __m256i clear = _mm256_set1_epi32(static_cast<int>(colors[0])),
                  change = _mm256_set1_epi32(static_cast<int>(colors[0] ^ colors[1]));
    const __m256i place = _mm256_setr_epi32(0x80, 0x40, 0x20, 0x10, 8, 4, 2, 1);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i set = _mm256_cmpeq_epi32(_mm256_and_si256(_mm256_set1_epi32(bits[i >> 3]), place), place);
        Store256(dst + i, _mm256_xor_si256(clear, _mm256_and_si256(set, change)));
    }
    BitsToPixelsScalar(bits + (i >> 3), colors, dst + i, n - i);
}

// ---- countBits ----

void CountBitsScalar(const uint8_t* bits, uint16_t* counts, size_t n, int shift) {
    for (size_t i = 0; i < n; i++) counts[i >> shift] = static_cast<uint16_t>(counts[i >> shift] + BitAt(bits, i));
}

// The set bits of each pair, each four and each eight of `v`.
inline __m128i CountPairs(__m128i v) {
    return _mm_sub_epi8(v, _mm_and_si128(_mm_srli_epi16(v, 1), _mm_set1_epi8(0x55)));
}
inline __m128i CountFours(__m128i v) {
    const __m128i pairs = CountPairs(v), two = _mm_set1_epi8(0x33);
    return _mm_add_epi8(_mm_and_si128(pairs, two), _mm_and_si128(_mm_srli_epi16(pairs, 2), two));
}
inline __m128i CountBytes(__m128i v) {
    const __m128i fours = CountFours(v);
    return _mm_and_si128(_mm_add_epi8(fours, _mm_srli_epi16(fours, 4)), _mm_set1_epi8(0x0F));
}

inline void AddBytesTo(uint16_t* counts, __m128i bytes) {
    const __m128i zero = _mm_setzero_si128();
    Store(counts, _mm_add_epi16(Load(counts), _mm_unpacklo_epi8(bytes, zero)));
    Store(counts + 8, _mm_add_epi16(Load(counts + 8), _mm_unpackhi_epi8(bytes, zero)));
}

// The counts of 128 pixels in cells of two and of four as bytes in their order.
struct PairCells {
    __m128i cells[4];
};
inline PairCells CellsOfTwo(__m128i v) {
    const __m128i pairs = CountPairs(v), three = _mm_set1_epi8(3);
    const __m128i a = _mm_and_si128(_mm_srli_epi16(pairs, 6), three),
                  b = _mm_and_si128(_mm_srli_epi16(pairs, 4), three);
    const __m128i c = _mm_and_si128(_mm_srli_epi16(pairs, 2), three), d = _mm_and_si128(pairs, three);
    const __m128i ab0 = _mm_unpacklo_epi8(a, b), ab1 = _mm_unpackhi_epi8(a, b), cd0 = _mm_unpacklo_epi8(c, d),
                  cd1 = _mm_unpackhi_epi8(c, d);
    return {{_mm_unpacklo_epi16(ab0, cd0), _mm_unpackhi_epi16(ab0, cd0), _mm_unpacklo_epi16(ab1, cd1),
             _mm_unpackhi_epi16(ab1, cd1)}};
}
inline void CellsOfFour(__m128i v, __m128i& first, __m128i& second) {
    const __m128i fours = CountFours(v), mask = _mm_set1_epi8(0x0F);
    const __m128i a = _mm_and_si128(_mm_srli_epi16(fours, 4), mask), b = _mm_and_si128(fours, mask);
    first = _mm_unpacklo_epi8(a, b);
    second = _mm_unpackhi_epi8(a, b);
}

// The counts of 128 pixels in cells of 16, 32 or 64, as words in the low half.
inline __m128i CellsOfBytes(__m128i v, int shift) {
    const __m128i bytes = CountBytes(v), zero = _mm_setzero_si128();
    if (shift == 6) return _mm_packs_epi32(_mm_shuffle_epi32(_mm_sad_epu8(bytes, zero), 0x08), zero);
    const __m128i words = _mm_add_epi16(_mm_and_si128(bytes, _mm_set1_epi16(0xFF)), _mm_srli_epi16(bytes, 8));
    if (shift == 4) return words;
    return _mm_packs_epi32(_mm_add_epi32(_mm_and_si128(words, _mm_set1_epi32(0xFFFF)), _mm_srli_epi32(words, 16)),
                           zero);
}

// 128 pixels, 128 >> shift cells.
inline void CountStep(__m128i v, uint16_t* counts, int shift) {
    if (shift == 1) {
        const PairCells pairs = CellsOfTwo(v);
        for (int i = 0; i < 4; i++) AddBytesTo(counts + 16 * i, pairs.cells[i]);
    } else if (shift == 2) {
        __m128i first, second;
        CellsOfFour(v, first, second);
        AddBytesTo(counts, first);
        AddBytesTo(counts + 16, second);
    } else if (shift == 3) {
        AddBytesTo(counts, CountBytes(v));
    } else if (shift == 4) {
        Store(counts, _mm_add_epi16(Load(counts), CellsOfBytes(v, shift)));
    } else if (shift == 5) {
        StoreHalf(counts, _mm_add_epi16(LoadHalf(counts), CellsOfBytes(v, shift)));
    } else {
        Store32(counts, _mm_add_epi16(_mm_cvtsi32_si128(static_cast<int>(Load32(counts))), CellsOfBytes(v, shift)));
    }
}

// The last pixels, fewer than 128: the step over a copy, whose cells past them are not added.
void CountTail(const uint8_t* bits, uint16_t* counts, size_t n, int shift) {
    if (n == 0) return;
    uint8_t last[16] = {};
    uint16_t cells[64] = {};
    const size_t size = (n + 7) / 8;
    std::memcpy(last, bits, size);
    last[size - 1] = static_cast<uint8_t>(last[size - 1] & 0xFF00u >> ((n - 1) % 8 + 1));
    CountStep(Load(last), cells, shift);
    for (size_t i = 0; i <= (n - 1) >> shift; i++) counts[i] = static_cast<uint16_t>(counts[i] + cells[i]);
}

template <int kShift>
void CountRow(const uint8_t* bits, uint16_t* counts, size_t n) {
    size_t i = 0;
    for (; i + 128 <= n; i += 128) CountStep(Load(bits + (i >> 3)), counts + (i >> kShift), kShift);
    CountTail(bits + (i >> 3), counts + (i >> kShift), n - i, kShift);
}

void CountBitsSse2(const uint8_t* bits, uint16_t* counts, size_t n, int shift) {
    switch (shift) {
        case 1: return CountRow<1>(bits, counts, n);
        case 2: return CountRow<2>(bits, counts, n);
        case 3: return CountRow<3>(bits, counts, n);
        case 4: return CountRow<4>(bits, counts, n);
        case 5: return CountRow<5>(bits, counts, n);
        default: return CountRow<6>(bits, counts, n);
    }
}

RGUI_AVX2 inline void AddBytesTo256(uint16_t* counts, __m128i bytes) {
    Store256(counts, _mm256_add_epi16(Load256(counts), _mm256_cvtepu8_epi16(bytes)));
}

RGUI_AVX2 inline __m256i CountBytes256(__m256i v) {
    const __m256i counts = _mm256_broadcastsi128_si256(_mm_setr_epi8(0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4));
    const __m256i low = _mm256_set1_epi8(0x0F);
    return _mm256_add_epi8(_mm256_shuffle_epi8(counts, _mm256_and_si256(v, low)),
                           _mm256_shuffle_epi8(counts, _mm256_and_si256(_mm256_srli_epi16(v, 4), low)));
}

// Cells of eight pixels and more take 256 at a time; the smaller ones gain only wider sums.
RGUI_AVX2 void CountBitsAvx2(const uint8_t* bits, uint16_t* counts, size_t n, int shift) {
    size_t i = 0;
    if (shift <= 2) {
        for (; i + 128 <= n; i += 128) {
            const __m128i v = Load(bits + (i >> 3));
            uint16_t* const at = counts + (i >> shift);
            if (shift == 1) {
                const PairCells pairs = CellsOfTwo(v);
                for (int j = 0; j < 4; j++) AddBytesTo256(at + 16 * j, pairs.cells[j]);
            } else {
                __m128i first, second;
                CellsOfFour(v, first, second);
                AddBytesTo256(at, first);
                AddBytesTo256(at + 16, second);
            }
        }
    } else {
        for (; i + 256 <= n; i += 256) {
            const __m256i bytes = CountBytes256(Load256(bits + (i >> 3)));
            uint16_t* const at = counts + (i >> shift);
            if (shift == 3) {
                AddBytesTo256(at, _mm256_castsi256_si128(bytes));
                AddBytesTo256(at + 16, _mm256_extracti128_si256(bytes, 1));
                continue;
            }
            const __m256i words = _mm256_maddubs_epi16(bytes, _mm256_set1_epi8(1));
            if (shift == 4) {
                Store256(at, _mm256_add_epi16(Load256(at), words));
                continue;
            }
            const __m256i sums = shift == 5 ? _mm256_madd_epi16(words, _mm256_set1_epi16(1))
                                            : _mm256_sad_epu8(bytes, _mm256_setzero_si256());
            const __m128i cells = _mm_packs_epi32(_mm256_castsi256_si128(sums), _mm256_extracti128_si256(sums, 1));
            if (shift == 5) {
                Store(at, _mm_add_epi16(Load(at), cells));
            } else {
                StoreHalf(at, _mm_add_epi16(LoadHalf(at), _mm_packs_epi32(cells, cells)));
            }
        }
    }
    CountBitsSse2(bits + (i >> 3), counts + (i >> shift), n - i, shift);
}

// ---- meanOfFour, addPixels, meanPixels ----

void MeanOfFourScalar(const uint32_t* above, const uint32_t* below, uint32_t* dst, size_t cells) {
    for (size_t i = 0; i < 2 * cells; i += 2) {
        uint32_t pixel = 0;
        for (int c = 0; c < 32; c += 8) {
            pixel |= ((above[i] >> c & 0xFF) + (above[i + 1] >> c & 0xFF) + (below[i] >> c & 0xFF) +
                      (below[i + 1] >> c & 0xFF) + 2) >>
                     2 << c;
        }
        dst[i / 2] = pixel;
    }
}

// Of eight pixels the four even and the four odd ones, whose channels are added as words.
inline void AddColumns(const uint32_t* row, __m128i& low, __m128i& high) {
    const __m128 a = _mm_castsi128_ps(Load(row)), b = _mm_castsi128_ps(Load(row + 4));
    const __m128i even = _mm_castps_si128(_mm_shuffle_ps(a, b, 0x88)),
                  odd = _mm_castps_si128(_mm_shuffle_ps(a, b, 0xDD)), zero = _mm_setzero_si128();
    low = _mm_add_epi16(low, _mm_add_epi16(_mm_unpacklo_epi8(even, zero), _mm_unpacklo_epi8(odd, zero)));
    high = _mm_add_epi16(high, _mm_add_epi16(_mm_unpackhi_epi8(even, zero), _mm_unpackhi_epi8(odd, zero)));
}

void MeanOfFourSse2(const uint32_t* above, const uint32_t* below, uint32_t* dst, size_t cells) {
    size_t i = 0;
    for (; i + 4 <= cells; i += 4) {
        __m128i low = _mm_set1_epi16(2), high = low;
        AddColumns(above + 2 * i, low, high);
        AddColumns(below + 2 * i, low, high);
        Store(dst + i, _mm_packus_epi16(_mm_srli_epi16(low, 2), _mm_srli_epi16(high, 2)));
    }
    MeanOfFourScalar(above + 2 * i, below + 2 * i, dst + i, cells - i);
}

RGUI_AVX2 inline __m256i MeansOfFour256(const uint32_t* above, const uint32_t* below) {
    const __m256i beside = _mm256_broadcastsi128_si256(
                      _mm_setr_epi8(0, 4, 1, 5, 2, 6, 3, 7, 8, 12, 9, 13, 10, 14, 11, 15)),
                  ones = _mm256_set1_epi8(1);
    const __m256i a = _mm256_maddubs_epi16(_mm256_shuffle_epi8(Load256(above), beside), ones);
    const __m256i b = _mm256_maddubs_epi16(_mm256_shuffle_epi8(Load256(below), beside), ones);
    return _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(a, b), _mm256_set1_epi16(2)), 2);
}

RGUI_AVX2 void MeanOfFourAvx2(const uint32_t* above, const uint32_t* below, uint32_t* dst, size_t cells) {
    size_t i = 0;
    for (; i + 8 <= cells; i += 8) {
        const __m256i words = _mm256_packus_epi16(MeansOfFour256(above + 2 * i, below + 2 * i),
                                                  MeansOfFour256(above + 2 * i + 8, below + 2 * i + 8));
        Store256(dst + i, _mm256_permute4x64_epi64(words, 0xD8));
    }
    MeanOfFourSse2(above + 2 * i, below + 2 * i, dst + i, cells - i);
}

void AddPixelsScalar(const uint32_t* src, uint16_t* sums, size_t n) {
    for (size_t i = 0; i < 4 * n; i++) sums[i] = static_cast<uint16_t>(sums[i] + (src[i >> 2] >> 8 * (i & 3) & 0xFF));
}

void AddPixelsSse2(const uint32_t* src, uint16_t* sums, size_t n) {
    size_t i = 0;
    for (; i + 4 <= n; i += 4) AddBytesTo(sums + 4 * i, Load(src + i));
    AddPixelsScalar(src + i, sums + 4 * i, n - i);
}

RGUI_AVX2 void AddPixelsAvx2(const uint32_t* src, uint16_t* sums, size_t n) {
    size_t i = 0;
    for (; i + 4 <= n; i += 4) AddBytesTo256(sums + 4 * i, Load(src + i));
    AddPixelsScalar(src + i, sums + 4 * i, n - i);
}

void MeanPixelsScalar(const uint16_t* sums, uint32_t* dst, size_t cells, int shift) {
    const size_t columns = size_t(1) << shift;
    const uint32_t half = 1u << (2 * shift - 1);
    for (size_t i = 0; i < cells; i++) {
        uint32_t pixel = 0;
        for (size_t c = 0; c < 4; c++) {
            uint32_t sum = half;
            for (size_t j = 0; j < columns; j++) sum += sums[4 * (i * columns + j) + c];
            pixel |= sum >> 2 * shift << 8 * c;
        }
        dst[i] = pixel;
    }
}

// The four channels of two columns added, as doublewords.
inline __m128i AddTwo(__m128i columns) {
    return _mm_madd_epi16(_mm_unpacklo_epi16(columns, _mm_unpackhi_epi64(columns, columns)), _mm_set1_epi16(1));
}

void MeanPixelsSse2(const uint16_t* sums, uint32_t* dst, size_t cells, int shift) {
    const size_t pairs = size_t(1) << (shift - 1);
    const __m128i half = _mm_set1_epi32(1 << (2 * shift - 1)), count = _mm_cvtsi32_si128(2 * shift);
    for (size_t i = 0; i < cells; i++) {
        __m128i sum = half;
        for (size_t j = 0; j < pairs; j++, sums += 8) sum = _mm_add_epi32(sum, AddTwo(Load(sums)));
        const __m128i words = _mm_packs_epi32(_mm_srl_epi32(sum, count), sum);
        dst[i] = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(words, words)));
    }
}

RGUI_AVX2 void MeanPixelsAvx2(const uint16_t* sums, uint32_t* dst, size_t cells, int shift) {
    const __m256i ones = _mm256_set1_epi16(1);
    const __m128i count = _mm_cvtsi32_si128(2 * shift);
    // The channels of columns 0 and 1 beside each other, and of 2 and 3, in both lanes.
    const __m256i order = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(0, 1, 8, 9, 2, 3, 10, 11, 4, 5, 12, 13, 6, 7, 14, 15));
    size_t i = 0;
    if (shift == 1) {
        const __m256i half = _mm256_set1_epi32(2);
        for (; i + 4 <= cells; i += 4, sums += 32) {
            const __m256i a = _mm256_madd_epi16(_mm256_shuffle_epi8(Load256(sums), order), ones);
            const __m256i b = _mm256_madd_epi16(_mm256_shuffle_epi8(Load256(sums + 16), order), ones);
            const __m256i words = _mm256_packs_epi32(_mm256_srl_epi32(_mm256_add_epi32(a, half), count),
                                                     _mm256_srl_epi32(_mm256_add_epi32(b, half), count));
            const __m256i pixels = _mm256_packus_epi16(words, words);  // 0 2 0 2 | 1 3 1 3
            Store(dst + i, _mm256_castsi256_si128(
                               _mm256_permutevar8x32_epi32(pixels, _mm256_setr_epi32(0, 4, 1, 5, 0, 4, 1, 5))));
        }
        MeanPixelsSse2(sums, dst + i, cells - i, shift);
        return;
    }
    const size_t fours = size_t(1) << (shift - 2);
    const __m128i half = _mm_set1_epi32(1 << (2 * shift - 1));
    for (; i < cells; i++) {
        __m256i sum = _mm256_setzero_si256();
        for (size_t j = 0; j < fours; j++, sums += 16) {
            sum = _mm256_add_epi32(sum, _mm256_madd_epi16(_mm256_shuffle_epi8(Load256(sums), order), ones));
        }
        const __m128i all = _mm_add_epi32(half,
                                          _mm_add_epi32(_mm256_castsi256_si128(sum), _mm256_extracti128_si256(sum, 1)));
        const __m128i words = _mm_packs_epi32(_mm_srl_epi32(all, count), all);
        dst[i] = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(words, words)));
    }
}

// ---- grayToPixels ----

void GrayToPixelsScalar(const uint8_t* src, uint32_t* dst, size_t n) {
    for (size_t i = 0; i < n; i++) dst[i] = 0xFF000000u | src[i] * 0x010101u;
}

void GrayToPixelsSse2(const uint8_t* src, uint32_t* dst, size_t n) {
    const __m128i ones = _mm_set1_epi8(-1);
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m128i v = Load(src + i);
        const __m128i blueGreen0 = _mm_unpacklo_epi8(v, v), blueGreen1 = _mm_unpackhi_epi8(v, v);
        const __m128i redAlpha0 = _mm_unpacklo_epi8(v, ones), redAlpha1 = _mm_unpackhi_epi8(v, ones);
        Store(dst + i, _mm_unpacklo_epi16(blueGreen0, redAlpha0));
        Store(dst + i + 4, _mm_unpackhi_epi16(blueGreen0, redAlpha0));
        Store(dst + i + 8, _mm_unpacklo_epi16(blueGreen1, redAlpha1));
        Store(dst + i + 12, _mm_unpackhi_epi16(blueGreen1, redAlpha1));
    }
    GrayToPixelsScalar(src + i, dst + i, n - i);
}

RGUI_AVX2 void GrayToPixelsAvx2(const uint8_t* src, uint32_t* dst, size_t n) {
    const __m256i spread = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(0, 0, 0, -1, 4, 4, 4, -1, 8, 8, 8, -1, 12, 12, 12, -1));
    const __m256i opaque = _mm256_set1_epi32(static_cast<int>(0xFF000000u));
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i v = _mm256_shuffle_epi8(_mm256_cvtepu8_epi32(LoadHalf(src + i)), spread);
        Store256(dst + i, _mm256_or_si256(v, opaque));
    }
    GrayToPixelsScalar(src + i, dst + i, n - i);
}

// ---- unpackSamples, invertSamples ----

void UnpackSamplesScalar(const uint8_t* packed, int bits, uint8_t* dst, size_t n) {
    if (bits == 16) {
        for (size_t i = 0; i < n; i++) dst[i] = packed[2 * i];
        return;
    }
    const size_t each = 8 / static_cast<size_t>(bits);
    const int mask = (1 << bits) - 1;
    for (size_t i = 0; i < n; i++) {
        dst[i] = static_cast<uint8_t>(packed[i / each] >> (8 - bits * static_cast<int>(i % each + 1)) & mask);
    }
}

void UnpackSamplesSse2(const uint8_t* packed, int bits, uint8_t* dst, size_t n) {
    size_t i = 0;
    if (bits == 16) {
        const __m128i byte = _mm_set1_epi16(0xFF);
        for (; i + 16 <= n; i += 16) {
            Store(dst + i, _mm_packus_epi16(_mm_and_si128(Load(packed + 2 * i), byte),
                                            _mm_and_si128(Load(packed + 2 * i + 16), byte)));
        }
        UnpackSamplesScalar(packed + 2 * i, bits, dst + i, n - i);
    } else if (bits == 4) {
        const __m128i mask = _mm_set1_epi8(0x0F);
        for (; i + 32 <= n; i += 32) {
            const __m128i v = Load(packed + i / 2), high = _mm_and_si128(_mm_srli_epi16(v, 4), mask),
                          low = _mm_and_si128(v, mask);
            Store(dst + i, _mm_unpacklo_epi8(high, low));
            Store(dst + i + 16, _mm_unpackhi_epi8(high, low));
        }
        UnpackSamplesScalar(packed + i / 2, bits, dst + i, n - i);
    } else if (bits == 1) {
        const __m128i place = _mm_set1_epi64x(0x0102040810204080), one = _mm_set1_epi8(1);
        for (; i + 16 <= n; i += 16) {
            __m128i v = _mm_cvtsi32_si128(packed[i / 8] | packed[i / 8 + 1] << 8);
            v = _mm_unpacklo_epi8(v, v);
            v = _mm_unpacklo_epi16(v, v);
            v = _mm_and_si128(_mm_unpacklo_epi32(v, v), place);
            Store(dst + i, _mm_and_si128(_mm_cmpeq_epi8(v, place), one));
        }
        UnpackSamplesScalar(packed + i / 8, bits, dst + i, n - i);
    } else {
        const __m128i mask = _mm_set1_epi8(3);
        for (; i + 64 <= n; i += 64) {
            const __m128i v = Load(packed + i / 4);
            const __m128i a = _mm_and_si128(_mm_srli_epi16(v, 6), mask), b = _mm_and_si128(_mm_srli_epi16(v, 4), mask);
            const __m128i c = _mm_and_si128(_mm_srli_epi16(v, 2), mask), d = _mm_and_si128(v, mask);
            const __m128i ab0 = _mm_unpacklo_epi8(a, b), ab1 = _mm_unpackhi_epi8(a, b), cd0 = _mm_unpacklo_epi8(c, d),
                          cd1 = _mm_unpackhi_epi8(c, d);
            Store(dst + i, _mm_unpacklo_epi16(ab0, cd0));
            Store(dst + i + 16, _mm_unpackhi_epi16(ab0, cd0));
            Store(dst + i + 32, _mm_unpacklo_epi16(ab1, cd1));
            Store(dst + i + 48, _mm_unpackhi_epi16(ab1, cd1));
        }
        UnpackSamplesScalar(packed + i / 4, bits, dst + i, n - i);
    }
}

RGUI_AVX2 void UnpackSamplesAvx2(const uint8_t* packed, int bits, uint8_t* dst, size_t n) {
    size_t i = 0;
    if (bits == 16) {
        const __m256i byte = _mm256_set1_epi16(0xFF);
        for (; i + 32 <= n; i += 32) {
            const __m256i v = _mm256_packus_epi16(_mm256_and_si256(Load256(packed + 2 * i), byte),
                                                  _mm256_and_si256(Load256(packed + 2 * i + 32), byte));
            Store256(dst + i, _mm256_permute4x64_epi64(v, 0xD8));
        }
    } else if (bits == 4) {
        const __m256i mask = _mm256_set1_epi8(0x0F);
        for (; i + 32 <= n; i += 32) {
            const __m256i v = _mm256_cvtepu8_epi16(Load(packed + i / 2));  // the first sample above the second
            Store256(dst + i,
                     _mm256_and_si256(_mm256_or_si256(_mm256_srli_epi16(v, 4), _mm256_slli_epi16(v, 8)), mask));
        }
    } else if (bits == 1) {
        const __m256i place = _mm256_set1_epi64x(0x0102040810204080), one = _mm256_set1_epi8(1);
        const __m256i spread = _mm256_setr_epi8(0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2,
                                                3, 3, 3, 3, 3, 3, 3, 3);
        for (; i + 32 <= n; i += 32) {
            const __m256i v = _mm256_and_si256(
                _mm256_shuffle_epi8(_mm256_set1_epi32(static_cast<int>(Load32(packed + i / 8))), spread), place);
            Store256(dst + i, _mm256_and_si256(_mm256_cmpeq_epi8(v, place), one));
        }
    } else {
        const __m256i mask = _mm256_set1_epi8(3);
        for (; i + 32 <= n; i += 32) {
            const __m256i v = _mm256_cvtepu8_epi32(LoadHalf(packed + i / 4));
            const __m256i first = _mm256_or_si256(_mm256_srli_epi32(v, 6), _mm256_slli_epi32(v, 4));
            const __m256i second = _mm256_or_si256(_mm256_slli_epi32(v, 14), _mm256_slli_epi32(v, 24));
            Store256(dst + i, _mm256_and_si256(_mm256_or_si256(first, second), mask));
        }
    }
    UnpackSamplesSse2(packed + i * static_cast<size_t>(bits) / 8, bits, dst + i, n - i);
}

void InvertSamplesScalar(const uint8_t* src, uint8_t* dst, size_t n) {
    for (size_t i = 0; i < n; i++) dst[i] = static_cast<uint8_t>(~src[i]);
}

void InvertSamplesSse2(const uint8_t* src, uint8_t* dst, size_t n) {
    const __m128i ones = _mm_set1_epi8(-1);
    size_t i = 0;
    for (; i + 16 <= n; i += 16) Store(dst + i, _mm_xor_si128(Load(src + i), ones));
    InvertSamplesScalar(src + i, dst + i, n - i);
}

RGUI_AVX2 void InvertSamplesAvx2(const uint8_t* src, uint8_t* dst, size_t n) {
    const __m256i ones = _mm256_set1_epi8(-1);
    size_t i = 0;
    for (; i + 32 <= n; i += 32) Store256(dst + i, _mm256_xor_si256(Load256(src + i), ones));
    InvertSamplesSse2(src + i, dst + i, n - i);
}

// ---- clearKeyed ----

void ClearKeyedScalar(const uint8_t* codes, uint32_t low, uint32_t high, uint32_t* pixels, size_t n) {
    for (size_t i = 0; i < n; i++) {
        bool inside = true;
        for (int c = 0; c < 4; c++) {
            const uint32_t code = codes[4 * i + static_cast<size_t>(c)];
            inside = inside && code >= (low >> 8 * c & 0xFF) && code <= (high >> 8 * c & 0xFF);
        }
        if (inside) pixels[i] = 0;
    }
}

void ClearKeyedSse2(const uint8_t* codes, uint32_t low, uint32_t high, uint32_t* pixels, size_t n) {
    const __m128i least = _mm_set1_epi32(static_cast<int>(low)), most = _mm_set1_epi32(static_cast<int>(high)),
                  zero = _mm_setzero_si128();
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i v = Load(codes + 4 * i);
        const __m128i inside = _mm_cmpeq_epi32(_mm_or_si128(_mm_subs_epu8(least, v), _mm_subs_epu8(v, most)), zero);
        Store(pixels + i, _mm_andnot_si128(inside, Load(pixels + i)));
    }
    ClearKeyedScalar(codes + 4 * i, low, high, pixels + i, n - i);
}

RGUI_AVX2 void ClearKeyedAvx2(const uint8_t* codes, uint32_t low, uint32_t high, uint32_t* pixels, size_t n) {
    const __m256i least = _mm256_set1_epi32(static_cast<int>(low)), most = _mm256_set1_epi32(static_cast<int>(high));
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i v = Load256(codes + 4 * i);
        const __m256i outside = _mm256_or_si256(_mm256_subs_epu8(least, v), _mm256_subs_epu8(v, most));
        Store256(pixels + i,
                 _mm256_andnot_si256(_mm256_cmpeq_epi32(outside, _mm256_setzero_si256()), Load256(pixels + i)));
    }
    ClearKeyedSse2(codes + 4 * i, low, high, pixels + i, n - i);
}

// ---- premultiply, premultiplyMatte ----

void PremultiplyScalar(uint32_t* pixels, const uint32_t* mask, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const uint32_t p = pixels[i];
        pixels[i] = Premultiply(static_cast<uint8_t>(p >> 16), static_cast<uint8_t>(p >> 8), static_cast<uint8_t>(p),
                                static_cast<uint8_t>(mask[i]));
    }
}

// The lowest byte of each of two pixels, as words, in its four channels.
inline __m128i SpreadLowest(__m128i words) {
    return _mm_shufflehi_epi16(_mm_shufflelo_epi16(words, 0), 0);
}

void PremultiplySse2(uint32_t* pixels, const uint32_t* mask, size_t n) {
    const __m128i zero = _mm_setzero_si128(), opaque = _mm_set1_epi32(static_cast<int>(0xFF000000u));
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i p = _mm_or_si128(Load(pixels + i), opaque), m = Load(mask + i);
        const __m128i lo = Mul255Words(_mm_unpacklo_epi8(p, zero), SpreadLowest(_mm_unpacklo_epi8(m, zero)));
        const __m128i hi = Mul255Words(_mm_unpackhi_epi8(p, zero), SpreadLowest(_mm_unpackhi_epi8(m, zero)));
        Store(pixels + i, _mm_packus_epi16(lo, hi));
    }
    PremultiplyScalar(pixels + i, mask + i, n - i);
}

RGUI_AVX2 inline __m256i SpreadLowest256(__m256i words) {
    return _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(words, 0), 0);
}

RGUI_AVX2 void PremultiplyAvx2(uint32_t* pixels, const uint32_t* mask, size_t n) {
    const __m256i zero = _mm256_setzero_si256(), opaque = _mm256_set1_epi32(static_cast<int>(0xFF000000u));
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i p = _mm256_or_si256(Load256(pixels + i), opaque), m = Load256(mask + i);
        const __m256i lo = Mul255Words(_mm256_unpacklo_epi8(p, zero), SpreadLowest256(_mm256_unpacklo_epi8(m, zero)));
        const __m256i hi = Mul255Words(_mm256_unpackhi_epi8(p, zero), SpreadLowest256(_mm256_unpackhi_epi8(m, zero)));
        Store256(pixels + i, _mm256_packus_epi16(lo, hi));
    }
    PremultiplySse2(pixels + i, mask + i, n - i);
}

void PremultiplyMatteScalar(uint32_t* pixels, const uint32_t* mask, uint32_t matte, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const uint32_t a = mask[i] & 0xFF;
        uint32_t out = a << 24;
        for (int shift = 0; shift < 24; shift += 8) {
            const uint32_t c = pixels[i] >> shift & 0xFF, under = Mul255(matte >> shift & 0xFF, 255 - a);
            out |= std::min(a, c > under ? c - under : 0u) << shift;
        }
        pixels[i] = out;
    }
}

// The matte with an alpha of 0 and pixels with one of 255: the formula then gives alpha a too.
void PremultiplyMatteSse2(uint32_t* pixels, const uint32_t* mask, uint32_t matte, size_t n) {
    const __m128i zero = _mm_setzero_si128(), opaque = _mm_set1_epi32(static_cast<int>(0xFF000000u)),
                  full = _mm_set1_epi16(255);
    const __m128i under = _mm_unpacklo_epi8(_mm_set1_epi32(static_cast<int>(matte & 0xFFFFFFu)), zero);
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i p = _mm_or_si128(Load(pixels + i), opaque), m = Load(mask + i);
        const __m128i a0 = SpreadLowest(_mm_unpacklo_epi8(m, zero)), a1 = SpreadLowest(_mm_unpackhi_epi8(m, zero));
        const __m128i lo = _mm_subs_epu8(_mm_unpacklo_epi8(p, zero), Mul255Words(under, _mm_sub_epi16(full, a0)));
        const __m128i hi = _mm_subs_epu8(_mm_unpackhi_epi8(p, zero), Mul255Words(under, _mm_sub_epi16(full, a1)));
        Store(pixels + i, _mm_packus_epi16(_mm_min_epi16(lo, a0), _mm_min_epi16(hi, a1)));
    }
    PremultiplyMatteScalar(pixels + i, mask + i, matte, n - i);
}

RGUI_AVX2 void PremultiplyMatteAvx2(uint32_t* pixels, const uint32_t* mask, uint32_t matte, size_t n) {
    const __m256i zero = _mm256_setzero_si256(), opaque = _mm256_set1_epi32(static_cast<int>(0xFF000000u)),
                  full = _mm256_set1_epi16(255);
    const __m256i under = _mm256_unpacklo_epi8(_mm256_set1_epi32(static_cast<int>(matte & 0xFFFFFFu)), zero);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i p = _mm256_or_si256(Load256(pixels + i), opaque), m = Load256(mask + i);
        const __m256i a0 = SpreadLowest256(_mm256_unpacklo_epi8(m, zero)),
                      a1 = SpreadLowest256(_mm256_unpackhi_epi8(m, zero));
        const __m256i lo = _mm256_subs_epu8(_mm256_unpacklo_epi8(p, zero),
                                            Mul255Words(under, _mm256_sub_epi16(full, a0)));
        const __m256i hi = _mm256_subs_epu8(_mm256_unpackhi_epi8(p, zero),
                                            Mul255Words(under, _mm256_sub_epi16(full, a1)));
        Store256(pixels + i, _mm256_packus_epi16(_mm256_min_epi16(lo, a0), _mm256_min_epi16(hi, a1)));
    }
    PremultiplyMatteSse2(pixels + i, mask + i, matte, n - i);
}

// ---- commonBits ----

uint32_t CommonBitsScalar(const uint32_t* pixels, size_t n) {
    uint32_t all = ~0u;
    for (size_t i = 0; i < n; i++) all &= pixels[i];
    return all;
}

uint32_t CommonBitsSse2(const uint32_t* pixels, size_t n) {
    __m128i all = _mm_set1_epi32(-1);
    size_t i = 0;
    for (; i + 4 <= n; i += 4) all = _mm_and_si128(all, Load(pixels + i));
    all = _mm_and_si128(all, _mm_unpackhi_epi64(all, all));
    all = _mm_and_si128(all, _mm_shuffle_epi32(all, 0x55));
    return static_cast<uint32_t>(_mm_cvtsi128_si32(all)) & CommonBitsScalar(pixels + i, n - i);
}

RGUI_AVX2 uint32_t CommonBitsAvx2(const uint32_t* pixels, size_t n) {
    __m256i all = _mm256_set1_epi32(-1);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) all = _mm256_and_si256(all, Load256(pixels + i));
    uint32_t lanes[8];
    Store256(lanes, all);
    return CommonBitsScalar(lanes, 8) & CommonBitsScalar(pixels + i, n - i);
}

// ---- doubleSamples, interleaveInks, invertedInks ----

void DoubleSamplesScalar(const uint8_t* src, uint8_t* dst, size_t n) {
    for (size_t i = 0; i < n; i++) dst[i] = src[i >> 1];
}

void DoubleSamplesSse2(const uint8_t* src, uint8_t* dst, size_t n) {
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        const __m128i v = Load(src + i / 2);
        Store(dst + i, _mm_unpacklo_epi8(v, v));
        Store(dst + i + 16, _mm_unpackhi_epi8(v, v));
    }
    DoubleSamplesScalar(src + i / 2, dst + i, n - i);
}

RGUI_AVX2 void DoubleSamplesAvx2(const uint8_t* src, uint8_t* dst, size_t n) {
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        const __m256i v = _mm256_cvtepu8_epi16(Load(src + i / 2));
        Store256(dst + i, _mm256_or_si256(v, _mm256_slli_epi16(v, 8)));
    }
    DoubleSamplesScalar(src + i / 2, dst + i, n - i);
}

void InterleaveInksScalar(const uint8_t* const* planes, uint8_t* dst, size_t n) {
    for (size_t i = 0; i < 4 * n; i++) dst[i] = planes[i & 3][i >> 2];
}

void InterleaveInksFrom(const uint8_t* const* planes, uint8_t* dst, size_t from, size_t n) {
    const uint8_t* const rest[4] = {planes[0] + from, planes[1] + from, planes[2] + from, planes[3] + from};
    InterleaveInksScalar(rest, dst + 4 * from, n - from);
}

void InterleaveInksSse2(const uint8_t* const* planes, uint8_t* dst, size_t n) {
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m128i c = Load(planes[0] + i), m = Load(planes[1] + i), y = Load(planes[2] + i),
                      k = Load(planes[3] + i);
        const __m128i cm0 = _mm_unpacklo_epi8(c, m), cm1 = _mm_unpackhi_epi8(c, m), yk0 = _mm_unpacklo_epi8(y, k),
                      yk1 = _mm_unpackhi_epi8(y, k);
        Store(dst + 4 * i, _mm_unpacklo_epi16(cm0, yk0));
        Store(dst + 4 * i + 16, _mm_unpackhi_epi16(cm0, yk0));
        Store(dst + 4 * i + 32, _mm_unpacklo_epi16(cm1, yk1));
        Store(dst + 4 * i + 48, _mm_unpackhi_epi16(cm1, yk1));
    }
    InterleaveInksFrom(planes, dst, i, n);
}

RGUI_AVX2 void InterleaveInksAvx2(const uint8_t* const* planes, uint8_t* dst, size_t n) {
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m256i c = _mm256_cvtepu8_epi16(Load(planes[0] + i)), m = _mm256_cvtepu8_epi16(Load(planes[1] + i));
        const __m256i y = _mm256_cvtepu8_epi16(Load(planes[2] + i)), k = _mm256_cvtepu8_epi16(Load(planes[3] + i));
        const __m256i cm = _mm256_or_si256(c, _mm256_slli_epi16(m, 8)),
                      yk = _mm256_or_si256(y, _mm256_slli_epi16(k, 8));
        const __m256i lo = _mm256_unpacklo_epi16(cm, yk), hi = _mm256_unpackhi_epi16(cm, yk);
        Store256(dst + 4 * i, _mm256_permute2x128_si256(lo, hi, 0x20));
        Store256(dst + 4 * i + 32, _mm256_permute2x128_si256(lo, hi, 0x31));
    }
    InterleaveInksFrom(planes, dst, i, n);
}

void InvertedInksScalar(const uint32_t* src, const uint8_t* black, uint8_t* dst, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const uint32_t p = ~src[i];
        dst[4 * i] = static_cast<uint8_t>(p >> 16);
        dst[4 * i + 1] = static_cast<uint8_t>(p >> 8);
        dst[4 * i + 2] = static_cast<uint8_t>(p);
        dst[4 * i + 3] = black[i];
    }
}

void InvertedInksSse2(const uint32_t* src, const uint8_t* black, uint8_t* dst, size_t n) {
    const __m128i ones = _mm_set1_epi8(-1), low = _mm_set1_epi32(0xFF), middle = _mm_set1_epi32(0xFF00),
                  zero = _mm_setzero_si128();
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i p = _mm_xor_si128(Load(src + i), ones);
        const __m128i k = _mm_unpacklo_epi16(
            zero, _mm_unpacklo_epi8(zero, _mm_cvtsi32_si128(static_cast<int>(Load32(black + i)))));
        const __m128i cy = _mm_or_si128(_mm_and_si128(_mm_srli_epi32(p, 16), low),
                                        _mm_slli_epi32(_mm_and_si128(p, low), 16));
        Store(dst + 4 * i, _mm_or_si128(_mm_or_si128(cy, _mm_and_si128(p, middle)), k));
    }
    InvertedInksScalar(src + i, black + i, dst + 4 * i, n - i);
}

RGUI_AVX2 void InvertedInksAvx2(const uint32_t* src, const uint8_t* black, uint8_t* dst, size_t n) {
    const __m256i order = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(2, 1, 0, -1, 6, 5, 4, -1, 10, 9, 8, -1, 14, 13, 12, -1));
    const __m256i ones = _mm256_set1_epi8(-1);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i k = _mm256_slli_epi32(_mm256_cvtepu8_epi32(LoadHalf(black + i)), 24);
        Store256(dst + 4 * i, _mm256_or_si256(_mm256_shuffle_epi8(_mm256_xor_si256(Load256(src + i), ones), order), k));
    }
    InvertedInksSse2(src + i, black + i, dst + 4 * i, n - i);
}

// ---- planesToPixels, multiplyInks, pixelsToRgb ----

void PlanesToPixelsScalar(const uint8_t* const* planes, uint32_t* dst, size_t n) {
    for (size_t i = 0; i < n; i++) dst[i] = PackArgb(255, planes[0][i], planes[1][i], planes[2][i]);
}

void PlanesToPixelsFrom(const uint8_t* const* planes, uint32_t* dst, size_t from, size_t n) {
    const uint8_t* const rest[3] = {planes[0] + from, planes[1] + from, planes[2] + from};
    PlanesToPixelsScalar(rest, dst + from, n - from);
}

void PlanesToPixelsSse2(const uint8_t* const* planes, uint32_t* dst, size_t n) {
    const __m128i ones = _mm_set1_epi8(-1);
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m128i r = Load(planes[0] + i), g = Load(planes[1] + i), b = Load(planes[2] + i);
        const __m128i bg0 = _mm_unpacklo_epi8(b, g), bg1 = _mm_unpackhi_epi8(b, g), ra0 = _mm_unpacklo_epi8(r, ones),
                      ra1 = _mm_unpackhi_epi8(r, ones);
        Store(dst + i, _mm_unpacklo_epi16(bg0, ra0));
        Store(dst + i + 4, _mm_unpackhi_epi16(bg0, ra0));
        Store(dst + i + 8, _mm_unpacklo_epi16(bg1, ra1));
        Store(dst + i + 12, _mm_unpackhi_epi16(bg1, ra1));
    }
    PlanesToPixelsFrom(planes, dst, i, n);
}

RGUI_AVX2 void PlanesToPixelsAvx2(const uint8_t* const* planes, uint32_t* dst, size_t n) {
    const __m256i opaque = _mm256_set1_epi16(static_cast<short>(0xFF00));
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        const __m256i r = _mm256_cvtepu8_epi16(Load(planes[0] + i)), g = _mm256_cvtepu8_epi16(Load(planes[1] + i));
        const __m256i bg = _mm256_or_si256(_mm256_cvtepu8_epi16(Load(planes[2] + i)), _mm256_slli_epi16(g, 8)),
                      ra = _mm256_or_si256(r, opaque);
        const __m256i lo = _mm256_unpacklo_epi16(bg, ra), hi = _mm256_unpackhi_epi16(bg, ra);
        Store256(dst + i, _mm256_permute2x128_si256(lo, hi, 0x20));
        Store256(dst + i + 8, _mm256_permute2x128_si256(lo, hi, 0x31));
    }
    PlanesToPixelsFrom(planes, dst, i, n);
}

void MultiplyInksScalar(uint32_t* pixels, const uint8_t* black, uint8_t flipColors, uint8_t flipBlack, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const uint32_t p = pixels[i], k = static_cast<uint32_t>(black[i] ^ flipBlack);
        const auto times = [&](int shift) { return static_cast<uint8_t>(Mul255((p >> shift & 0xFF) ^ flipColors, k)); };
        pixels[i] = PackArgb(255, times(16), times(8), times(0));
    }
}

void MultiplyInksSse2(uint32_t* pixels, const uint8_t* black, uint8_t flipColors, uint8_t flipBlack, size_t n) {
    const __m128i zero = _mm_setzero_si128(), opaque = _mm_set1_epi32(static_cast<int>(0xFF000000u));
    const __m128i flipP = _mm_set1_epi8(static_cast<char>(flipColors)),
                  flipK = _mm_set1_epi8(static_cast<char>(flipBlack));
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i p = _mm_xor_si128(Load(pixels + i), flipP);
        __m128i k = _mm_xor_si128(_mm_cvtsi32_si128(static_cast<int>(Load32(black + i))), flipK);
        k = _mm_unpacklo_epi8(k, k);
        k = _mm_unpacklo_epi16(k, k);
        const __m128i lo = Mul255Words(_mm_unpacklo_epi8(p, zero), _mm_unpacklo_epi8(k, zero));
        const __m128i hi = Mul255Words(_mm_unpackhi_epi8(p, zero), _mm_unpackhi_epi8(k, zero));
        Store(pixels + i, _mm_or_si128(_mm_packus_epi16(lo, hi), opaque));
    }
    MultiplyInksScalar(pixels + i, black + i, flipColors, flipBlack, n - i);
}

RGUI_AVX2 void MultiplyInksAvx2(uint32_t* pixels, const uint8_t* black, uint8_t flipColors, uint8_t flipBlack,
                                size_t n) {
    const __m256i zero = _mm256_setzero_si256(), opaque = _mm256_set1_epi32(static_cast<int>(0xFF000000u));
    const __m256i flipP = _mm256_set1_epi8(static_cast<char>(flipColors)), flipK = _mm256_set1_epi32(flipBlack);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i p = _mm256_xor_si256(Load256(pixels + i), flipP),
                      k = _mm256_xor_si256(_mm256_cvtepu8_epi32(LoadHalf(black + i)), flipK);
        const __m256i lo = Mul255Words(_mm256_unpacklo_epi8(p, zero), SpreadLowest256(_mm256_unpacklo_epi8(k, zero)));
        const __m256i hi = Mul255Words(_mm256_unpackhi_epi8(p, zero), SpreadLowest256(_mm256_unpackhi_epi8(k, zero)));
        Store256(pixels + i, _mm256_or_si256(_mm256_packus_epi16(lo, hi), opaque));
    }
    MultiplyInksSse2(pixels + i, black + i, flipColors, flipBlack, n - i);
}

void PixelsToRgbScalar(const uint32_t* src, uint8_t* dst, size_t n) {
    for (size_t i = 0; i < n; i++) {
        dst[3 * i] = static_cast<uint8_t>(src[i] >> 16);
        dst[3 * i + 1] = static_cast<uint8_t>(src[i] >> 8);
        dst[3 * i + 2] = static_cast<uint8_t>(src[i]);
    }
}

void PixelsToRgbSse2(const uint32_t* src, uint8_t* dst, size_t n) {
    const __m128i low = _mm_set1_epi32(0xFF), middle = _mm_set1_epi32(0xFF00);
    const __m128i even = _mm_set1_epi64x(0xFFFFFF), first = _mm_setr_epi32(-1, 0xFFFF, 0, 0);
    size_t i = 0;
    // Four pixels are 12 bytes, of which 16 are written.
    for (; i + 6 <= n; i += 4) {
        const __m128i p = Load(src + i);
        const __m128i swapped = _mm_or_si128(
            _mm_or_si128(_mm_and_si128(_mm_srli_epi32(p, 16), low), _mm_and_si128(p, middle)),
            _mm_slli_epi32(_mm_and_si128(p, low), 16));
        const __m128i six = _mm_or_si128(_mm_and_si128(swapped, even),
                                         _mm_srli_epi64(_mm_andnot_si128(even, swapped), 8));
        Store(dst + 3 * i, _mm_or_si128(_mm_and_si128(six, first), _mm_srli_si128(_mm_andnot_si128(first, six), 2)));
    }
    PixelsToRgbScalar(src + i, dst + 3 * i, n - i);
}

RGUI_AVX2 void PixelsToRgbAvx2(const uint32_t* src, uint8_t* dst, size_t n) {
    const __m256i order = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(2, 1, 0, 6, 5, 4, 10, 9, 8, 14, 13, 12, -1, -1, -1, -1));
    const __m256i close = _mm256_setr_epi32(0, 1, 2, 4, 5, 6, 3, 7);
    size_t i = 0;
    // Eight pixels are 24 bytes, of which 32 are written.
    for (; i + 11 <= n; i += 8) {
        Store256(dst + 3 * i, _mm256_permutevar8x32_epi32(_mm256_shuffle_epi8(Load256(src + i), order), close));
    }
    PixelsToRgbSse2(src + i, dst + 3 * i, n - i);
}

// ---- dequantize, reduceBlock ----

void DequantizeScalar(const int16_t* levels, const uint16_t* divisors, int16_t* out) {
    for (int i = 0; i < 64; i++) {
        out[i] = static_cast<int16_t>(std::clamp(levels[i] * static_cast<int32_t>(divisors[i]), -32768, 32767));
    }
}

void DequantizeSse2(const int16_t* levels, const uint16_t* divisors, int16_t* out) {
    for (int i = 0; i < 64; i += 8) {
        const __m128i a = Load(levels + i), b = Load(divisors + i), low = _mm_mullo_epi16(a, b);
        // A divisor past 15 bits was taken for itself less 2^16.
        const __m128i high = _mm_add_epi16(_mm_mulhi_epi16(a, b), _mm_and_si128(a, _mm_srai_epi16(b, 15)));
        Store(out + i, _mm_packs_epi32(_mm_unpacklo_epi16(low, high), _mm_unpackhi_epi16(low, high)));
    }
}

RGUI_AVX2 void DequantizeAvx2(const int16_t* levels, const uint16_t* divisors, int16_t* out) {
    for (int i = 0; i < 64; i += 16) {
        const __m256i a = Load256(levels + i), b = Load256(divisors + i), low = _mm256_mullo_epi16(a, b);
        const __m256i high = _mm256_add_epi16(_mm256_mulhi_epi16(a, b), _mm256_and_si256(a, _mm256_srai_epi16(b, 15)));
        Store256(out + i, _mm256_packs_epi32(_mm256_unpacklo_epi16(low, high), _mm256_unpackhi_epi16(low, high)));
    }
}

// The weights of the frequencies 0 to 7 in each mean of two samples of the inverse transform, and of four, times 2^15:
// those of the later half are these with every odd one negated. Of frequency 4, and in means of four of every even one
// but 0, there is nothing.
constexpr int16_t kPairMeans[2][8] = {{11585, 14846, 10703, 5213, 0, -3483, -4433, -2953},
                                      {11585, 6149, -10703, -12586, 0, 8410, 4433, -1223}};
constexpr int16_t kFourMeans[8] = {11585, 10498, 0, -3686, 0, 2463, 0, -2088};
// Between the two passes 4 bits are kept behind the point.
constexpr int kFirstShift = 15 - 4, kSecondShift = 15 + 4;

void ReduceBlockScalar(const int16_t* coefficients, uint8_t* out, size_t stride, int shift) {
    const int side = 8 >> shift;
    // The means at `x` of eight frequencies, `step` apart, without the last shift.
    const auto mean = [&](const int16_t* from, int step, int x, int bits) {
        const int16_t* const weights = shift == 1 ? kPairMeans[std::min(x, side - 1 - x)] : kFourMeans;
        int32_t sum = 1 << (bits - 1);
        for (int u = 0; u < 8; u++) sum += from[u * step] * (u % 2 == 1 && 2 * x >= side ? -weights[u] : weights[u]);
        return sum >> bits;
    };
    int16_t down[4 * 8];
    for (int y = 0; y < side; y++) {
        for (int u = 0; u < 8; u++) {
            down[8 * y + u] = static_cast<int16_t>(
                std::clamp(mean(coefficients + u, 8, y, kFirstShift), -32768, 32767));
        }
    }
    for (int y = 0; y < side; y++) {
        for (int x = 0; x < side; x++) {
            const int sample = mean(down + 8 * y, 1, x, kSecondShift) + 128;
            out[static_cast<size_t>(y) * stride + static_cast<size_t>(x)] = static_cast<uint8_t>(
                std::clamp(sample, 0, 255));
        }
    }
}

inline int TwoWords(int16_t a, int16_t b) {
    return static_cast<int>(static_cast<uint16_t>(a) | static_cast<uint32_t>(static_cast<uint16_t>(b)) << 16);
}
inline __m128i Weighed(__m128i pairs, int16_t a, int16_t b) {
    return _mm_madd_epi16(pairs, _mm_set1_epi32(TwoWords(a, b)));
}

// The means of four columns or rows from their frequencies 0 and 4, 1 and 5, 2 and 6, 3 and 7 side by side.
template <int kShift, int kBits>
inline void Means(__m128i p04, __m128i p15, __m128i p26, __m128i p37, __m128i* out) {
    const auto odd = [&](const int16_t* w) {
        return _mm_add_epi32(Weighed(p15, w[1], w[5]), Weighed(p37, w[3], w[7]));
    };
    const __m128i steady = _mm_add_epi32(Weighed(p04, kPairMeans[0][0], 0), _mm_set1_epi32(1 << (kBits - 1)));
    if constexpr (kShift == 1) {
        const __m128i two = Weighed(p26, kPairMeans[0][2], kPairMeans[0][6]);
        const __m128i outer = _mm_add_epi32(steady, two), inner = _mm_sub_epi32(steady, two), a = odd(kPairMeans[0]),
                      b = odd(kPairMeans[1]);
        out[0] = _mm_srai_epi32(_mm_add_epi32(outer, a), kBits);
        out[1] = _mm_srai_epi32(_mm_add_epi32(inner, b), kBits);
        out[2] = _mm_srai_epi32(_mm_sub_epi32(inner, b), kBits);
        out[3] = _mm_srai_epi32(_mm_sub_epi32(outer, a), kBits);
    } else {
        const __m128i a = odd(kFourMeans);
        out[0] = _mm_srai_epi32(_mm_add_epi32(steady, a), kBits);
        out[1] = _mm_srai_epi32(_mm_sub_epi32(steady, a), kBits);
    }
}

inline void StoreTwo(uint8_t* out, int samples) { std::memcpy(out, &samples, 2); }
inline __m128i ToSamples(__m128i a, __m128i b) { return _mm_add_epi16(_mm_packs_epi32(a, b), _mm_set1_epi16(128)); }

// Along the rows of what the first pass left, `rows` with 8 frequencies each.
template <int kShift>
inline void MeansAlong(const __m128i* rows, uint8_t* out, size_t stride) {
    __m128i sums[4];
    if constexpr (kShift == 1) {
        const __m128i ab0 = _mm_unpacklo_epi16(rows[0], rows[1]), ab4 = _mm_unpackhi_epi16(rows[0], rows[1]);
        const __m128i cd0 = _mm_unpacklo_epi16(rows[2], rows[3]), cd4 = _mm_unpackhi_epi16(rows[2], rows[3]);
        const __m128i f01 = _mm_unpacklo_epi32(ab0, cd0), f23 = _mm_unpackhi_epi32(ab0, cd0);
        const __m128i f45 = _mm_unpacklo_epi32(ab4, cd4), f67 = _mm_unpackhi_epi32(ab4, cd4);
        Means<1, kSecondShift>(_mm_unpacklo_epi16(f01, f45), _mm_unpackhi_epi16(f01, f45), _mm_unpacklo_epi16(f23, f67),
                               _mm_unpackhi_epi16(f23, f67), sums);
        // Columns of four samples, turned into rows.
        const __m128i columns = _mm_packus_epi16(ToSamples(sums[0], sums[1]), ToSamples(sums[2], sums[3]));
        const __m128i half = _mm_unpacklo_epi8(columns, _mm_srli_si128(columns, 8));   // columns 0 and 2, 1 and 3
        __m128i samples = _mm_unpacklo_epi8(half, _mm_srli_si128(half, 8));
        for (size_t y = 0; y < 4; y++, samples = _mm_srli_si128(samples, 4)) Store32(out + y * stride, samples);
    } else {
        const __m128i f0 = _mm_unpacklo_epi16(rows[0], rows[1]), f4 = _mm_unpackhi_epi16(rows[0], rows[1]);
        const __m128i p0415 = _mm_unpacklo_epi16(f0, f4), p2637 = _mm_unpackhi_epi16(f0, f4);
        Means<2, kSecondShift>(p0415, _mm_srli_si128(p0415, 8), p2637, _mm_srli_si128(p2637, 8), sums);
        const __m128i words = ToSamples(_mm_unpacklo_epi32(sums[0], sums[1]), sums[0]),
                      columns = _mm_packus_epi16(words, words);
        StoreTwo(out, _mm_cvtsi128_si32(columns));
        StoreTwo(out + stride, _mm_cvtsi128_si32(columns) >> 16);
    }
}

template <int kShift>
void ReduceBlockBy(const int16_t* coefficients, uint8_t* out, size_t stride) {
    __m128i in[8], left[4], right[4], rows[4];
    for (int i = 0; i < 8; i++) in[i] = Load(coefficients + 8 * i);
    Means<kShift, kFirstShift>(_mm_unpacklo_epi16(in[0], in[4]), _mm_unpacklo_epi16(in[1], in[5]),
                               _mm_unpacklo_epi16(in[2], in[6]), _mm_unpacklo_epi16(in[3], in[7]), left);
    Means<kShift, kFirstShift>(_mm_unpackhi_epi16(in[0], in[4]), _mm_unpackhi_epi16(in[1], in[5]),
                               _mm_unpackhi_epi16(in[2], in[6]), _mm_unpackhi_epi16(in[3], in[7]), right);
    for (int y = 0; y < 8 >> kShift; y++) rows[y] = _mm_packs_epi32(left[y], right[y]);
    MeansAlong<kShift>(rows, out, stride);
}

void ReduceBlockSse2(const int16_t* coefficients, uint8_t* out, size_t stride, int shift) {
    if (shift == 1) {
        ReduceBlockBy<1>(coefficients, out, stride);
    } else {
        ReduceBlockBy<2>(coefficients, out, stride);
    }
}

// Rows `a` and `b` of the block side by side, columns 0 to 3 in the lower lane.
RGUI_AVX2 inline __m256i SideBySide(const int16_t* coefficients, int a, int b) {
    const __m128i first = Load(coefficients + 8 * a), second = Load(coefficients + 8 * b);
    return _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_unpacklo_epi16(first, second)),
                                   _mm_unpackhi_epi16(first, second), 1);
}

RGUI_AVX2 inline __m256i Weighed256(__m256i pairs, int16_t a, int16_t b) {
    return _mm256_madd_epi16(pairs, _mm256_set1_epi32(TwoWords(a, b)));
}

// Two vectors of doublewords after the first pass, each the eight columns of a row, as those rows one after the other.
RGUI_AVX2 inline __m256i TwoRows(__m256i a, __m256i b) {
    return _mm256_permute4x64_epi64(
        _mm256_packs_epi32(_mm256_srai_epi32(a, kFirstShift), _mm256_srai_epi32(b, kFirstShift)), 0xD8);
}

// Frequencies 1 3 5 7 0 4 2 6 with the weights of one mean: added in fours they are its odd part and its even one.
RGUI_AVX2 inline __m256i WeighedAlong(__m256i frequencies, const int16_t* w) {
    return _mm256_madd_epi16(
        frequencies, _mm256_broadcastsi128_si256(_mm_setr_epi16(w[1], w[3], w[5], w[7], w[0], w[4], w[2], w[6])));
}

// The four means along each of two rows, with kPairMeans; with kFourMeans in both `first` and `second` the two means,
// twice.
RGUI_AVX2 inline __m256i MeansAlong256(__m256i rows, const int16_t* first, const int16_t* second) {
    const __m256i order = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(2, 3, 6, 7, 10, 11, 14, 15, 0, 1, 8, 9, 4, 5, 12, 13));
    const __m256i half = _mm256_set1_epi32(1 << (kSecondShift - 1)),
                  signs = _mm256_broadcastsi128_si256(_mm_setr_epi32(1, 1, -1, -1));
    const __m256i frequencies = _mm256_shuffle_epi8(rows, order);
    const __m256i parts = _mm256_hadd_epi32(WeighedAlong(frequencies, first), WeighedAlong(frequencies, second));
    const __m256i odd = _mm256_sign_epi32(_mm256_shuffle_epi32(parts, 0x28), signs),
                  even = _mm256_shuffle_epi32(parts, 0x7D);
    return _mm256_srai_epi32(_mm256_add_epi32(_mm256_add_epi32(even, odd), half), kSecondShift);
}

// Down all eight columns at once, then along two rows at once.
RGUI_AVX2 void ReduceBlockAvx2(const int16_t* coefficients, uint8_t* out, size_t stride, int shift) {
    const __m256i p15 = SideBySide(coefficients, 1, 5), p37 = SideBySide(coefficients, 3, 7);
    const __m256i steady = _mm256_add_epi32(Weighed256(SideBySide(coefficients, 0, 4), kPairMeans[0][0], 0),
                                            _mm256_set1_epi32(1 << (kFirstShift - 1)));
    if (shift == 2) {
        const __m256i odd = _mm256_add_epi32(Weighed256(p15, kFourMeans[1], kFourMeans[5]),
                                             Weighed256(p37, kFourMeans[3], kFourMeans[7]));
        const __m256i sums = MeansAlong256(TwoRows(_mm256_add_epi32(steady, odd), _mm256_sub_epi32(steady, odd)),
                                           kFourMeans, kFourMeans);
        // First, first, second, second.
        const __m256i samples = _mm256_add_epi16(_mm256_packs_epi32(_mm256_shuffle_epi32(sums, 0x08), sums),
                                                 _mm256_set1_epi16(128));
        const __m256i bytes = _mm256_packus_epi16(samples, samples);
        StoreTwo(out, _mm_cvtsi128_si32(_mm256_castsi256_si128(bytes)));
        StoreTwo(out + stride, _mm_cvtsi128_si32(_mm256_extracti128_si256(bytes, 1)));
        return;
    }
    const __m256i two = Weighed256(SideBySide(coefficients, 2, 6), kPairMeans[0][2], kPairMeans[0][6]);
    const __m256i outer = _mm256_add_epi32(steady, two), inner = _mm256_sub_epi32(steady, two);
    const __m256i a = _mm256_add_epi32(Weighed256(p15, kPairMeans[0][1], kPairMeans[0][5]),
                                       Weighed256(p37, kPairMeans[0][3], kPairMeans[0][7]));
    const __m256i b = _mm256_add_epi32(Weighed256(p15, kPairMeans[1][1], kPairMeans[1][5]),
                                       Weighed256(p37, kPairMeans[1][3], kPairMeans[1][7]));
    const __m256i top = MeansAlong256(TwoRows(_mm256_add_epi32(outer, a), _mm256_add_epi32(inner, b)), kPairMeans[0],
                                      kPairMeans[1]);
    const __m256i low = MeansAlong256(TwoRows(_mm256_sub_epi32(inner, b), _mm256_sub_epi32(outer, a)), kPairMeans[0],
                                      kPairMeans[1]);
    // Rows 0 and 2 in the lower lane, 1 and 3 in the upper.
    const __m256i samples = _mm256_add_epi16(_mm256_packs_epi32(top, low), _mm256_set1_epi16(128));
    const __m256i bytes = _mm256_packus_epi16(samples, samples);
    const __m128i even = _mm256_castsi256_si128(bytes), odd = _mm256_extracti128_si256(bytes, 1);
    Store32(out, even);
    Store32(out + stride, odd);
    Store32(out + 2 * stride, _mm_srli_si128(even, 4));
    Store32(out + 3 * stride, _mm_srli_si128(odd, 4));
}

// ---- addLeft ----

void AddLeftScalar(uint8_t* row, size_t size, size_t distance) {
    for (size_t i = distance; i < size; i++) row[i] = static_cast<uint8_t>(row[i] + row[i - distance]);
}

// Every byte with those kDistance, 2 kDistance, ... before it: their sums, or their bits together.
template <int kDistance>
inline __m128i SumsBefore(__m128i v) {
    if constexpr (kDistance < 16) {
        return SumsBefore<2 * kDistance>(_mm_add_epi8(v, _mm_slli_si128(v, kDistance)));
    } else {
        return v;
    }
}
template <int kDistance>
inline __m128i Repeated(__m128i v) {
    if constexpr (kDistance < 16) {
        return Repeated<2 * kDistance>(_mm_or_si128(v, _mm_slli_si128(v, kDistance)));
    } else {
        return v;
    }
}

// In steps of whole pixels, 16 bytes or 12: the sums in a step, and the last pixel before it added to all.
template <int kDistance, int kStep>
void AddLeftSteps(uint8_t* row, size_t size) {
    size_t i = 0;
    __m128i before = _mm_setzero_si128();
    for (; i + 16 <= size; i += kStep) {
        const __m128i v = _mm_add_epi8(SumsBefore<kDistance>(Load(row + i)), before);
        before = Repeated<kDistance>(_mm_srli_si128(_mm_slli_si128(v, 16 - kStep), 16 - kDistance));
        StoreHalf(row + i, v);
        if (kStep == 16) {
            StoreHalf(row + i + 8, _mm_srli_si128(v, 8));
        } else {
            Store32(row + i + 8, _mm_srli_si128(v, 8));
        }
    }
    const size_t from = i < kDistance ? 0 : i - kDistance;
    AddLeftScalar(row + from, size - from, kDistance);
}

void AddLeftSse2(uint8_t* row, size_t size, size_t distance) {
    switch (distance) {
        case 1: return AddLeftSteps<1, 16>(row, size);
        case 3: return AddLeftSteps<3, 12>(row, size);
        case 4: return AddLeftSteps<4, 16>(row, size);
        default: return AddLeftScalar(row, size, distance);
    }
}

} // namespace

const ImageKernels kImageScalar{BitsToPixelsScalar,  CountBitsScalar,      MeanOfFourScalar,       AddPixelsScalar,
                                MeanPixelsScalar,    GrayToPixelsScalar,   UnpackSamplesScalar,    InvertSamplesScalar,
                                ClearKeyedScalar,    PremultiplyScalar,    PremultiplyMatteScalar, CommonBitsScalar,
                                DoubleSamplesScalar, InterleaveInksScalar, InvertedInksScalar,     PlanesToPixelsScalar,
                                MultiplyInksScalar,  PixelsToRgbScalar,    DequantizeScalar,       ReduceBlockScalar,
                                AddLeftScalar};
const ImageKernels kImageSse2{BitsToPixelsSse2, CountBitsSse2, MeanOfFourSse2, AddPixelsSse2,     MeanPixelsSse2,
                              GrayToPixelsSse2, UnpackSamplesSse2,    InvertSamplesSse2, ClearKeyedSse2,
                              PremultiplySse2,  PremultiplyMatteSse2, CommonBitsSse2,    DoubleSamplesSse2,
                              InterleaveInksSse2, InvertedInksSse2,   PlanesToPixelsSse2, MultiplyInksSse2,
                              PixelsToRgbSse2,  DequantizeSse2,       ReduceBlockSse2,   AddLeftSse2};
const ImageKernels kImageAvx2{BitsToPixelsAvx2, CountBitsAvx2, MeanOfFourAvx2, AddPixelsAvx2,     MeanPixelsAvx2,
                              GrayToPixelsAvx2, UnpackSamplesAvx2,    InvertSamplesAvx2, ClearKeyedAvx2,
                              PremultiplyAvx2,  PremultiplyMatteAvx2, CommonBitsAvx2,    DoubleSamplesAvx2,
                              InterleaveInksAvx2, InvertedInksAvx2,   PlanesToPixelsAvx2, MultiplyInksAvx2,
                              PixelsToRgbAvx2,  DequantizeAvx2,       ReduceBlockAvx2,   AddLeftSse2};

} // namespace rgui::gfx
