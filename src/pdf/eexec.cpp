// SPDX-License-Identifier: Apache-2.0
// Modulo 2^16 a key is linear in the key and the bytes before it: with C = kMultiply, the key i bytes on is
// C^i key + C^i b0 + C^(i-1) b1 + ... + C b(i-1) and a constant. So the keys of a block come from its first, what
// the bytes add from a running sum in which each step is worth C times less.
#include "pdf/eexec.h"

#include "gfx/kernels.h"

#include <immintrin.h>
#include <string_view>

namespace rgui::pdf {
namespace {

struct CipherSteps {
    uint16_t powers[17] = {1};  // C^i
    uint16_t sums[17] = {};     // the constant after i bytes
    constexpr CipherSteps() {
        for (size_t i = 0; i < 16; i++) {
            powers[i + 1] = static_cast<uint16_t>(powers[i] * Type1Cipher::kMultiply);
            sums[i + 1] = static_cast<uint16_t>(sums[i] * Type1Cipher::kMultiply + Type1Cipher::kAdd);
        }
    }
};
constexpr CipherSteps kSteps;

// The key after a block of `n` bytes that began with `key` and added `sum`.
uint16_t KeyAfter(size_t n, uint16_t key, int sum) {
    return static_cast<uint16_t>(uint32_t(key) * kSteps.powers[n] + kSteps.sums[n] + static_cast<uint32_t>(sum));
}

} // namespace

void UndoCipherScalar(uint8_t* text, size_t n, uint16_t key) {
    Type1Cipher cipher(key);
    for (size_t i = 0; i < n; i++) text[i] = cipher.Decrypt(text[i]);
}

void UndoCipherSse2(uint8_t* text, size_t n, uint16_t key) {
    const auto load = [](const uint16_t* from) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(from)); };
    const auto times = [](__m128i v, int power) {
        return _mm_mullo_epi16(v, _mm_set1_epi16(static_cast<short>(kSteps.powers[power])));
    };
    const __m128i powers = load(kSteps.powers), constants = load(kSteps.sums), zero = _mm_setzero_si128();
    for (; n >= 8; n -= 8, text += 8) {
        __m128i* const place = reinterpret_cast<__m128i*>(text);
        const __m128i bytes = _mm_loadl_epi64(place);
        __m128i sum = times(_mm_unpacklo_epi8(bytes, zero), 1);
        sum = _mm_add_epi16(sum, times(_mm_slli_si128(sum, 2), 1));
        sum = _mm_add_epi16(sum, times(_mm_slli_si128(sum, 4), 2));
        sum = _mm_add_epi16(sum, times(_mm_slli_si128(sum, 8), 4));
        const __m128i first = _mm_mullo_epi16(_mm_set1_epi16(static_cast<short>(key)), powers);
        const __m128i keys = _mm_add_epi16(_mm_add_epi16(first, constants), _mm_slli_si128(sum, 2));
        _mm_storel_epi64(place, _mm_xor_si128(bytes, _mm_packus_epi16(_mm_srli_epi16(keys, 8), zero)));
        key = KeyAfter(8, key, _mm_extract_epi16(sum, 7));
    }
    UndoCipherScalar(text, n, key);
}

__attribute__((target("avx2"))) void UndoCipherAvx2(uint8_t* text, size_t n, uint16_t key) {
    const __m256i powers = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(kSteps.powers));
    const __m256i constants = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(kSteps.sums));
    const __m256i one = _mm256_set1_epi16(static_cast<short>(kSteps.powers[1]));
    const __m256i two = _mm256_set1_epi16(static_cast<short>(kSteps.powers[2]));
    const __m256i four = _mm256_set1_epi16(static_cast<short>(kSteps.powers[4]));
    // C to C^8 in the high half: what the last sum of the low half is worth there.
    const __m128i steps = _mm_loadu_si128(reinterpret_cast<const __m128i*>(kSteps.powers + 1));
    const __m256i across = _mm256_inserti128_si256(_mm256_setzero_si256(), steps, 1);
    const __m256i last = _mm256_set1_epi16(0x0F0E);
    for (; n >= 16; n -= 16, text += 16) {
        __m128i* const place = reinterpret_cast<__m128i*>(text);
        const __m128i bytes = _mm_loadu_si128(place);
        __m256i sum = _mm256_mullo_epi16(_mm256_cvtepu8_epi16(bytes), one);
        sum = _mm256_add_epi16(sum, _mm256_mullo_epi16(_mm256_slli_si256(sum, 2), one));
        sum = _mm256_add_epi16(sum, _mm256_mullo_epi16(_mm256_slli_si256(sum, 4), two));
        sum = _mm256_add_epi16(sum, _mm256_mullo_epi16(_mm256_slli_si256(sum, 8), four));
        // The low half in the high one, zeros in the low.
        const __m256i low = _mm256_permute2x128_si256(sum, sum, 0x08);
        sum = _mm256_add_epi16(sum, _mm256_mullo_epi16(_mm256_shuffle_epi8(low, last), across));
        const __m256i before = _mm256_alignr_epi8(sum, low, 14);
        const __m256i first = _mm256_mullo_epi16(_mm256_set1_epi16(static_cast<short>(key)), powers);
        const __m256i keys = _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(first, constants), before), 8);
        const __m128i mask = _mm_packus_epi16(_mm256_castsi256_si128(keys), _mm256_extracti128_si256(keys, 1));
        _mm_storeu_si128(place, _mm_xor_si128(bytes, mask));
        key = KeyAfter(16, key, _mm256_extract_epi16(sum, 15));
    }
    UndoCipherScalar(text, n, key);
}

void UndoCipher(uint8_t* text, size_t n, uint16_t key) {
    static const auto best = std::string_view(gfx::ActiveKernels().isa) == "avx2" ? UndoCipherAvx2 : UndoCipherSse2;
    best(text, n, key);
}

} // namespace rgui::pdf
