// SPDX-License-Identifier: Apache-2.0
// The kernels of transparency groups (definitions in kernels_blend.h): the C++ references, then SSE2, and
// AVX2 compiled for its functions alone, from the one text of kernels_blend_rows.h.
#include "gfx/kernels_blend.h"

#include "common/exact_math.h"
#include "gfx/kernels.h"
#include "gfx/simd.h"
#include "gfx/surface.h"

#include <algorithm>
#include <cstring>

namespace rgui::gfx {
namespace {

// ---- C++ -----------------------------------------------------------------------------

inline uint32_t Over255(uint32_t t) {
    t = (t + 128) & 0xFFFF;
    return t * 257 >> 16;
}

// B of the modes in whole numbers.
uint32_t InWords(BlendMode mode, uint32_t d, uint32_t s, uint32_t da, uint32_t sa, bool alpha) {
    const uint32_t one = s * da, other = d * sa, both = s * d;
    const uint32_t dark = 2 * both, bright = sa * da - 2 * ((da - d) * (sa - s));
    switch (mode) {
        case BlendMode::Multiply: return both;
        case BlendMode::Screen: return one + other - both;
        case BlendMode::Darken: return std::min(one, other);
        case BlendMode::Lighten: return std::max(one, other);
        case BlendMode::HardLight: return 2 * s > sa ? bright : dark;
        case BlendMode::Overlay: return 2 * d > da ? bright : dark;
        case BlendMode::Difference: return one + other - (alpha ? both : 2 * std::min(one, other));
        case BlendMode::Exclusion: return one + other - (alpha ? both : 2 * both);
        default: return one;
    }
}

float Root(float v) {
    return static_cast<float>(RayoMd::ExactMath::Sqrt(static_cast<double>(v)));  // which is the root in floats
}

// B of the modes in floats. Every operation is rounded, in this order.
float InFloats(BlendMode mode, float d, float s, float da, float sa) {
    const float full = sa * da;
    if (mode == BlendMode::ColorDodge) {
        if (d <= 0) return 0;
        const float rest = sa - s;
        return rest <= 0 ? full : std::min(d * (sa * sa) / std::max(rest, 1.0f), full);
    }
    if (mode == BlendMode::ColorBurn) {
        const float rest = da - d;
        if (rest <= 0) return full;
        return s <= 0 ? 0 : full - std::min(rest * (sa * sa) / std::max(s, 1.0f), full);
    }
    const float under = d / std::max(da, 1.0f), over = s / std::max(sa, 1.0f), twice = (over + over) - 1;  // SoftLight
    if (twice <= 0) return full * (under + twice * (under * (1 - under)));
    const float curve = under <= 0.25f ? ((16 * under - 12) * under + 4) * under : Root(under);
    return full * (under + twice * (curve - under));
}

template <BlendMode kMode>
void ModeRow(uint32_t* dst, const uint32_t* src, size_t n) {
    constexpr bool kFloats = kMode == BlendMode::ColorDodge || kMode == BlendMode::ColorBurn || kMode == BlendMode::SoftLight;
    for (size_t i = 0; i < n; i++) {
        const uint32_t sa = src[i] >> 24, da = dst[i] >> 24;
        uint32_t out = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            const uint32_t s = src[i] >> shift & 255, d = dst[i] >> shift & 255;
            const uint32_t outside = s * (255 - da) + d * (255 - sa);
            uint32_t value;
            if (kFloats) {
                const float b = InFloats(kMode, static_cast<float>(d), static_cast<float>(s), static_cast<float>(da),
                                         static_cast<float>(sa));
                const int whole = static_cast<int>((static_cast<float>(outside) + b) * (1.0f / 255) + 0.5f);
                value = static_cast<uint32_t>(std::clamp(whole, 0, 255));
            } else {
                value = std::min(Over255(outside + InWords(kMode, d, s, da, sa, shift == 24)), 255u);
            }
            out |= value << shift;
        }
        dst[i] = out;
    }
}

// ---- the modes that take the channels together (ISO 32000-1 section 11.3.5.3)

struct Color3 {
    float c[3];  // blue, green, red
};

float Lum(const Color3& v) { return 0.3f * v.c[2] + 0.59f * v.c[1] + 0.11f * v.c[0]; }
float Sat(const Color3& v) {
    return std::max({v.c[0], v.c[1], v.c[2]}) - std::min({v.c[0], v.c[1], v.c[2]});
}

// `v` with the luminosity `l`, brought back into [0, 1] around it.
Color3 SetLum(Color3 v, float l) {
    const float by = l - Lum(v);
    for (float& c : v.c) c += by;
    const float least = std::min({v.c[0], v.c[1], v.c[2]}), most = std::max({v.c[0], v.c[1], v.c[2]});
    for (float& c : v.c) {
        if (least < 0) c = l + (c - l) * l / (l - least);
        if (most > 1) c = l + (c - l) * (1 - l) / (most - l);
    }
    return v;
}

Color3 SetSat(Color3 v, float s) {
    const float least = std::min({v.c[0], v.c[1], v.c[2]}), range = Sat(v);
    for (float& c : v.c) c = range > 0 ? (c - least) * s / range : 0;
    return v;
}

template <BlendMode kMode>
void TogetherRow(uint32_t* dst, const uint32_t* src, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const uint32_t sa = src[i] >> 24, da = dst[i] >> 24;
        if (sa == 0 && src[i] == 0) continue;
        Color3 s, d;
        for (int c = 0; c < 3; c++) {
            s.c[c] = std::min(static_cast<float>(src[i] >> 8 * c & 255) / static_cast<float>(std::max(sa, 1u)), 1.0f);
            d.c[c] = std::min(static_cast<float>(dst[i] >> 8 * c & 255) / static_cast<float>(std::max(da, 1u)), 1.0f);
        }
        const Color3 b = kMode == BlendMode::Hue          ? SetLum(SetSat(s, Sat(d)), Lum(d))
                         : kMode == BlendMode::Saturation ? SetLum(SetSat(d, Sat(s)), Lum(d))
                         : kMode == BlendMode::Color      ? SetLum(s, Lum(d))
                                                          : SetLum(d, Lum(s));
        const uint32_t alpha = Over255(255 * (sa + da) - sa * da);
        uint32_t out = alpha << 24;
        for (int c = 0; c < 3; c++) {
            const uint32_t outside = (src[i] >> 8 * c & 255) * (255 - da) + (dst[i] >> 8 * c & 255) * (255 - sa);
            const float value = (static_cast<float>(outside) + static_cast<float>(sa * da) * b.c[c]) * (1.0f / 255) + 0.5f;
            out |= std::min(static_cast<uint32_t>(std::max(value, 0.0f)), alpha) << 8 * c;
        }
        dst[i] = out;
    }
}

void BetweenScalar(uint32_t* dst, const uint32_t* src, const uint8_t* share, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint32_t out = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            out |= Over255((dst[i] >> shift & 255) * (255u - share[i]) + (src[i] >> shift & 255) * share[i]) << shift;
        }
        dst[i] = out;
    }
}

void ScaleScalar(uint32_t* out, const uint32_t* src, const uint8_t* share, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint32_t scaled = 0;
        for (int shift = 0; shift < 32; shift += 8) scaled |= Mul255(src[i] >> shift & 255, share[i]) << shift;
        out[i] = scaled;
    }
}

void LuminosityScalar(uint8_t* out, const uint32_t* src, uint32_t ground, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const auto channel = [&](int shift) {
            return ((src[i] >> shift & 255) + Mul255(ground >> shift & 255, 255 - (src[i] >> 24))) & 255;
        };
        out[i] = static_cast<uint8_t>((77 * channel(16) + 151 * channel(8) + 28 * channel(0) + 128) >> 8);
    }
}

// ---- SSE2 ----------------------------------------------------------------------------

namespace sse2 {

#define RGUI_ISA
using Words = __m128i;   // of two pixels, or pixels of 8 bits a channel
using Dwords = __m128i;
using Floats = __m128;
constexpr size_t kStep = 4;

inline Words Load(const uint32_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }
inline void Store(uint32_t* p, Words v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v); }
inline Words One(uint32_t p) { return _mm_cvtsi32_si128(static_cast<int>(p)); }
inline uint32_t First(Words v) { return static_cast<uint32_t>(_mm_cvtsi128_si32(v)); }
inline Words EachPixel(uint32_t p) { return _mm_set1_epi32(static_cast<int>(p)); }
inline Words Low(Words v) { return _mm_unpacklo_epi8(v, _mm_setzero_si128()); }
inline Words High(Words v) { return _mm_unpackhi_epi8(v, _mm_setzero_si128()); }
inline Words Pack(Words low, Words high) { return _mm_packus_epi16(low, high); }
inline Words All(int v) { return _mm_set1_epi16(static_cast<short>(v)); }
inline Words Add(Words a, Words b) { return _mm_add_epi16(a, b); }
inline Words Sub(Words a, Words b) { return _mm_sub_epi16(a, b); }
inline Words Mul(Words a, Words b) { return _mm_mullo_epi16(a, b); }
inline Words Twice(Words a) { return _mm_add_epi16(a, a); }
inline Words Both(Words a, Words b) { return _mm_and_si128(a, b); }
inline Words Greater(Words a, Words b) { return _mm_cmpgt_epi16(a, b); }
inline Words Choose(Words which, Words yes, Words no) {
    return _mm_or_si128(_mm_and_si128(which, yes), _mm_andnot_si128(which, no));
}
// Of unsigned words.
inline Words Least(Words a, Words b) { return _mm_sub_epi16(a, _mm_subs_epu16(a, b)); }
inline Words Most(Words a, Words b) { return _mm_add_epi16(b, _mm_subs_epu16(a, b)); }
inline Words Over255(Words t) { return _mm_mulhi_epu16(_mm_add_epi16(t, All(128)), All(257)); }
inline Words Alphas(Words v) { return _mm_shufflehi_epi16(_mm_shufflelo_epi16(v, 0xFF), 0xFF); }
inline Words OfAlpha() { return _mm_set1_epi64x(static_cast<int64_t>(0xFFFF000000000000)); }
// Four bytes, each over the four of a pixel.
inline Words Spread(const uint8_t* share) {
    int32_t four;
    std::memcpy(&four, share, 4);
    const __m128i two = _mm_unpacklo_epi8(_mm_cvtsi32_si128(four), _mm_cvtsi32_si128(four));
    return _mm_unpacklo_epi16(two, two);
}

inline Dwords LowDwords(Words v) { return _mm_unpacklo_epi16(v, _mm_setzero_si128()); }
inline Dwords HighDwords(Words v) { return _mm_unpackhi_epi16(v, _mm_setzero_si128()); }
inline Words PackDwords(Dwords low, Dwords high) { return _mm_packs_epi32(low, high); }
// The sum of each pixel's four products, of the pixels of `low` and those of `high`; and it over 256, rounded.
inline Dwords SumOfFours(Words low, Words high, Words weights) {
    const __m128 a = _mm_castsi128_ps(_mm_madd_epi16(low, weights)), b = _mm_castsi128_ps(_mm_madd_epi16(high, weights));
    return _mm_add_epi32(_mm_castps_si128(_mm_shuffle_ps(a, b, 0x88)), _mm_castps_si128(_mm_shuffle_ps(a, b, 0xDD)));
}
inline Dwords Upper(Dwords v) { return _mm_srli_epi32(_mm_add_epi32(v, _mm_set1_epi32(128)), 8); }
inline void StoreBytes(uint8_t* out, Dwords v) {
    const __m128i words = _mm_packs_epi32(v, v);
    const uint32_t bytes = First(_mm_packus_epi16(words, words));
    std::memcpy(out, &bytes, 4);
}

inline Floats ToFloats(Dwords v) { return _mm_cvtepi32_ps(v); }
inline Dwords ToWhole(Floats v) { return _mm_cvttps_epi32(v); }
inline Floats AllOf(float v) { return _mm_set1_ps(v); }
inline Floats AlphasOf(Floats v) { return _mm_shuffle_ps(v, v, 0xFF); }
inline Floats AddOf(Floats a, Floats b) { return _mm_add_ps(a, b); }
inline Floats SubOf(Floats a, Floats b) { return _mm_sub_ps(a, b); }
inline Floats MulOf(Floats a, Floats b) { return _mm_mul_ps(a, b); }
inline Floats DivOf(Floats a, Floats b) { return _mm_div_ps(a, b); }
inline Floats RootOf(Floats a) { return _mm_sqrt_ps(a); }
inline Floats LeastOf(Floats a, Floats b) { return _mm_min_ps(a, b); }
inline Floats MostOf(Floats a, Floats b) { return _mm_max_ps(a, b); }
inline Floats LessEqual(Floats a, Floats b) { return _mm_cmple_ps(a, b); }
inline Floats Unless(Floats which, Floats v) { return _mm_andnot_ps(which, v); }
inline Floats ChooseOf(Floats which, Floats yes, Floats no) {
    return _mm_or_ps(_mm_and_ps(which, yes), _mm_andnot_ps(which, no));
}

#include "gfx/kernels_blend_rows.h"
#undef RGUI_ISA

} // namespace sse2

// ---- AVX2 ----------------------------------------------------------------------------

namespace avx2 {

#define RGUI_ISA RGUI_AVX2
// The unpacks and packs work within each half of a register, so that pixels come back where they were.
using Words = __m256i;
using Dwords = __m256i;
using Floats = __m256;
constexpr size_t kStep = 8;

RGUI_ISA inline Words Load(const uint32_t* p) { return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)); }
RGUI_ISA inline void Store(uint32_t* p, Words v) { _mm256_storeu_si256(reinterpret_cast<__m256i*>(p), v); }
RGUI_ISA inline Words One(uint32_t p) { return _mm256_castsi128_si256(_mm_cvtsi32_si128(static_cast<int>(p))); }
RGUI_ISA inline uint32_t First(Words v) { return static_cast<uint32_t>(_mm_cvtsi128_si32(_mm256_castsi256_si128(v))); }
RGUI_ISA inline Words EachPixel(uint32_t p) { return _mm256_set1_epi32(static_cast<int>(p)); }
RGUI_ISA inline Words Low(Words v) { return _mm256_unpacklo_epi8(v, _mm256_setzero_si256()); }
RGUI_ISA inline Words High(Words v) { return _mm256_unpackhi_epi8(v, _mm256_setzero_si256()); }
RGUI_ISA inline Words Pack(Words low, Words high) { return _mm256_packus_epi16(low, high); }
RGUI_ISA inline Words All(int v) { return _mm256_set1_epi16(static_cast<short>(v)); }
RGUI_ISA inline Words Add(Words a, Words b) { return _mm256_add_epi16(a, b); }
RGUI_ISA inline Words Sub(Words a, Words b) { return _mm256_sub_epi16(a, b); }
RGUI_ISA inline Words Mul(Words a, Words b) { return _mm256_mullo_epi16(a, b); }
RGUI_ISA inline Words Twice(Words a) { return _mm256_add_epi16(a, a); }
RGUI_ISA inline Words Both(Words a, Words b) { return _mm256_and_si256(a, b); }
RGUI_ISA inline Words Greater(Words a, Words b) { return _mm256_cmpgt_epi16(a, b); }
RGUI_ISA inline Words Choose(Words which, Words yes, Words no) { return _mm256_blendv_epi8(no, yes, which); }
RGUI_ISA inline Words Least(Words a, Words b) { return _mm256_min_epu16(a, b); }
RGUI_ISA inline Words Most(Words a, Words b) { return _mm256_max_epu16(a, b); }
RGUI_ISA inline Words Over255(Words t) { return _mm256_mulhi_epu16(_mm256_add_epi16(t, All(128)), All(257)); }
RGUI_ISA inline Words Alphas(Words v) { return _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(v, 0xFF), 0xFF); }
RGUI_ISA inline Words OfAlpha() { return _mm256_set1_epi64x(static_cast<int64_t>(0xFFFF000000000000)); }
RGUI_ISA inline Words Spread(const uint8_t* share) {
    int64_t eight;
    std::memcpy(&eight, share, 8);
    const __m256i order = _mm256_setr_epi8(0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3,  //
                                           4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7);
    return _mm256_shuffle_epi8(_mm256_set1_epi64x(eight), order);
}

RGUI_ISA inline Dwords LowDwords(Words v) { return _mm256_unpacklo_epi16(v, _mm256_setzero_si256()); }
RGUI_ISA inline Dwords HighDwords(Words v) { return _mm256_unpackhi_epi16(v, _mm256_setzero_si256()); }
RGUI_ISA inline Words PackDwords(Dwords low, Dwords high) { return _mm256_packs_epi32(low, high); }
RGUI_ISA inline Dwords SumOfFours(Words low, Words high, Words weights) {
    return _mm256_shuffle_epi32(_mm256_hadd_epi32(_mm256_madd_epi16(low, weights), _mm256_madd_epi16(high, weights)), 0xE4);
}
RGUI_ISA inline Dwords Upper(Dwords v) { return _mm256_srli_epi32(_mm256_add_epi32(v, _mm256_set1_epi32(128)), 8); }
RGUI_ISA inline void StoreBytes(uint8_t* out, Dwords v) {
    const __m256i words = _mm256_packs_epi32(v, v), bytes = _mm256_packus_epi16(words, words);
    const uint32_t low = First(bytes), high = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm256_extracti128_si256(bytes, 1)));
    std::memcpy(out, &low, 4);
    std::memcpy(out + 4, &high, 4);
}

RGUI_ISA inline Floats ToFloats(Dwords v) { return _mm256_cvtepi32_ps(v); }
RGUI_ISA inline Dwords ToWhole(Floats v) { return _mm256_cvttps_epi32(v); }
RGUI_ISA inline Floats AllOf(float v) { return _mm256_set1_ps(v); }
RGUI_ISA inline Floats AlphasOf(Floats v) { return _mm256_shuffle_ps(v, v, 0xFF); }
RGUI_ISA inline Floats AddOf(Floats a, Floats b) { return _mm256_add_ps(a, b); }
RGUI_ISA inline Floats SubOf(Floats a, Floats b) { return _mm256_sub_ps(a, b); }
RGUI_ISA inline Floats MulOf(Floats a, Floats b) { return _mm256_mul_ps(a, b); }
RGUI_ISA inline Floats DivOf(Floats a, Floats b) { return _mm256_div_ps(a, b); }
RGUI_ISA inline Floats RootOf(Floats a) { return _mm256_sqrt_ps(a); }
RGUI_ISA inline Floats LeastOf(Floats a, Floats b) { return _mm256_min_ps(a, b); }
RGUI_ISA inline Floats MostOf(Floats a, Floats b) { return _mm256_max_ps(a, b); }
RGUI_ISA inline Floats LessEqual(Floats a, Floats b) { return _mm256_cmp_ps(a, b, _CMP_LE_OS); }
RGUI_ISA inline Floats Unless(Floats which, Floats v) { return _mm256_andnot_ps(which, v); }
RGUI_ISA inline Floats ChooseOf(Floats which, Floats yes, Floats no) { return _mm256_blendv_ps(no, yes, which); }

#include "gfx/kernels_blend_rows.h"
#undef RGUI_ISA

} // namespace avx2

} // namespace

const BlendKernels kBlendScalar = {
    {rgui_span_over_scalar, ModeRow<BlendMode::Multiply>, ModeRow<BlendMode::Screen>, ModeRow<BlendMode::Overlay>,
     ModeRow<BlendMode::Darken>, ModeRow<BlendMode::Lighten>, ModeRow<BlendMode::ColorDodge>, ModeRow<BlendMode::ColorBurn>,
     ModeRow<BlendMode::HardLight>, ModeRow<BlendMode::SoftLight>, ModeRow<BlendMode::Difference>,
     ModeRow<BlendMode::Exclusion>, TogetherRow<BlendMode::Hue>, TogetherRow<BlendMode::Saturation>,
     TogetherRow<BlendMode::Color>, TogetherRow<BlendMode::Luminosity>},
    BetweenScalar, ScaleScalar, LuminosityScalar};

const BlendKernels kBlendSse2 = {
    {rgui_span_over_sse2,
     sse2::Rows<sse2::InWords<sse2::Multiply>>, sse2::Rows<sse2::InWords<sse2::Screen>>,
     sse2::Rows<sse2::InWords<sse2::Overlay>>, sse2::Rows<sse2::InWords<sse2::Darken>>,
     sse2::Rows<sse2::InWords<sse2::Lighten>>, sse2::Rows<sse2::InFloats<sse2::ColorDodge>>,
     sse2::Rows<sse2::InFloats<sse2::ColorBurn>>, sse2::Rows<sse2::InWords<sse2::HardLight>>,
     sse2::Rows<sse2::InFloats<sse2::SoftLight>>, sse2::Rows<sse2::InWords<sse2::Difference>>,
     sse2::Rows<sse2::InWords<sse2::Exclusion>>,
     TogetherRow<BlendMode::Hue>, TogetherRow<BlendMode::Saturation>, TogetherRow<BlendMode::Color>,
     TogetherRow<BlendMode::Luminosity>},
    sse2::Between, sse2::Scale, sse2::Luminosity};

const BlendKernels kBlendAvx2 = {
    {rgui_span_over_avx2,
     avx2::Rows<avx2::InWords<avx2::Multiply>>, avx2::Rows<avx2::InWords<avx2::Screen>>,
     avx2::Rows<avx2::InWords<avx2::Overlay>>, avx2::Rows<avx2::InWords<avx2::Darken>>,
     avx2::Rows<avx2::InWords<avx2::Lighten>>, avx2::Rows<avx2::InFloats<avx2::ColorDodge>>,
     avx2::Rows<avx2::InFloats<avx2::ColorBurn>>, avx2::Rows<avx2::InWords<avx2::HardLight>>,
     avx2::Rows<avx2::InFloats<avx2::SoftLight>>, avx2::Rows<avx2::InWords<avx2::Difference>>,
     avx2::Rows<avx2::InWords<avx2::Exclusion>>,
     TogetherRow<BlendMode::Hue>, TogetherRow<BlendMode::Saturation>, TogetherRow<BlendMode::Color>,
     TogetherRow<BlendMode::Luminosity>},
    avx2::Between, avx2::Scale, avx2::Luminosity};

} // namespace rgui::gfx
