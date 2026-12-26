// SPDX-License-Identifier: Apache-2.0
// The inverse wavelet transforms of the JPEG 2000 decoder, from RayoPDF (Apache-2.0, same authors),
// src/image/jpx_dwt.cpp at commit 90736c6 (T.800 annex F: the 5/3 reversible integer lifting and the 9/7 irreversible
// lifting with symmetric extension, rows first, then columns) and the inverse component transforms (annex G: RCT and
// ICT), with the DC level shift.
//
// The 9/7 transform and the ICT reproduce OpenJPEG 2.5's single-precision arithmetic operation by
// operation (its lifting constants, low-pass samples scaled by K and high-pass ones by 2/K, each
// lifting step x += (left + right) * c), so the samples agree with opj_decompress. Every float
// operation is a separately rounded IEEE single-precision operation, whether done on SSE2 lanes
// or in scalar code: the builds target x86-64 without FMA, and the pragma below keeps Clang from
// contracting a multiply and an add where FMA exists; GCC contracts only with FMA in the target.
// In SSE2 only: AVX2 lanes gained nothing in RayoPDF, whose time here is memory's.
//
// Both transforms run on eight lines at once, as OpenJPEG's do: eight rows gathered into eight
// lanes for the horizontal pass, eight columns loaded per row for the vertical one.
#include "pdf/jpx_internal.h"

#include <algorithm>
#include <cstring>

#include <emmintrin.h>

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace rgui::pdf::jpx {
namespace {

// T.800 table F.4 as OpenJPEG writes them, and OpenJPEG's high-pass scale 2/K.
constexpr float kAlpha = -1.586134342f;
constexpr float kBeta = -0.052980118f;
constexpr float kGamma = 0.882911075f;
constexpr float kDelta = 0.443506852f;
constexpr float kK = 1.230174105f;
constexpr float kTwoInvK = 1.625732422f;

// ------------------------------------------------------------------------------ eight lanes

struct F8 {
    __m128 a, b;
};
// Eight samples as bits, of either transform: what the passes move and the liftings compute on.
struct I8 {
    __m128i a, b;
};
inline F8 Splat(float v) { return F8{_mm_set1_ps(v), _mm_set1_ps(v)}; }
inline F8 Add(F8 x, F8 y) { return F8{_mm_add_ps(x.a, y.a), _mm_add_ps(x.b, y.b)}; }
inline F8 Mul(F8 x, F8 y) { return F8{_mm_mul_ps(x.a, y.a), _mm_mul_ps(x.b, y.b)}; }
inline F8 Load(const float* p) { return F8{_mm_loadu_ps(p), _mm_loadu_ps(p + 4)}; }
inline void Store(float* p, F8 v) {
    _mm_storeu_ps(p, v.a);
    _mm_storeu_ps(p + 4, v.b);
}
inline I8 SplatI(int32_t v) { return I8{_mm_set1_epi32(v), _mm_set1_epi32(v)}; }
inline I8 Add(I8 x, I8 y) { return I8{_mm_add_epi32(x.a, y.a), _mm_add_epi32(x.b, y.b)}; }
inline I8 Sub(I8 x, I8 y) { return I8{_mm_sub_epi32(x.a, y.a), _mm_sub_epi32(x.b, y.b)}; }
template <int n>
inline I8 Sra(I8 x) {
    return I8{_mm_srai_epi32(x.a, n), _mm_srai_epi32(x.b, n)};
}
// From and to eight samples of either type.
inline I8 Load(const void* p) {
    const __m128i* const at = static_cast<const __m128i*>(p);
    return I8{_mm_loadu_si128(at), _mm_loadu_si128(at + 1)};
}
inline void Store(void* p, I8 v) {
    __m128i* const at = static_cast<__m128i*>(p);
    _mm_storeu_si128(at, v.a);
    _mm_storeu_si128(at + 1, v.b);
}
inline F8 Floats(I8 v) { return F8{_mm_castsi128_ps(v.a), _mm_castsi128_ps(v.b)}; }
inline I8 Bits(F8 v) { return I8{_mm_castps_si128(v.a), _mm_castps_si128(v.b)}; }

inline int32_t Clamp(int32_t i, int32_t n) { return i < 0 ? 0 : (i >= n ? n - 1 : i); }

// `row` of each of [y, end), with a look at the cancel flag now and then; false once the work stops.
template <typename Row>
bool EachRow(int32_t y, int32_t end, PageWork& work, Row&& row) {
    constexpr int32_t kRowsALook = 4096;
    while (y < end) {
        if (!work.Poll()) return false;
        for (const int32_t stop = end - y > kRowsALook ? y + kRowsALook : end; y < stop; y++) row(y);
    }
    return true;
}

// ---------------------------------------------------------------------------- lifting
//
// `low` (sn lanes) and `high` (dn lanes) are the two halves of eight lines of two samples or more; `odd`: the lines
// start on an odd coordinate (their first sample is a high-pass one). False once the work stops.
// Even lines: low i sits between high i-1 and high i, high i between low i and low i+1.
// Odd lines: low i sits between high i and high i+1, high i between low i-1 and low i.

// One lifting step: target(i) = lift(target(i), source(i - 1 + shift), source(i + shift)), the source's indices
// clamped, which is the symmetric extension of F.3.7.
template <typename LiftOne>
bool LiftStep(I8* target, int32_t tn, const I8* source, int32_t n, int32_t shift, PageWork& work, LiftOne&& lift) {
    // Both neighbours exist for 1 - shift <= i <= n - 1 - shift; clamp only outside.
    const int32_t first = std::min(tn, 1 - shift);
    const int32_t last = std::max(first, std::min(tn, n - shift));
    const auto clamped = [&](int32_t i) {
        target[i] = lift(target[i], source[Clamp(i - 1 + shift, n)], source[Clamp(i + shift, n)]);
    };
    for (int32_t i = 0; i < first; i++) clamped(i);
    const I8* const s = source + shift;
    if (!EachRow(first, last, work, [&](int32_t i) { target[i] = lift(target[i], s[i - 1], s[i]); })) return false;
    for (int32_t i = last; i < tn; i++) clamped(i);
    return true;
}

bool Lift97(I8* low, I8* high, int32_t sn, int32_t dn, bool odd, PageWork& work) {
    const F8 k = Splat(kK);
    const F8 twoInvK = Splat(kTwoInvK);
    if (!EachRow(0, sn, work, [&](int32_t i) { low[i] = Bits(Mul(Floats(low[i]), k)); }) ||
        !EachRow(0, dn, work, [&](int32_t i) { high[i] = Bits(Mul(Floats(high[i]), twoInvK)); })) {
        return false;
    }
    const auto step = [&](I8* target, int32_t tn, const I8* source, int32_t n, int32_t shift, float c) {
        const F8 factor = Splat(c);
        return LiftStep(target, tn, source, n, shift, work, [&](const I8& at, const I8& a, const I8& b) {
            return Bits(Add(Floats(at), Mul(Add(Floats(a), Floats(b)), factor)));
        });
    };
    const int32_t lowShift = odd ? 1 : 0;
    const int32_t highShift = odd ? 0 : 1;
    return step(low, sn, high, dn, lowShift, -kDelta) && step(high, dn, low, sn, highShift, -kGamma) &&
           step(low, sn, high, dn, lowShift, -kBeta) && step(high, dn, low, sn, highShift, -kAlpha);
}

bool Lift53(I8* low, I8* high, int32_t sn, int32_t dn, bool odd, PageWork& work) {
    const I8 two = SplatI(2);
    return LiftStep(low, sn, high, dn, odd ? 1 : 0, work, [&](const I8& at, const I8& a, const I8& b) {
               return Sub(at, Sra<2>(Add(Add(a, b), two)));
           }) &&
           LiftStep(high, dn, low, sn, odd ? 0 : 1, work, [&](const I8& at, const I8& a, const I8& b) {
               return Add(at, Sra<1>(Add(a, b)));
           });
}

enum class Kind : uint8_t { Reversible, Irreversible };

bool Lift(Kind kind, I8* low, I8* high, int32_t sn, int32_t dn, bool odd, PageWork& work) {
    if (sn + dn > 1) return (kind == Kind::Reversible ? Lift53 : Lift97)(low, high, sn, dn, odd, work);
    if (dn == 1 && kind == Kind::Reversible) {
        // A single odd sample is halved, truncating as C division does (OpenJPEG); any other stays as it is.
        const auto halved = [](__m128i v) { return _mm_srai_epi32(_mm_add_epi32(v, _mm_srli_epi32(v, 31)), 1); };
        *high = I8{halved(high->a), halved(high->b)};
    }
    return true;
}

// ---------------------------------------------------------------------------- 2-D
//
// The passes move samples of four bytes, integers and floats alike.

constexpr size_t kSample = sizeof(int32_t);
static_assert(sizeof(float) == kSample, "both transforms have samples of one size");
// What a sample costs in one direction.
constexpr uint64_t kLineUnits = 1;

struct Plane {
    uint8_t* data;
    size_t rowBytes;
    uint8_t* At(size_t x, size_t y) const { return data + y * rowBytes + x * kSample; }
};

// Eight full rows to lane vectors and back, four samples at a time through 4x4 transposes (the
// shuffles move bits, so integers ride in float registers unchanged). They return how many
// samples they did; the caller does the rest one at a time.
uint32_t GatherRows(const Plane& plane, uint32_t top, uint32_t width, I8* buf) {
    const auto row = [&](uint32_t x, uint32_t k) {
        return _mm_castsi128_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(plane.At(x, top + k))));
    };
    uint32_t i = 0;
    for (; i + 4 <= width; i += 4) {
        __m128 r0 = row(i, 0), r1 = row(i, 1), r2 = row(i, 2), r3 = row(i, 3);
        __m128 r4 = row(i, 4), r5 = row(i, 5), r6 = row(i, 6), r7 = row(i, 7);
        _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
        _MM_TRANSPOSE4_PS(r4, r5, r6, r7);
        buf[i] = Bits(F8{r0, r4});
        buf[i + 1] = Bits(F8{r1, r5});
        buf[i + 2] = Bits(F8{r2, r6});
        buf[i + 3] = Bits(F8{r3, r7});
    }
    return i;
}

uint32_t ScatterRows(const I8* buf, int32_t sn, uint32_t lowStart, uint32_t width, const Plane& plane, uint32_t top) {
    // Position p takes lane vector p / 2 of the low half when p has the low parity.
    const I8* const even = lowStart == 0 ? buf : buf + sn;
    const I8* const odd = lowStart == 0 ? buf + sn : buf;
    const auto put = [&](uint32_t x, uint32_t k, __m128 v) {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(plane.At(x, top + k)), _mm_castps_si128(v));
    };
    uint32_t p = 0;
    for (; p + 4 <= width; p += 4) {
        F8 v0 = Floats(even[p >> 1]), v1 = Floats(odd[p >> 1]);
        F8 v2 = Floats(even[(p >> 1) + 1]), v3 = Floats(odd[(p >> 1) + 1]);
        _MM_TRANSPOSE4_PS(v0.a, v1.a, v2.a, v3.a);
        _MM_TRANSPOSE4_PS(v0.b, v1.b, v2.b, v3.b);
        put(p, 0, v0.a);
        put(p, 1, v1.a);
        put(p, 2, v2.a);
        put(p, 3, v3.a);
        put(p, 4, v0.b);
        put(p, 5, v1.b);
        put(p, 6, v2.b);
        put(p, 7, v3.b);
    }
    return p;
}

// The rows, eight at a time: gather sample i of each row into lane vector
// i, lift, scatter back interleaved.
bool InverseRows(Kind kind, const Plane& plane, const Step& step, I8* buf, PageWork& work) {
    alignas(16) int32_t lane[8] = {};
    const uint32_t width = step.width;
    const int32_t sn = static_cast<int32_t>(step.lowWidth);
    const int32_t dn = static_cast<int32_t>(width - step.lowWidth);
    const uint32_t lowStart = step.xOdd ? 1 : 0;
    for (uint32_t y0 = 0; y0 < step.height; y0 += 8) {
        if (!work.Decode(kLineUnits * 8 * uint64_t(width))) return false;
        const uint32_t rows = std::min<uint32_t>(8, step.height - y0);
        uint32_t i = rows == 8 ? GatherRows(plane, y0, width, buf) : 0;
        for (; i < width; i++) {
            for (uint32_t k = 0; k < rows; k++) std::memcpy(&lane[k], plane.At(i, y0 + k), kSample);
            buf[i] = Load(lane);
        }
        if (!Lift(kind, buf, buf + sn, sn, dn, step.xOdd, work)) return false;
        // Output position p takes lane vector p / 2 of the low half when p has the low
        // parity, of the high half otherwise.
        uint32_t p = rows == 8 ? ScatterRows(buf, sn, lowStart, width, plane, y0) : 0;
        for (; p < width; p++) {
            Store(lane, (p & 1) == lowStart ? buf[p >> 1] : buf[sn + (p >> 1)]);
            for (uint32_t k = 0; k < rows; k++) std::memcpy(plane.At(p, y0 + k), &lane[k], kSample);
        }
    }
    return true;
}

// The columns, sixteen (one cache line of samples) or at most eight at a time: each
// row's eight samples are one lane vector.
bool InverseColumns(Kind kind, const Plane& plane, const Step& step, I8* buf, PageWork& work) {
    const uint32_t width = step.width;
    const uint32_t height = step.height;
    const int32_t rows = static_cast<int32_t>(height);
    I8* const buf2 = buf + height;
    alignas(16) int32_t lane[8] = {};
    const int32_t sn = static_cast<int32_t>(step.lowHeight);
    const int32_t dn = rows - sn;
    const int32_t lowStart = step.yOdd ? 1 : 0;
    // Lane vector i goes to row lowStart + 2i (low) or 1 - lowStart + 2(i - sn) (high).
    const auto rowOf = [&](int32_t i) {
        return static_cast<uint32_t>(i < sn ? lowStart + 2 * i : 1 - lowStart + 2 * (i - sn));
    };
    uint32_t x0 = 0;
    for (; x0 + 16 <= width; x0 += 16) {
        if (!work.Decode(kLineUnits * 16 * uint64_t(height))) return false;
        const auto load = [&](int32_t y) {
            const uint32_t row = static_cast<uint32_t>(y);
            if (row + 16 < height) {
                _mm_prefetch(reinterpret_cast<const char*>(plane.At(x0, row + 16)), _MM_HINT_T0);
                _mm_prefetch(reinterpret_cast<const char*>(plane.At(x0 + 15, row + 16)), _MM_HINT_T0);
            }
            buf[y] = Load(plane.At(x0, row));
            buf2[y] = Load(plane.At(x0 + 8, row));
        };
        const auto store = [&](int32_t i) {
            uint8_t* const row = plane.At(x0, rowOf(i));
            Store(row, buf[i]);
            Store(row + 8 * kSample, buf2[i]);
        };
        if (!EachRow(0, rows, work, load) || !Lift(kind, buf, buf + sn, sn, dn, step.yOdd, work) ||
            !Lift(kind, buf2, buf2 + sn, sn, dn, step.yOdd, work) || !EachRow(0, rows, work, store)) {
            return false;
        }
    }
    for (; x0 < width; x0 += 8) {
        if (!work.Decode(kLineUnits * 8 * uint64_t(height))) return false;
        const size_t bytes = std::min<size_t>(8, width - x0) * kSample;
        const auto load = [&](int32_t y) {
            std::memcpy(lane, plane.At(x0, static_cast<uint32_t>(y)), bytes);
            buf[y] = Load(lane);
        };
        const auto store = [&](int32_t i) {
            Store(lane, buf[i]);
            std::memcpy(plane.At(x0, rowOf(i)), lane, bytes);
        };
        if (!EachRow(0, rows, work, load) || !Lift(kind, buf, buf + sn, sn, dn, step.yOdd, work) ||
            !EachRow(0, rows, work, store)) {
            return false;
        }
    }
    return true;
}

bool Inverse2D(Kind kind, void* data, size_t stride, const Step& step, SampleBuffer<int32_t>& scratch, PageWork& work) {
    if (step.width == 0 || step.height == 0) return true;
    // Two buffers of a lane vector a sample of the longer side, sized once for both passes; malloc aligns them.
    I8* const buf = reinterpret_cast<I8*>(scratch.Resize(size_t(std::max(step.width, step.height)) * 16));
    const Plane plane{static_cast<uint8_t*>(data), stride * kSample};
    return buf && InverseRows(kind, plane, step, buf, work) && InverseColumns(kind, plane, step, buf, work);
}

} // namespace

bool Inverse53(int32_t* data, size_t stride, const Step& step, SampleBuffer<int32_t>& scratch, PageWork& work) {
    return Inverse2D(Kind::Reversible, data, stride, step, scratch, work);
}

bool Inverse97(float* data, size_t stride, const Step& step, SampleBuffer<int32_t>& scratch, PageWork& work) {
    return Inverse2D(Kind::Irreversible, data, stride, step, scratch, work);
}

void InverseRct(int32_t* c0, int32_t* c1, int32_t* c2, size_t count) {
    size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const I8 y = Load(c0 + i);
        const I8 u = Load(c1 + i);
        const I8 v = Load(c2 + i);
        const I8 g = Sub(y, Sra<2>(Add(u, v)));
        Store(c0 + i, Add(v, g));
        Store(c1 + i, g);
        Store(c2 + i, Add(u, g));
    }
    for (; i < count; i++) {
        const uint32_t y = static_cast<uint32_t>(c0[i]);
        const uint32_t u = static_cast<uint32_t>(c1[i]);
        const uint32_t v = static_cast<uint32_t>(c2[i]);
        const uint32_t g = y - static_cast<uint32_t>(static_cast<int32_t>(u + v) >> 2);
        c0[i] = static_cast<int32_t>(v + g);
        c1[i] = static_cast<int32_t>(g);
        c2[i] = static_cast<int32_t>(u + g);
    }
}

void InverseIct(float* c0, float* c1, float* c2, size_t count) {
    size_t i = 0;
    const F8 rv = Splat(1.402f), gu = Splat(-0.34413f), gv = Splat(-0.71414f), bu = Splat(1.772f);
    for (; i + 8 <= count; i += 8) {
        const F8 y = Load(c0 + i);
        const F8 u = Load(c1 + i);
        const F8 v = Load(c2 + i);
        // y - u*a - v*b with a, b negated: x - p and x + (-p) round alike.
        Store(c0 + i, Add(y, Mul(v, rv)));
        Store(c1 + i, Add(Add(y, Mul(u, gu)), Mul(v, gv)));
        Store(c2 + i, Add(y, Mul(u, bu)));
    }
    for (; i < count; i++) {
        const float y = c0[i];
        const float u = c1[i];
        const float v = c2[i];
        c0[i] = y + (v * 1.402f);
        c1[i] = y - (u * 0.34413f) - (v * 0.71414f);
        c2[i] = y + (u * 1.772f);
    }
}

void ShiftClamp(const int32_t* in, int32_t* out, size_t count, int32_t shift, int32_t low, int32_t high) {
    size_t i = 0;
    // Clipping to [low - shift, high - shift] before the shift cannot overflow (precisions are at
    // most 16 bits) and gives what clipping the exact sum gives.
    const __m128i s = _mm_set1_epi32(shift), l = _mm_set1_epi32(low - shift), h = _mm_set1_epi32(high - shift);
    for (; i + 4 <= count; i += 4) {
        __m128i r = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i));
        const __m128i below = _mm_cmplt_epi32(r, l);
        r = _mm_or_si128(_mm_and_si128(below, l), _mm_andnot_si128(below, r));
        const __m128i above = _mm_cmpgt_epi32(r, h);
        r = _mm_or_si128(_mm_and_si128(above, h), _mm_andnot_si128(above, r));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), _mm_add_epi32(r, s));
    }
    for (; i < count; i++) {
        const int64_t v = int64_t(in[i]) + shift;
        out[i] = static_cast<int32_t>(v < low ? low : (v > high ? high : v));
    }
}

namespace {

int32_t ShiftClampOne(float v, int32_t shift, int32_t low, int32_t high) {
    if (v > 2147483648.0f) return high;
    if (!(v >= -2147483648.0f)) return low;  // also NaN, which lrintf turns into INT_MIN
    const int64_t r = static_cast<int64_t>(_mm_cvtss_si64(_mm_set_ss(v))) + shift;
    return static_cast<int32_t>(r < low ? low : (r > high ? high : r));
}

// Values beyond +-2^30 clip anyway (precisions are at most 16 bits); _mm_max_ps returns its second
// operand for NaN, which then clips to `low` as lrintf's INT_MIN would. cvtps2dq rounds to
// nearest even, as lrintf.
__m128i RoundClipped(const float* p) {
    const __m128 lo = _mm_set1_ps(-1073741824.0f), hi = _mm_set1_ps(1073741824.0f);
    return _mm_cvtps_epi32(_mm_min_ps(_mm_max_ps(_mm_loadu_ps(p), lo), hi));
}

// Sixteen values within +-2^30, plus 128, clipped to [0, 255]: the saturating packs clip a value
// at or beyond the int16 range to that range's end, where adding 128 and clipping to [0, 255]
// gives what it gives for the value itself.
void StoreShiftedBytes(uint8_t* out, __m128i a, __m128i b, __m128i c, __m128i d) {
    const __m128i s = _mm_set1_epi16(128);
    const __m128i ab = _mm_adds_epi16(_mm_packs_epi32(a, b), s);
    const __m128i cd = _mm_adds_epi16(_mm_packs_epi32(c, d), s);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out), _mm_packus_epi16(ab, cd));
}

} // namespace

void ShiftClampFloat(const float* in, int32_t* out, size_t count, int32_t shift, int32_t low, int32_t high) {
    size_t i = 0;
    const __m128i s = _mm_set1_epi32(shift), l = _mm_set1_epi32(low), h = _mm_set1_epi32(high);
    for (; i + 4 <= count; i += 4) {
        __m128i r = _mm_add_epi32(RoundClipped(in + i), s);
        const __m128i below = _mm_cmplt_epi32(r, l);
        r = _mm_or_si128(_mm_and_si128(below, l), _mm_andnot_si128(below, r));
        const __m128i above = _mm_cmpgt_epi32(r, h);
        r = _mm_or_si128(_mm_and_si128(above, h), _mm_andnot_si128(above, r));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), r);
    }
    for (; i < count; i++) out[i] = ShiftClampOne(in[i], shift, low, high);
}

void ShiftClampBytes(const int32_t* in, uint8_t* out, size_t count) {
    size_t i = 0;
    for (; i + 16 <= count; i += 16) {
        const __m128i* p = reinterpret_cast<const __m128i*>(in + i);
        StoreShiftedBytes(out + i, _mm_loadu_si128(p), _mm_loadu_si128(p + 1), _mm_loadu_si128(p + 2),
                          _mm_loadu_si128(p + 3));
    }
    for (; i < count; i++) {
        const int64_t v = int64_t(in[i]) + 128;
        out[i] = static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
}

void ShiftClampFloatBytes(const float* in, uint8_t* out, size_t count) {
    size_t i = 0;
    for (; i + 16 <= count; i += 16) {
        StoreShiftedBytes(out + i, RoundClipped(in + i), RoundClipped(in + i + 4), RoundClipped(in + i + 8),
                          RoundClipped(in + i + 12));
    }
    for (; i < count; i++) out[i] = static_cast<uint8_t>(ShiftClampOne(in[i], 128, 0, 255));
}

void Dequantize53(const int32_t* in, int32_t* out, size_t count) {
    size_t i = 0;
    for (; i + 4 <= count; i += 4) {
        // v / 2 rounds toward zero: add the sign bit before the arithmetic shift.
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i),
                         _mm_srai_epi32(_mm_add_epi32(v, _mm_srli_epi32(v, 31)), 1));
    }
    for (; i < count; i++) out[i] = in[i] / 2;
}

void Dequantize97(const int32_t* in, float* out, size_t count, float step) {
    size_t i = 0;
    // cvtdq2ps rounds as the scalar conversion does (to nearest even).
    const __m128 s = _mm_set1_ps(step);
    for (; i + 4 <= count; i += 4) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i));
        _mm_storeu_ps(out + i, _mm_mul_ps(_mm_cvtepi32_ps(v), s));
    }
    for (; i < count; i++) out[i] = static_cast<float>(in[i]) * step;
}

} // namespace rgui::pdf::jpx
