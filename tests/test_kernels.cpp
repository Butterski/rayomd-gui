// SPDX-License-Identifier: Apache-2.0
// The assembly kernels against their C++ references: random and corner-case inputs, unaligned
// buffers, every output byte (guards around the buffers included), cleared cells and return
// values compared exactly, for each instruction set this CPU runs.
#include "gfx/kernels.h"
#include "gfx/reduce.h"
#include "runner.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr int kCases = 2000;
constexpr size_t kMaxLength = 300;
constexpr size_t kGuard = 64;

// xorshift64: fixed seeds, the same cases on every run and platform.
struct Rng {
    uint64_t state;
    uint64_t Next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
    uint32_t U32() { return static_cast<uint32_t>(Next() >> 32); }
    uint32_t Below(uint32_t n) { return static_cast<uint32_t>((Next() >> 16) % n); }
    int32_t Range(int32_t lo, int32_t hi) {  // inclusive
        return static_cast<int32_t>(static_cast<int64_t>(lo) + Below(static_cast<uint32_t>(hi - lo + 1)));
    }
    uint8_t Byte() { return static_cast<uint8_t>(Next() >> 56); }
};

bool HasAvx2() {
    __builtin_cpu_init();
    return __builtin_cpu_supports("avx2");
}

template <typename F>
struct Variant {
    const char* isa;
    F fn;
};

// The sse2 variant, and the avx2 one when the CPU has AVX2 (otherwise says it is skipped).
template <typename F>
std::vector<Variant<F>> Variants(const char* test, F sse2, F avx2) {
    std::vector<Variant<F>> variants{{"sse2", sse2}};
    if (HasAvx2()) {
        variants.push_back({"avx2", avx2});
    } else {
        std::printf("skip %s avx2: this CPU has no AVX2\n", test);
    }
    return variants;
}

// A byte buffer holding `bytes` of data at `offset`, surrounded by random guard bytes.
struct Buffer {
    std::vector<uint8_t> bytes;
    size_t offset;

    Buffer(Rng& rng, size_t size, size_t offsetBytes) : bytes(offsetBytes + size + kGuard), offset(offsetBytes) {
        for (uint8_t& b : bytes) b = rng.Byte();
    }
    uint8_t* Data() { return bytes.data() + offset; }
    void Put(const void* data, size_t size) {
        if (size) std::memcpy(Data(), data, size);
    }
};

bool SameBytes(const Buffer& a, const Buffer& b) {
    return a.bytes == b.bytes;
}

void Report(const char* isa, int testCase, const std::string& what) {
    rgui::test::Fail(__FILE__, __LINE__, std::string(isa) + " case " + std::to_string(testCase) + ": " + what);
}

uint32_t Premultiplied(Rng& rng) {
    const uint32_t a = rng.Byte();
    const uint32_t r = a ? rng.Below(a + 1) : 0;
    const uint32_t g = a ? rng.Below(a + 1) : 0;
    const uint32_t b = a ? rng.Below(a + 1) : 0;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

// A pixel: premultiplied, arbitrary, or one of the extremes.
uint32_t Pixel(Rng& rng, uint32_t mode) {
    switch (mode) {
    case 0: return Premultiplied(rng);
    case 1: return rng.U32();
    case 2: return 0;
    case 3: return 0xFFFFFFFFu;
    default: return rng.Below(2) ? 0u : 0xFFFFFFFFu;
    }
}

// A coverage byte: random, 0, 255, or a mix of the three.
uint8_t Coverage(Rng& rng, uint32_t mode) {
    switch (mode) {
    case 0: return rng.Byte();
    case 1: return 0;
    case 2: return 255;
    default: {
        const uint32_t pick = rng.Below(3);
        return pick == 0 ? 0 : (pick == 1 ? 255 : rng.Byte());
    }
    }
}

size_t Length(Rng& rng, int testCase) {
    // The first cases walk every length around the vector widths, the rest are random.
    if (testCase < 40) return static_cast<size_t>(testCase);
    return rng.Below(static_cast<uint32_t>(kMaxLength + 1));
}

// ---- accumulate_row ----

// One {cover, area} cell pair. Mode 0 is what the rasterizer makes; the others reach the
// wrapping and clamping edges of the definition.
void Cell(Rng& rng, uint32_t mode, int32_t& cover, int32_t& area) {
    switch (mode) {
    case 0: {
        if (rng.Below(3) == 0) {
            cover = 0;
            area = 0;
            return;
        }
        cover = rng.Range(-256, 256);
        area = cover * rng.Range(0, 512);
        return;
    }
    case 1:
        cover = static_cast<int32_t>(rng.U32());
        area = static_cast<int32_t>(rng.U32());
        return;
    case 2: {
        // acc << 9 near +-2^31: covers of about 2^22, areas near the int32 limits.
        static const int32_t kAreas[] = {0, 1, -1, 255, 256, 511, 512, -511, -512, INT32_MIN, INT32_MAX,
                                         INT32_MIN + 1, INT32_MAX - 1, 1 << 30, -(1 << 30)};
        const int32_t base = rng.Below(2) ? (1 << 22) : -(1 << 22);
        cover = rng.Below(2) ? base + rng.Range(-2, 2) : rng.Range(-3, 3);
        area = rng.Below(2) ? kAreas[rng.Below(sizeof(kAreas) / sizeof(kAreas[0]))]
                            : static_cast<int32_t>(rng.U32());
        return;
    }
    default:
        cover = rng.Range(-1024, 1024);
        area = static_cast<int32_t>(rng.U32());
        return;
    }
}

using AccumulateFn = uint32_t (*)(int32_t*, uint8_t*, size_t, uint32_t);

// Runs `fn` on unaligned copies of `cells` and compares with the reference; false on a mismatch.
bool CheckAccumulate(Rng& rng, const Variant<AccumulateFn>& variant, int testCase, const std::vector<int32_t>& cells,
                     uint32_t evenOdd) {
    const size_t width = cells.size() / 2;
    const size_t cellBytes = cells.size() * sizeof(int32_t);
    std::vector<int32_t> refCells = cells;
    std::vector<uint8_t> refAlpha(width + 1);
    const uint32_t refAny = rgui_accumulate_row_scalar(refCells.data(), refAlpha.data(), width, evenOdd);

    Buffer cellBuf(rng, cellBytes, 4 * rng.Below(8));
    Buffer alphaBuf(rng, width, rng.Below(32));
    cellBuf.Put(cells.data(), cellBytes);
    Buffer expectCells = cellBuf;
    Buffer expectAlpha = alphaBuf;
    expectCells.Put(refCells.data(), cellBytes);
    expectAlpha.Put(refAlpha.data(), width);

    const uint32_t any = variant.fn(reinterpret_cast<int32_t*>(cellBuf.Data()), alphaBuf.Data(), width, evenOdd);
    std::string what;
    if (any != refAny) what += "return " + std::to_string(any) + " vs " + std::to_string(refAny) + "; ";
    if (!SameBytes(alphaBuf, expectAlpha)) what += "alpha bytes differ; ";
    if (!SameBytes(cellBuf, expectCells)) what += "cells differ; ";
    if (what.empty()) return true;
    Report(variant.isa, testCase,
           what + "width " + std::to_string(width) + (evenOdd ? " even-odd" : " nonzero") + ", offsets " +
               std::to_string(cellBuf.offset) + "/" + std::to_string(alphaBuf.offset));
    return false;
}

RGUI_TEST("kernels.accumulate") {
    for (const auto& variant :
         Variants<AccumulateFn>("kernels.accumulate", rgui_accumulate_row_sse2, rgui_accumulate_row_avx2)) {
        Rng rng{0x9E3779B97F4A7C15ull};
        bool ok = true;
        for (int testCase = 0; testCase < kCases && ok; testCase++) {
            const size_t width = Length(rng, testCase);
            const uint32_t mode = rng.Below(5);
            std::vector<int32_t> cells(2 * width);
            for (size_t i = 0; i < width; i++) {
                Cell(rng, mode == 4 ? rng.Below(4) : mode, cells[2 * i], cells[2 * i + 1]);
            }
            ok = CheckAccumulate(rng, variant, testCase, cells, rng.Below(2) ? 0u : 1u + rng.Below(7));
        }
        // v = (acc << 9) - area exactly at and around +-2^31, for both fill rules.
        static const int32_t kAreas[] = {0, 1, -1, 256, 511, 512, 513, INT32_MIN, INT32_MAX, INT32_MIN + 511};
        for (uint32_t evenOdd = 0; evenOdd < 2 && ok; evenOdd++) {
            for (int32_t acc : {1 << 22, -(1 << 22), (1 << 22) - 1, -(1 << 22) + 1, 0}) {
                std::vector<int32_t> cells;
                for (int32_t area : kAreas) {
                    // Each cell brings the running sum back to `acc`.
                    const int32_t previous = cells.empty() ? 0 : acc;
                    cells.push_back(static_cast<int32_t>(static_cast<uint32_t>(acc) - static_cast<uint32_t>(previous)));
                    cells.push_back(area);
                }
                ok = ok && CheckAccumulate(rng, variant, -1, cells, evenOdd);
            }
        }
        // Rows of full coverage, half coverage and nothing, over several vector widths.
        for (int32_t cover : {256, -256, 128, 0}) {
            std::vector<int32_t> cells(2 * 37, 0);
            cells[0] = cover;
            for (uint32_t evenOdd = 0; evenOdd < 2 && ok; evenOdd++) {
                ok = CheckAccumulate(rng, variant, -2, cells, evenOdd);
            }
        }
    }
}

// ---- blend_solid, blend_span ----

using SolidFn = void (*)(uint32_t*, const uint8_t*, size_t, uint32_t);
using SpanFn = void (*)(uint32_t*, const uint32_t*, const uint8_t*, size_t);

RGUI_TEST("kernels.blend_solid") {
    for (const auto& variant : Variants<SolidFn>("kernels.blend_solid", rgui_blend_solid_sse2, rgui_blend_solid_avx2)) {
        Rng rng{0xD1B54A32D192ED03ull};
        for (int testCase = 0; testCase < kCases; testCase++) {
            const size_t n = Length(rng, testCase);
            const uint32_t color = Pixel(rng, rng.Below(4));
            const uint32_t dstMode = rng.Below(5);
            const uint32_t coverageMode = rng.Below(4);
            std::vector<uint32_t> dst(n + 1);
            std::vector<uint8_t> coverage(n + 1);
            for (size_t i = 0; i < n; i++) {
                dst[i] = Pixel(rng, dstMode);
                coverage[i] = Coverage(rng, coverageMode);
            }
            Buffer dstBuf(rng, n * 4, 4 * rng.Below(8));
            Buffer coverageBuf(rng, n, rng.Below(32));
            dstBuf.Put(dst.data(), n * 4);
            coverageBuf.Put(coverage.data(), n);
            const Buffer coverageBefore = coverageBuf;
            rgui_blend_solid_scalar(dst.data(), coverage.data(), n, color);
            Buffer expect = dstBuf;
            expect.Put(dst.data(), n * 4);

            variant.fn(reinterpret_cast<uint32_t*>(dstBuf.Data()), coverageBuf.Data(), n, color);
            if (!SameBytes(dstBuf, expect) || !SameBytes(coverageBuf, coverageBefore)) {
                Report(variant.isa, testCase,
                       "n " + std::to_string(n) + ", color " + std::to_string(color) + ", offsets " +
                           std::to_string(dstBuf.offset) + "/" + std::to_string(coverageBuf.offset));
                break;
            }
        }
    }
}

RGUI_TEST("kernels.blend_span") {
    for (const auto& variant : Variants<SpanFn>("kernels.blend_span", rgui_blend_span_sse2, rgui_blend_span_avx2)) {
        Rng rng{0x2545F4914F6CDD1Dull};
        for (int testCase = 0; testCase < kCases; testCase++) {
            const size_t n = Length(rng, testCase);
            const uint32_t srcMode = rng.Below(5);
            const uint32_t dstMode = rng.Below(5);
            const uint32_t coverageMode = rng.Below(4);
            std::vector<uint32_t> dst(n + 1);
            std::vector<uint32_t> src(n + 1);
            std::vector<uint8_t> coverage(n + 1);
            for (size_t i = 0; i < n; i++) {
                dst[i] = Pixel(rng, dstMode);
                src[i] = Pixel(rng, srcMode);
                coverage[i] = Coverage(rng, coverageMode);
            }
            Buffer dstBuf(rng, n * 4, 4 * rng.Below(8));
            Buffer srcBuf(rng, n * 4, 4 * rng.Below(8));
            Buffer coverageBuf(rng, n, rng.Below(32));
            dstBuf.Put(dst.data(), n * 4);
            srcBuf.Put(src.data(), n * 4);
            coverageBuf.Put(coverage.data(), n);
            const Buffer srcBefore = srcBuf;
            const Buffer coverageBefore = coverageBuf;
            rgui_blend_span_scalar(dst.data(), src.data(), coverage.data(), n);
            Buffer expect = dstBuf;
            expect.Put(dst.data(), n * 4);

            variant.fn(reinterpret_cast<uint32_t*>(dstBuf.Data()), reinterpret_cast<const uint32_t*>(srcBuf.Data()),
                       coverageBuf.Data(), n);
            if (!SameBytes(dstBuf, expect) || !SameBytes(srcBuf, srcBefore) ||
                !SameBytes(coverageBuf, coverageBefore)) {
                Report(variant.isa, testCase,
                       "n " + std::to_string(n) + ", offsets " + std::to_string(dstBuf.offset) + "/" +
                           std::to_string(srcBuf.offset) + "/" + std::to_string(coverageBuf.offset));
                break;
            }
        }
    }
}

// ---- blend_over ----

// Every premultiplied channel (no value above its alpha) over every destination.
RGUI_TEST("kernels.blend_over") {
    using OverFn = void (*)(uint32_t*, size_t, uint32_t);
    for (const auto& variant : Variants<OverFn>("kernels.blend_over", rgui_blend_over_sse2, rgui_blend_over_avx2)) {
        std::vector<uint32_t> under(256);
        for (uint32_t d = 0; d < 256; d++) under[d] = d * 0x01010101u;
        bool ok = true;
        for (uint32_t alpha = 0; alpha < 256 && ok; alpha++) {
            for (uint32_t s = 0; s <= alpha && ok; s++) {
                const uint32_t color = alpha << 24 | s << 16 | (alpha - s) << 8 | s / 2;
                std::vector<uint32_t> expect = under, got = under;
                rgui_blend_over_scalar(expect.data(), expect.size(), color);
                variant.fn(got.data(), got.size(), color);
                ok = expect == got;
                if (!ok) Report(variant.isa, static_cast<int>(alpha), "channel " + std::to_string(s));
            }
        }
        Rng rng{0x9E3779B97F4A7C15ull};
        for (size_t n = 0; n < 70 && ok; n++) {
            Buffer dst(rng, n * 4, 4 * rng.Below(8));
            std::vector<uint32_t> pixels(n + 1);
            for (uint32_t& pixel : pixels) pixel = Pixel(rng, 1);
            dst.Put(pixels.data(), n * 4);
            Buffer expect = dst;
            rgui_blend_over_scalar(pixels.data(), n, 0x80402010u);
            expect.Put(pixels.data(), n * 4);
            variant.fn(reinterpret_cast<uint32_t*>(dst.Data()), n, 0x80402010u);
            ok = SameBytes(dst, expect);
            if (!ok) Report(variant.isa, static_cast<int>(n), "length");
        }
    }
}

// ---- span_over ----

// Every channel under every alpha, above it too, over every destination.
RGUI_TEST("kernels.span_over") {
    using OverFn = void (*)(uint32_t*, const uint32_t*, size_t);
    for (const auto& variant : Variants<OverFn>("kernels.span_over", rgui_span_over_sse2, rgui_span_over_avx2)) {
        std::vector<uint32_t> under(256), source(256);
        for (uint32_t d = 0; d < 256; d++) under[d] = d * 0x01010101u;
        bool ok = true;
        for (uint32_t alpha = 0; alpha < 256 && ok; alpha++) {
            for (uint32_t s = 0; s < 256 && ok; s += 3) {
                std::fill(source.begin(), source.end(), alpha << 24 | s << 16 | (s + 1) << 8 | (s + 2 < 256 ? s + 2 : 0));
                std::vector<uint32_t> expect = under, got = under;
                rgui_span_over_scalar(expect.data(), source.data(), expect.size());
                variant.fn(got.data(), source.data(), got.size());
                ok = expect == got;
                if (!ok) Report(variant.isa, static_cast<int>(alpha), "channel " + std::to_string(s));
            }
        }
        Rng rng{0x9E3779B97F4A7C15ull};
        for (size_t n = 0; n < 70 && ok; n++) {
            Buffer dst(rng, n * 4, 4 * rng.Below(8)), src(rng, n * 4, 4 * rng.Below(8));
            std::vector<uint32_t> pixels(n + 1), over(n + 1);
            for (uint32_t& pixel : pixels) pixel = Pixel(rng, 1);
            for (uint32_t& pixel : over) pixel = Pixel(rng, 1);
            dst.Put(pixels.data(), n * 4);
            src.Put(over.data(), n * 4);
            Buffer expect = dst;
            rgui_span_over_scalar(pixels.data(), over.data(), n);
            expect.Put(pixels.data(), n * 4);
            variant.fn(reinterpret_cast<uint32_t*>(dst.Data()), reinterpret_cast<const uint32_t*>(src.Data()), n);
            ok = SameBytes(dst, expect);
            if (!ok) Report(variant.isa, static_cast<int>(n), "length");
        }
    }
}

// Every coverage of every channel value over a few destinations, opaque and not: the 65,536 products.
RGUI_TEST("kernels.blend_products") {
    for (const auto& variant : Variants<SolidFn>("kernels.blend_products", rgui_blend_solid_sse2, rgui_blend_solid_avx2)) {
        std::vector<uint8_t> coverage(256);
        for (size_t i = 0; i < 256; i++) coverage[i] = static_cast<uint8_t>(i);
        bool ok = true;
        for (uint32_t value = 0; value < 256 && ok; value++) {
            for (const uint32_t alpha : {255u, value}) {
                for (const uint32_t under : {0xFFFFFFFFu, 0xFF000000u, 0xFF7F80C1u, value * 0x01010101u}) {
                    const uint32_t color = alpha << 24 | value << 16 | value / 2 << 8 | value / 3;
                    std::vector<uint32_t> expect(256, under), got = expect;
                    rgui_blend_solid_scalar(expect.data(), coverage.data(), 256, color);
                    variant.fn(got.data(), coverage.data(), 256, color);
                    ok = ok && expect == got;
                }
            }
            if (!ok) Report(variant.isa, static_cast<int>(value), "product");
        }
    }
}

// ---- blend_mask ----

using MaskFn = void (*)(uint32_t*, size_t, const uint8_t*, size_t, size_t, size_t, uint32_t);

RGUI_TEST("kernels.blend_mask") {
    for (const auto& variant : Variants<MaskFn>("kernels.blend_mask", rgui_blend_mask_sse2, rgui_blend_mask_avx2)) {
        Rng rng{0x94D049BB133111EBull};
        for (int testCase = 0; testCase < kCases; testCase++) {
            const size_t w = testCase < 40 ? static_cast<size_t>(testCase) : rng.Below(70);
            const size_t h = rng.Below(6);
            const size_t dstStride = w + rng.Below(9);
            const size_t maskStride = rng.Below(4) == 0 ? 0 : w + rng.Below(5);  // 0: one row for all
            const uint32_t pixelMode = rng.Below(5);
            const uint32_t coverageMode = rng.Below(4);
            const uint32_t color = Pixel(rng, rng.Below(5));
            const size_t pixels = h ? (h - 1) * dstStride + w : 0;
            const size_t maskBytes = h ? (h - 1) * maskStride + w : 0;
            std::vector<uint32_t> dst(pixels + 1);
            std::vector<uint8_t> mask(maskBytes + 1);
            for (size_t i = 0; i < pixels; i++) dst[i] = Pixel(rng, pixelMode);
            for (size_t i = 0; i < maskBytes; i++) mask[i] = Coverage(rng, coverageMode);
            Buffer dstBuf(rng, pixels * 4, 4 * rng.Below(8));
            Buffer maskBuf(rng, maskBytes, rng.Below(32));
            dstBuf.Put(dst.data(), pixels * 4);
            maskBuf.Put(mask.data(), maskBytes);
            const Buffer maskBefore = maskBuf;
            rgui_blend_mask_scalar(dst.data(), dstStride, mask.data(), maskStride, w, h, color);
            Buffer expect = dstBuf;
            expect.Put(dst.data(), pixels * 4);
            variant.fn(reinterpret_cast<uint32_t*>(dstBuf.Data()), dstStride, maskBuf.Data(), maskStride, w, h, color);
            if (!SameBytes(dstBuf, expect) || !SameBytes(maskBuf, maskBefore)) {
                Report(variant.isa, testCase,
                       "w " + std::to_string(w) + ", h " + std::to_string(h) + ", strides " + std::to_string(dstStride) +
                           "/" + std::to_string(maskStride));
                break;
            }
        }
    }
    // The reference is blend_solid row by row.
    Rng rng{0x2127599BF4325C37ull};
    std::vector<uint32_t> a(5 * 23), b(5 * 23);
    std::vector<uint8_t> mask(5 * 19);
    for (size_t i = 0; i < a.size(); i++) a[i] = b[i] = Pixel(rng, 1);
    for (uint8_t& m : mask) m = rng.Byte();
    rgui_blend_mask_scalar(a.data(), 23, mask.data(), 19, 17, 5, 0x80402010u);
    for (size_t r = 0; r < 5; r++) rgui_blend_solid_scalar(b.data() + r * 23, mask.data() + r * 19, 17, 0x80402010u);
    CHECK(a == b);
}

// ---- bilinear_row ----

using BilinearFn = void (*)(const uint32_t*, const uint32_t*, uint32_t, const int32_t*, const uint32_t*, size_t,
                            uint32_t*);

RGUI_TEST("kernels.bilinear_row") {
    // The reference against the bilinear sum of gfx::Canvas's general sampler, horizontal first:
    // ((a w0 + b w1) y0 + (p w0 + q w1) y1 + 32768) >> 16 per channel.
    {
        Rng rng{0x9E3779B97F4A7C15ull};
        bool same = true;
        for (int testCase = 0; testCase < kCases && same; testCase++) {
            const uint32_t a = rng.U32(), b = rng.U32(), p = rng.U32(), q = rng.U32();
            const uint32_t rowA[2] = {a, b}, rowB[2] = {p, q};
            const uint32_t wy1 = testCase < 4 ? (testCase & 1) * 255 : rng.Below(256);
            const uint32_t w1 = testCase < 4 ? (testCase >> 1) * 256 : rng.Below(257);
            const int32_t x = 0;
            const uint32_t ws = (256 - w1) | (w1 << 16);
            uint32_t out = 0;
            rgui_bilinear_row_scalar(rowA, rowB, wy1, &x, &ws, 1, &out);
            uint32_t expect = 0;
            for (int shift = 0; shift < 32; shift += 8) {
                const uint32_t top = ((a >> shift) & 0xFF) * (256 - w1) + ((b >> shift) & 0xFF) * w1;
                const uint32_t bottom = ((p >> shift) & 0xFF) * (256 - w1) + ((q >> shift) & 0xFF) * w1;
                expect |= ((top * (256 - wy1) + bottom * wy1 + 32768) >> 16) << shift;
            }
            if (out != expect) {
                Report("scalar", testCase, "against the horizontal-first sum");
                same = false;
            }
        }
    }
    for (const auto& variant :
         Variants<BilinearFn>("kernels.bilinear_row", rgui_bilinear_row_sse2, rgui_bilinear_row_avx2)) {
        Rng rng{0xD1B54A32D192ED03ull};
        for (int testCase = 0; testCase < kCases; testCase++) {
            const size_t n = Length(rng, testCase);
            const uint32_t pixelMode = rng.Below(5);
            const size_t width = 2 + rng.Below(40);
            std::vector<uint32_t> rowA(width), rowB(width);
            for (size_t i = 0; i < width; i++) {
                rowA[i] = Pixel(rng, pixelMode);
                rowB[i] = Pixel(rng, pixelMode);
            }
            std::vector<int32_t> xs(n + 1);
            std::vector<uint32_t> ws(n + 1);
            for (size_t i = 0; i < n; i++) {
                xs[i] = static_cast<int32_t>(rng.Below(static_cast<uint32_t>(width - 1)));
                const uint32_t pick = rng.Below(4);
                const uint32_t w1 = pick == 0 ? 0 : (pick == 1 ? 256 : rng.Below(257));
                ws[i] = (256 - w1) | (w1 << 16);
            }
            const uint32_t wy1 = rng.Below(3) == 0 ? 0 : rng.Below(256);
            std::vector<uint32_t> expect(n + 1);
            rgui_bilinear_row_scalar(rowA.data(), rowB.data(), wy1, xs.data(), ws.data(), n, expect.data());
            Buffer dstBuf(rng, n * 4, 4 * rng.Below(8));
            Buffer want = dstBuf;
            want.Put(expect.data(), n * 4);
            variant.fn(rowA.data(), rowB.data(), wy1, xs.data(), ws.data(), n, reinterpret_cast<uint32_t*>(dstBuf.Data()));
            if (!SameBytes(dstBuf, want)) {
                Report(variant.isa, testCase, "n " + std::to_string(n) + ", offset " + std::to_string(dstBuf.offset));
                break;
            }
        }
    }
}

// ---- transpose_pixels, reverse_pixels ----

using TransposeFn = void (*)(const uint32_t*, ptrdiff_t, uint32_t*, ptrdiff_t, size_t, size_t);

RGUI_TEST("kernels.transpose_pixels") {
    for (const auto& variant :
         Variants<TransposeFn>("kernels.transpose_pixels", rgui_transpose_pixels_sse2, rgui_transpose_pixels_avx2)) {
        Rng rng{0xA0761D6478BD642Full};
        for (int testCase = 0; testCase < kCases; testCase++) {
            const size_t w = testCase < 40 ? static_cast<size_t>(testCase) : rng.Below(50), h = rng.Below(50);
            const size_t srcStride = w + rng.Below(5), dstStride = h + rng.Below(5);
            const bool up = rng.Below(2) != 0, down = rng.Below(2) != 0;
            std::vector<uint32_t> src(srcStride * h + 1);
            for (uint32_t& pixel : src) pixel = rng.U32();
            Buffer out(rng, (dstStride * w + 1) * 4, 4 * rng.Below(8));
            Buffer expect = out;
            const auto run = [&](TransposeFn fn, Buffer& to) {
                uint32_t* const dst = reinterpret_cast<uint32_t*>(to.Data());
                const ptrdiff_t across = static_cast<ptrdiff_t>(srcStride), along = static_cast<ptrdiff_t>(dstStride);
                fn(up && h ? src.data() + (h - 1) * srcStride : src.data(), up ? -across : across,
                   down && w ? dst + (w - 1) * dstStride : dst, down ? -along : along, w, h);
            };
            run(rgui_transpose_pixels_scalar, expect);
            run(variant.fn, out);
            if (!SameBytes(out, expect)) {
                Report(variant.isa, testCase, "w " + std::to_string(w) + ", h " + std::to_string(h));
                break;
            }
        }
    }
    const uint32_t src[6] = {1, 2, 3, 4, 5, 6};   // two rows of three
    uint32_t dst[6] = {};
    rgui_transpose_pixels_scalar(src, 3, dst, 2, 3, 2);
    const uint32_t expect[6] = {1, 4, 2, 5, 3, 6};
    CHECK(std::memcmp(dst, expect, sizeof dst) == 0);
}

using ReverseFn = void (*)(uint32_t*, const uint32_t*, size_t);

RGUI_TEST("kernels.reverse_pixels") {
    for (const auto& variant : Variants<ReverseFn>("kernels.reverse_pixels", rgui_reverse_pixels_sse2, rgui_reverse_pixels_avx2)) {
        Rng rng{0xE7037ED1A0B428DBull};
        for (int testCase = 0; testCase < kCases; testCase++) {
            const size_t n = Length(rng, testCase);
            std::vector<uint32_t> src(n + 1), reversed(n + 1);
            for (uint32_t& pixel : src) pixel = rng.U32();
            rgui_reverse_pixels_scalar(reversed.data(), src.data(), n);
            Buffer out(rng, n * 4, 4 * rng.Below(8));
            Buffer expect = out;
            expect.Put(reversed.data(), n * 4);
            variant.fn(reinterpret_cast<uint32_t*>(out.Data()), src.data(), n);
            if (!SameBytes(out, expect) || (n > 0 && (reversed[0] != src[n - 1] || reversed[n - 1] != src[0]))) {
                Report(variant.isa, testCase, "n " + std::to_string(n));
                break;
            }
        }
    }
}

// ---- ycc_to_bgra ----

using YccFn = void (*)(const uint8_t* const*, uint32_t*, size_t);

RGUI_TEST("kernels.ycc") {
    for (const auto& variant : Variants<YccFn>("kernels.ycc", rgui_ycc_to_bgra_sse2, rgui_ycc_to_bgra_avx2)) {
        Rng rng{0xBF58476D1CE4E5B9ull};
        for (int testCase = 0; testCase < kCases; testCase++) {
            const size_t n = Length(rng, testCase);
            // Random samples, or only the extremes 0, 1, 127, 128, 254, 255.
            const bool extremes = rng.Below(4) == 0;
            std::vector<uint8_t> planes[3];
            Buffer planeBufs[3] = {Buffer(rng, n, rng.Below(32)), Buffer(rng, n, rng.Below(32)),
                                   Buffer(rng, n, rng.Below(32))};
            for (int p = 0; p < 3; p++) {
                planes[p].resize(n + 1);
                for (size_t i = 0; i < n; i++) {
                    static const uint8_t kEdges[] = {0, 1, 127, 128, 254, 255};
                    planes[p][i] = extremes ? kEdges[rng.Below(6)] : rng.Byte();
                }
                planeBufs[p].Put(planes[p].data(), n);
            }
            std::vector<uint32_t> dst(n + 1);
            const uint8_t* const refPlanes[3] = {planes[0].data(), planes[1].data(), planes[2].data()};
            rgui_ycc_to_bgra_scalar(refPlanes, dst.data(), n);
            Buffer dstBuf(rng, n * 4, 4 * rng.Below(8));
            Buffer expect = dstBuf;
            expect.Put(dst.data(), n * 4);

            const uint8_t* const asmPlanes[3] = {planeBufs[0].Data(), planeBufs[1].Data(), planeBufs[2].Data()};
            variant.fn(asmPlanes, reinterpret_cast<uint32_t*>(dstBuf.Data()), n);
            if (!SameBytes(dstBuf, expect)) {
                Report(variant.isa, testCase, "n " + std::to_string(n) + ", dst offset " + std::to_string(dstBuf.offset));
                break;
            }
        }
        // Every (Y, Cb, Cr) triple once.
        std::vector<uint8_t> ys(1 << 16), cbs(1 << 16), crs(1 << 16);
        bool ok = true;
        for (uint32_t y = 0; y < 256 && ok; y++) {
            for (uint32_t i = 0; i < (1u << 16); i++) {
                ys[i] = static_cast<uint8_t>(y);
                cbs[i] = static_cast<uint8_t>(i >> 8);
                crs[i] = static_cast<uint8_t>(i);
            }
            const uint8_t* const planes[3] = {ys.data(), cbs.data(), crs.data()};
            std::vector<uint32_t> expect(1 << 16), got(1 << 16);
            rgui_ycc_to_bgra_scalar(planes, expect.data(), expect.size());
            variant.fn(planes, got.data(), got.size());
            if (expect != got) {
                Report(variant.isa, -1, "exhaustive Y " + std::to_string(y));
                ok = false;
            }
        }
    }
}

// ---- rgb_to_bgra, cmyk_to_bgra ----

using SamplesFn = void (*)(const uint8_t*, uint32_t*, size_t);

// `fn` against `reference` at every length and offset a loop may start and end at.
void CheckSamples(const char* isa, SamplesFn fn, SamplesFn reference, size_t channels) {
    Rng rng{0x2545F4914F6CDD1Dull};
    for (int testCase = 0; testCase < kCases; testCase++) {
        const size_t n = Length(rng, testCase);
        std::vector<uint8_t> samples(n * channels + 1);
        for (uint8_t& sample : samples) sample = rng.Byte();
        Buffer src(rng, n * channels, rng.Below(32));
        src.Put(samples.data(), n * channels);
        std::vector<uint32_t> pixels(n + 1);
        reference(samples.data(), pixels.data(), n);
        Buffer dst(rng, n * 4, 4 * rng.Below(8));
        Buffer expect = dst;
        expect.Put(pixels.data(), n * 4);
        fn(src.Data(), reinterpret_cast<uint32_t*>(dst.Data()), n);
        if (!SameBytes(dst, expect)) {
            Report(isa, testCase, "n " + std::to_string(n));
            break;
        }
    }
}

RGUI_TEST("kernels.rgb") {
    for (const auto& variant : Variants<SamplesFn>("kernels.rgb", rgui_rgb_to_bgra_sse2, rgui_rgb_to_bgra_avx2)) {
        CheckSamples(variant.isa, variant.fn, rgui_rgb_to_bgra_scalar, 3);
    }
}

RGUI_TEST("kernels.cmyk") {
    for (const auto& variant : Variants<SamplesFn>("kernels.cmyk", rgui_cmyk_to_bgra_sse2, rgui_cmyk_to_bgra_avx2)) {
        CheckSamples(variant.isa, variant.fn, rgui_cmyk_to_bgra_scalar, 4);
        // Every magenta and yellow under 16 steps of cyan and of black.
        std::vector<uint8_t> inks(4 << 16);
        std::vector<uint32_t> expect(1 << 16), got(1 << 16);
        for (uint32_t at = 0; at < 256; at++) {
            for (uint32_t i = 0; i < (1u << 16); i++) {
                inks[4 * i] = static_cast<uint8_t>((at & 15) * 17);
                inks[4 * i + 1] = static_cast<uint8_t>(i >> 8);
                inks[4 * i + 2] = static_cast<uint8_t>(i);
                inks[4 * i + 3] = static_cast<uint8_t>((at >> 4) * 17);
            }
            rgui_cmyk_to_bgra_scalar(inks.data(), expect.data(), expect.size());
            variant.fn(inks.data(), got.data(), got.size());
            if (expect != got) {
                Report(variant.isa, -1, "exhaustive, plane " + std::to_string(at));
                break;
            }
        }
    }
}

// ---- the rows of images (gfx/kernels_image.h) ----

using rgui::gfx::ImageKernels;

// Runs `call` with the reference and each vector set over inputs of every length and at every place such values may have: a
// random source of `sourceBytes(n)`, read as `Source`, and a random target of `targetBytes(n)`, written as `Target`, which all
// start with the same bytes.
template <class Source, class Target, class SourceBytes, class TargetBytes, class Call>
void CheckImageKernel(const char* test, SourceBytes sourceBytes, TargetBytes targetBytes, Call call) {
    for (const auto& variant : Variants<const ImageKernels*>(test, &rgui::gfx::kImageSse2, &rgui::gfx::kImageAvx2)) {
        Rng rng{0x2545F4914F6CDD1Dull};
        for (int testCase = 0; testCase < kCases; testCase++) {
            const size_t n = Length(rng, testCase);
            Buffer source(rng, sourceBytes(n), sizeof(Source) * rng.Below(32 / sizeof(Source)));
            Buffer target(rng, targetBytes(n), sizeof(Target) * rng.Below(32 / sizeof(Target)));
            Buffer expect = target;
            const uint64_t seed = rng.Next();
            const Source* const from = reinterpret_cast<const Source*>(source.Data());
            call(*variant.fn, from, reinterpret_cast<Target*>(target.Data()), n, Rng{seed});
            call(rgui::gfx::kImageScalar, from, reinterpret_cast<Target*>(expect.Data()), n, Rng{seed});
            if (!SameBytes(target, expect)) {
                Report(variant.isa, testCase, std::string(test) + ", n " + std::to_string(n));
                break;
            }
        }
    }
}

RGUI_TEST("kernels.image_bits") {
    const auto packed = [](size_t n) { return (n + 7) / 8; };
    CheckImageKernel<uint8_t, uint32_t>("bitsToPixels", packed, [](size_t n) { return 4 * n; },
                                        [](const ImageKernels& k, const uint8_t* source, uint32_t* target, size_t n, Rng rng) {
                                            const uint32_t colors[2] = {rng.U32(), rng.U32()};
                                            k.bitsToPixels(source, colors, target, n);
                                        });
    for (int shift = 1; shift <= rgui::gfx::kMaxReduceShift; shift++) {
        // Rows as long as a scan's: the widest cells take 256 pixels a step.
        CheckImageKernel<uint8_t, uint16_t>(
            "countBits", [&](size_t n) { return packed(5 * n); },
            [&](size_t n) { return 2 * ((5 * n + (size_t(1) << shift) - 1) >> shift); },
            [&](const ImageKernels& k, const uint8_t* source, uint16_t* target, size_t n, Rng) {
                k.countBits(source, target, 5 * n, shift);
            });
    }
    for (const int bits : {1, 2, 4, 16}) {
        CheckImageKernel<uint8_t, uint8_t>(
            "unpackSamples", [&](size_t n) { return (n * static_cast<size_t>(bits) + 7) / 8; },
            [](size_t n) { return n; },
            [&](const ImageKernels& k, const uint8_t* source, uint8_t* target, size_t n, Rng) {
                k.unpackSamples(source, bits, target, n);
            });
    }
}

RGUI_TEST("kernels.image_sums") {
    CheckImageKernel<uint32_t, uint32_t>("meanOfFour", [](size_t n) { return 16 * n; }, [](size_t n) { return 4 * n; },
                                         [](const ImageKernels& k, const uint32_t* source, uint32_t* target, size_t n, Rng) {
                                             k.meanOfFour(source, source + 2 * n, target, n);
                                         });
    CheckImageKernel<uint32_t, uint16_t>("addPixels", [](size_t n) { return 4 * n; }, [](size_t n) { return 8 * n; },
                                         [](const ImageKernels& k, const uint32_t* source, uint16_t* target, size_t n, Rng) {
                                             k.addPixels(source, target, n);
                                         });
    for (int shift = 1; shift <= rgui::gfx::kMaxReduceShift; shift++) {
        for (const auto& variant :
             Variants<const ImageKernels*>("meanPixels", &rgui::gfx::kImageSse2, &rgui::gfx::kImageAvx2)) {
            Rng rng{77};
            for (size_t cells = 0; cells < 20; cells++) {
                // Up to the largest sum: 2^shift rows of 255.
                const uint32_t most = 255u << shift;
                std::vector<uint16_t> sums(4 * (cells << shift));
                for (uint16_t& sum : sums) sum = static_cast<uint16_t>(cells == 1 ? most : rng.Below(most + 1));
                std::vector<uint32_t> got(cells + 1, 7), expect(cells + 1, 7);
                variant.fn->meanPixels(sums.data(), got.data(), cells, shift);
                rgui::gfx::kImageScalar.meanPixels(sums.data(), expect.data(), cells, shift);
                if (got != expect) {
                    Report(variant.isa, static_cast<int>(cells), "meanPixels, shift " + std::to_string(shift));
                }
            }
        }
    }
}

RGUI_TEST("kernels.image_samples") {
    const auto once = [](size_t n) { return n; };
    const auto four = [](size_t n) { return 4 * n; };
    CheckImageKernel<uint8_t, uint32_t>("grayToPixels", once, four,
                                        [](const ImageKernels& k, const uint8_t* source, uint32_t* target, size_t n, Rng) {
                                            k.grayToPixels(source, target, n);
                                        });
    CheckImageKernel<uint8_t, uint8_t>("invertSamples", once, once,
                                       [](const ImageKernels& k, const uint8_t* source, uint8_t* target, size_t n, Rng) {
                                           k.invertSamples(source, target, n);
                                       });
    CheckImageKernel<uint8_t, uint8_t>(
        "doubleSamples", [](size_t n) { return (n + 1) / 2; }, once,
        [](const ImageKernels& k, const uint8_t* source, uint8_t* target, size_t n, Rng) {
            k.doubleSamples(source, target, n);
        });
    CheckImageKernel<uint8_t, uint8_t>("interleaveInks", four, four,
                                       [](const ImageKernels& k, const uint8_t* source, uint8_t* target, size_t n, Rng) {
                                           const uint8_t* const planes[4] = {source, source + n, source + 2 * n, source + 3 * n};
                                           k.interleaveInks(planes, target, n);
                                       });
    CheckImageKernel<uint32_t, uint8_t>("invertedInks", [](size_t n) { return 5 * n; }, four,
                                        [](const ImageKernels& k, const uint32_t* source, uint8_t* target, size_t n, Rng) {
                                            k.invertedInks(source, reinterpret_cast<const uint8_t*>(source + n), target, n);
                                        });
    CheckImageKernel<uint8_t, uint32_t>(
        "planesToPixels", [](size_t n) { return 3 * n; }, four,
        [](const ImageKernels& k, const uint8_t* source, uint32_t* target, size_t n, Rng) {
            const uint8_t* const planes[3] = {source, source + n, source + 2 * n};
            k.planesToPixels(planes, target, n);
        });
    CheckImageKernel<uint32_t, uint8_t>(
        "pixelsToRgb", four, [](size_t n) { return 3 * n; },
        [](const ImageKernels& k, const uint32_t* source, uint8_t* target, size_t n, Rng) { k.pixelsToRgb(source, target, n); });
    for (const size_t distance : {1u, 2u, 3u, 4u, 8u}) {
        CheckImageKernel<uint8_t, uint8_t>("addLeft", once, once,
                                           [&](const ImageKernels& k, const uint8_t*, uint8_t* target, size_t n, Rng) {
                                               k.addLeft(target, n, distance);
                                           });
    }
}

RGUI_TEST("kernels.image_masks") {
    CheckImageKernel<uint8_t, uint32_t>("clearKeyed", [](size_t n) { return 4 * n; }, [](size_t n) { return 4 * n; },
                                        [](const ImageKernels& k, const uint8_t* source, uint32_t* target, size_t n, Rng rng) {
                                            // Ranges wide enough that some pixels lie within all four.
                                            uint32_t low = 0, high = 0;
                                            for (int c = 0; c < 32; c += 8) {
                                                low |= rng.Below(64) << c;
                                                high |= (160 + rng.Below(96)) << c;
                                            }
                                            k.clearKeyed(source, low, high, target, n);
                                        });
    // Every colour under every mask, which is the lowest byte alone.
    std::vector<uint32_t> colors(1 << 16), masks(1 << 16);
    Rng rng{99};
    for (uint32_t i = 0; i < colors.size(); i++) {
        colors[i] = rgui::gfx::PackArgb(rng.Byte(), static_cast<uint8_t>(i), static_cast<uint8_t>(~i),
                                        static_cast<uint8_t>(i * 7));
        masks[i] = (rng.U32() & ~0xFFu) | i >> 8;
    }
    for (const auto& variant :
         Variants<const ImageKernels*>("premultiply", &rgui::gfx::kImageSse2, &rgui::gfx::kImageAvx2)) {
        std::vector<uint32_t> got = colors, expect = colors;
        variant.fn->premultiply(got.data(), masks.data(), got.size());
        rgui::gfx::kImageScalar.premultiply(expect.data(), masks.data(), expect.size());
        if (got != expect) Report(variant.isa, 0, "premultiply");
        // Every value of a matte with them: all that a channel can meet.
        for (uint32_t value = 0; value < 256; value++) {
            const uint32_t matte = value | (value * 85 & 255) << 8 | (value ^ 255) << 16;
            got = expect = colors;
            variant.fn->premultiplyMatte(got.data() + 1, masks.data() + 1, matte, got.size() - 1);
            rgui::gfx::kImageScalar.premultiplyMatte(expect.data() + 1, masks.data() + 1, matte, expect.size() - 1);
            if (got != expect) Report(variant.isa, static_cast<int>(matte), "premultiplyMatte");
        }
        // The same under every black, either turned around or not.
        std::vector<uint8_t> blacks(masks.size());
        for (size_t i = 0; i < blacks.size(); i++) blacks[i] = static_cast<uint8_t>(masks[i]);
        for (const auto& [flipColors, flipBlack] : {std::pair<uint8_t, uint8_t>{0, 0}, {255, 255}, {255, 0}}) {
            for (const size_t from : {0u, 1u, 65529u}) {
                got = expect = colors;
                variant.fn->multiplyInks(got.data() + from, blacks.data() + from, flipColors, flipBlack,
                                         got.size() - from);
                rgui::gfx::kImageScalar.multiplyInks(expect.data() + from, blacks.data() + from, flipColors, flipBlack,
                                                     expect.size() - from);
                if (got != expect) Report(variant.isa, static_cast<int>(from), "multiplyInks");
            }
        }
        for (size_t n = 0; n < 40; n++) {
            std::vector<uint32_t> pixels(n + 1, 0xFFFFFFFFu);
            CHECK_EQ(variant.fn->commonBits(pixels.data() + 1, n), 0xFFFFFFFFu);
            for (size_t i = 0; i < n; i++) {
                pixels[i + 1] = 0xFEFFFF7Fu;
                CHECK_EQ(variant.fn->commonBits(pixels.data() + 1, n), 0xFEFFFF7Fu);
                pixels[i + 1] = 0xFFFFFFFFu;
            }
        }
    }
}

// The colour of inks as the numbers of kInkCurves mean it, without rounding: the solid colours mixed in
// every ink, black over them.
double ExactInk(const uint8_t* ink, int channel) {
    const rgui::gfx::InkCurve& curve = rgui::gfx::kInkCurves[channel];
    const double c = ink[0] / 255.0, m = ink[1] / 255.0, y = ink[2] / 255.0, k = ink[3] / 255.0;
    const double solid = (128.0 * ((curve.paper - 5) / 64) + curve.y * y + curve.m * m + curve.my * m * y + curve.c * c +
                          curve.cy * c * y + curve.cm * c * m + curve.cmy * c * m * y) / 128;
    return solid * (1 - 0.9 * k) + (1 - c) * (1 - m) * (1 - y) * k * curve.black / 256;
}

RGUI_TEST("kernels.cmyk_colors") {
    std::vector<uint8_t> inks;
    for (int i = 0; i < 18 * 18 * 18 * 18; i++) {
        for (const int step : {1, 18, 18 * 18, 18 * 18 * 18}) inks.push_back(static_cast<uint8_t>(i / step % 18 * 15));
    }
    std::vector<uint32_t> pixels(inks.size() / 4);
    rgui_cmyk_to_bgra_scalar(inks.data(), pixels.data(), pixels.size());
    double worst = 0;
    for (size_t i = 0; i < pixels.size(); i++) {
        for (int channel = 0; channel < 3; channel++) {
            const double off = (pixels[i] >> (16 - 8 * channel) & 255) - ExactInk(&inks[4 * i], channel);
            worst = std::max(worst, off < 0 ? -off : off);
        }
    }
    CHECK(worst < 0.75);
    CHECK_EQ(pixels[0], 0xFFFFFFFFu);
}

// ---- mul_row, mul_row_by, mul_row_by_alpha ----

// All 65,536 pairs, then every length and offset, in place too.
RGUI_TEST("kernels.mul_row") {
    using MulFn = void (*)(uint8_t*, const uint8_t*, const uint8_t*, size_t);
    using ByFn = void (*)(uint8_t*, const uint8_t*, uint8_t, size_t);
    using AlphaFn = void (*)(uint8_t*, const uint8_t*, const uint32_t*, size_t);
    const auto rows = Variants<MulFn>("kernels.mul_row", rgui_mul_row_sse2, rgui_mul_row_avx2);
    const auto bys = Variants<ByFn>("kernels.mul_row", rgui_mul_row_by_sse2, rgui_mul_row_by_avx2);
    const auto alphas = Variants<AlphaFn>("kernels.mul_row", rgui_mul_row_by_alpha_sse2, rgui_mul_row_by_alpha_avx2);
    std::vector<uint8_t> all(256), other(256), expect(256), got(256);
    std::vector<uint32_t> pixels(256);
    for (size_t i = 0; i < 256; i++) all[i] = static_cast<uint8_t>(i);
    for (size_t v = 0; v < rows.size(); v++) {
        for (uint32_t k = 0; k < 256; k++) {
            std::fill(other.begin(), other.end(), static_cast<uint8_t>(k));
            for (uint32_t i = 0; i < 256; i++) pixels[i] = k << 24 | i * 0x010101u;
            for (uint32_t i = 0; i < 256; i++) expect[i] = static_cast<uint8_t>((i * k * 2 + 255) / 510);  // rounded
            rgui_mul_row_scalar(got.data(), all.data(), other.data(), 256);
            bool ok = got == expect;
            rows[v].fn(got.data(), all.data(), other.data(), 256);
            ok = ok && got == expect;
            bys[v].fn(got.data(), all.data(), static_cast<uint8_t>(k), 256);
            ok = ok && got == expect;
            alphas[v].fn(got.data(), all.data(), pixels.data(), 256);
            if (!ok || got != expect) Report(rows[v].isa, static_cast<int>(k), "products");
        }
        Rng rng{0xD1B54A32D192ED03ull};
        for (size_t n = 0; n < 140; n++) {
            Buffer a(rng, n, rng.Below(32)), b(rng, n, rng.Below(32)), p(rng, n * 4, 4 * rng.Below(8));
            Buffer out(rng, n, rng.Below(32));
            std::vector<uint32_t> alpha(n + 1);
            std::memcpy(alpha.data(), p.Data(), n * 4);
            const uint8_t k = rng.Byte();
            Buffer want = out;
            rgui_mul_row_scalar(want.Data(), a.Data(), b.Data(), n);
            rows[v].fn(out.Data(), a.Data(), b.Data(), n);
            bool ok = SameBytes(out, want);
            rgui_mul_row_by_scalar(want.Data(), out.Data(), k, n);
            bys[v].fn(out.Data(), out.Data(), k, n);
            ok = ok && SameBytes(out, want);
            rgui_mul_row_by_alpha_scalar(want.Data(), out.Data(), alpha.data(), n);
            alphas[v].fn(out.Data(), out.Data(), reinterpret_cast<const uint32_t*>(p.Data()), n);
            if (!ok || !SameBytes(out, want)) Report(rows[v].isa, static_cast<int>(n), "length");
        }
    }
}

// ---- shade_line, shade_circles, shade_channels ----

// A number of a gradient: of a usual size, tiny, huge, or none.
float Slope(Rng& rng) {
    const float part = static_cast<float>(rng.Range(-100000, 100000)) / 100000;
    switch (rng.Below(12)) {
    case 0: return part * 1e30f;
    case 1: return part * 1e-30f;
    case 2: return 0;
    case 3: return rng.Below(8) ? part * 3e38f : std::numeric_limits<float>::quiet_NaN();
    case 4: case 5: return part * 2000;
    default: return part * 8;
    }
}

RGUI_TEST("kernels.shade") {
    using rgui::gfx::CirclesRow;
    using LineFn = void (*)(uint32_t*, const uint32_t*, float, float, float, int, size_t);
    using CirclesFn = void (*)(uint32_t*, const uint32_t*, float, const CirclesRow*, int, size_t);
    using ChannelsFn = void (*)(uint32_t*, const float*, const float*, int, size_t);
    const auto lines = Variants<LineFn>("kernels.shade", rgui_shade_line_sse2, rgui_shade_line_sse2);  // for both
    const auto circles = Variants<CirclesFn>("kernels.shade", rgui_shade_circles_sse2, rgui_shade_circles_avx2);
    const auto channels = Variants<ChannelsFn>("kernels.shade", rgui_shade_channels_sse2, rgui_shade_channels_avx2);
    std::vector<uint32_t> steps(1026);
    for (uint32_t i = 0; i < steps.size(); i++) steps[i] = i * 0x01000193u;
    for (size_t v = 0; v < lines.size(); v++) {
        Rng rng{0xA24BAED4963EE407ull};
        for (int testCase = 0; testCase < 20 * kCases; testCase++) {
            const size_t n = Length(rng, testCase);
            const int x = rng.Range(0, 16000);
            const float last = static_cast<float>(rng.Range(1, 1025)), scale = rng.Below(2) ? 100.0f : 1.0f;
            const CirclesRow row{Slope(rng) * scale, Slope(rng), Slope(rng) * scale, Slope(rng), Slope(rng) * scale, Slope(rng),
                                 rng.Below(2) ? 1.0f : -1.0f};
            Buffer got(rng, n * 4, 4 * rng.Below(8));
            Buffer want = got;
            const auto pixels = [](Buffer& b) { return reinterpret_cast<uint32_t*>(b.Data()); };
            rgui_shade_line_scalar(pixels(want), steps.data(), last, row.u, row.du, x, n);
            lines[v].fn(pixels(got), steps.data(), last, row.u, row.du, x, n);
            const bool line = SameBytes(got, want);
            rgui_shade_circles_scalar(pixels(want), steps.data(), last, &row, x, n);
            circles[v].fn(pixels(got), steps.data(), last, &row, x, n);
            const bool circle = SameBytes(got, want);
            const float from[4] = {row.u, row.v, row.w, row.du * 9}, by[4] = {row.du, row.dv, row.dw, row.u / 9};
            rgui_shade_channels_scalar(pixels(want), from, by, x & 63, n);
            channels[v].fn(pixels(got), from, by, x & 63, n);
            if (!line || !circle || !SameBytes(got, want)) {
                Report(lines[v].isa, testCase, !line ? "line" : !circle ? "circles" : "channels");
                break;
            }
        }
    }
}

// ---- blend modes, between, scale, luminosity ----

using rgui::gfx::BlendKernels;
using rgui::gfx::BlendMode;

std::vector<Variant<const BlendKernels*>> BlendVariants(const char* test) {
    return Variants<const BlendKernels*>(test, &rgui::gfx::kBlendSse2, &rgui::gfx::kBlendAvx2);
}

// Every channel under every alpha over every channel of an opaque pixel, for the modes in whole numbers and
// in floats; then pixels of any alphas, premultiplied or not, at every length.
RGUI_TEST("kernels.blend_modes") {
    const BlendKernels& reference = rgui::gfx::kBlendScalar;
    for (const auto& variant : BlendVariants("kernels.blend_modes")) {
        for (size_t mode = 1; mode < static_cast<size_t>(BlendMode::Hue); mode++) {
            std::vector<uint32_t> under(256), src(256), expect, got;
            for (uint32_t d = 0; d < 256; d++) under[d] = 0xFF000000u | d << 16 | (255 - d) << 8 | (d ^ 0x55);
            bool ok = true;
            for (uint32_t sa = 0; sa < 256 && ok; sa++) {
                for (uint32_t s = 0; s <= sa && ok; s++) {
                    std::fill(src.begin(), src.end(), sa << 24 | s << 16 | s << 8 | s);
                    expect = got = under;
                    reference.modes[mode](expect.data(), src.data(), src.size());
                    variant.fn->modes[mode](got.data(), src.data(), src.size());
                    ok = expect == got && (sa > 0 || got == under);
                    for (const uint32_t pixel : got) ok = ok && pixel >> 24 == 255;
                    if (!ok) Report(variant.isa, static_cast<int>(mode), std::to_string(s) + " of " + std::to_string(sa));
                }
            }
            Rng rng{0x94D049BB133111EBull + mode};
            for (int testCase = 0; testCase < 2 * kCases && ok; testCase++) {
                const size_t n = Length(rng, testCase);
                std::vector<uint32_t> d(n + 1), s(n + 1);
                for (uint32_t& pixel : d) pixel = Pixel(rng, static_cast<uint32_t>(testCase % 3));
                for (uint32_t& pixel : s) pixel = Pixel(rng, static_cast<uint32_t>(testCase % 3));
                Buffer dst(rng, n * 4, 4 * rng.Below(8)), from(rng, n * 4, 4 * rng.Below(8));
                dst.Put(d.data(), n * 4);
                from.Put(s.data(), n * 4);
                Buffer want = dst;
                reference.modes[mode](d.data(), s.data(), n);
                want.Put(d.data(), n * 4);
                variant.fn->modes[mode](reinterpret_cast<uint32_t*>(dst.Data()),
                                        reinterpret_cast<const uint32_t*>(from.Data()), n);
                ok = SameBytes(dst, want);
                if (!ok) Report(variant.isa, testCase, "mode " + std::to_string(mode));
                // No channel of premultiplied pixels ends above its alpha: the next blend would overflow.
                for (size_t i = 0; i < n && testCase % 3 == 0; i++) {
                    for (int shift = 0; shift < 24; shift += 8) CHECK((d[i] >> shift & 255) <= d[i] >> 24);
                }
            }
        }
    }
}

// The modes against their formulas (ISO 32000-1 tables 136 and 137) in doubles, unpremultiplied.
RGUI_TEST("kernels.blend_formulas") {
    const auto light = [](double b, double s) { return s <= 0.5 ? 2 * b * s : b + (2 * s - 1) - b * (2 * s - 1); };
    const auto value = [&](size_t mode, double b, double s) -> double {
        switch (static_cast<BlendMode>(mode)) {
        case BlendMode::Multiply: return b * s;
        case BlendMode::Screen: return b + s - b * s;
        case BlendMode::Overlay: return light(s, b);
        case BlendMode::Darken: return std::min(b, s);
        case BlendMode::Lighten: return std::max(b, s);
        case BlendMode::ColorDodge: return b <= 0 ? 0.0 : s >= 1 ? 1.0 : std::min(1.0, b / (1 - s));
        case BlendMode::ColorBurn: return b >= 1 ? 1.0 : s <= 0 ? 0.0 : 1 - std::min(1.0, (1 - b) / s);
        case BlendMode::HardLight: return light(b, s);
        case BlendMode::SoftLight: {
            const double d = b <= 0.25 ? ((16 * b - 12) * b + 4) * b : std::sqrt(b);
            return s <= 0.5 ? b - (1 - 2 * s) * b * (1 - b) : b + (2 * s - 1) * (d - b);
        }
        case BlendMode::Difference: return b > s ? b - s : s - b;
        default: return b + s - 2 * b * s;
        }
    };
    Rng rng{99};
    for (size_t mode = 1; mode < static_cast<size_t>(BlendMode::Hue); mode++) {
        double worst = 0;
        for (int i = 0; i < 20000; i++) {
            const uint32_t s = Premultiplied(rng), d = i & 1 ? Premultiplied(rng) : Premultiplied(rng) | 0xFF000000u;
            uint32_t out = d;
            rgui::gfx::kBlendScalar.modes[mode](&out, &s, 1);
            const double sa = (s >> 24) / 255.0, da = (d >> 24) / 255.0;
            if (sa == 0 || da == 0) continue;
            const double cs = (s & 255) / 255.0, cd = (d & 255) / 255.0;
            const double want = cs * (1 - da) + cd * (1 - sa) + sa * da * value(mode, cd / da, cs / sa);
            const double off = (out & 255) - 255 * want, alpha = (out >> 24) - 255 * (sa + da - sa * da);
            worst = std::max({worst, off < 0 ? -off : off, alpha < 0 ? -alpha : alpha});
        }
        CHECK(worst < 0.51);
        if (worst >= 0.51) std::printf("  mode %zu: %.3f\n", mode, worst);
    }
    // The four that take the channels together: a grey takes no hue, a colour keeps its luminosity.
    const auto blend = [](BlendMode mode, uint32_t under, uint32_t over) {
        rgui::gfx::kBlendScalar.modes[static_cast<size_t>(mode)](&under, &over, 1);
        return under;
    };
    CHECK_EQ(blend(BlendMode::Hue, 0xFF808080u, 0xFFFF0000u), 0xFF808080u);
    CHECK_EQ(blend(BlendMode::Saturation, 0xFFC04020u, 0xFF777777u), 0xFF636363u);
    CHECK_EQ(blend(BlendMode::Color, 0xFF808080u, 0xFF0000FFu), 0xFF7070FFu);
    CHECK_EQ(blend(BlendMode::Luminosity, 0xFF336699u, 0xFFFFFFFFu), 0xFFFFFFFFu);
    CHECK_EQ(blend(BlendMode::Luminosity, 0xFF336699u, 0u), 0xFF336699u);
}

RGUI_TEST("kernels.blend_masks") {
    const BlendKernels& reference = rgui::gfx::kBlendScalar;
    for (const auto& variant : BlendVariants("kernels.blend_masks")) {
        // Every pair of channels under every share.
        std::vector<uint32_t> d(256), s(256), expect(256), got(256);
        std::vector<uint8_t> share(256), one(256), other(256);
        bool ok = true;
        for (uint32_t k = 0; k < 256 && ok; k++) {
            std::fill(share.begin(), share.end(), static_cast<uint8_t>(k));
            for (uint32_t v = 0; v < 256 && ok; v++) {
                for (uint32_t i = 0; i < 256; i++) {
                    d[i] = i * 0x01010101u;
                    s[i] = v * 0x01000100u | i << 16 | (255 - i);
                }
                expect = got = d;
                reference.between(expect.data(), s.data(), share.data(), 256);
                variant.fn->between(got.data(), s.data(), share.data(), 256);
                ok = expect == got && got[v] >> 24 == v;  // equal channels stay
                reference.scale(expect.data(), s.data(), share.data(), 256);
                variant.fn->scale(got.data(), s.data(), share.data(), 256);
                ok = ok && expect == got;
                if (!ok) Report(variant.isa, static_cast<int>(k), "channel " + std::to_string(v));
            }
        }
        Rng rng{0xBF58476D1CE4E5B9ull};
        for (int testCase = 0; testCase < kCases && ok; testCase++) {
            const size_t n = Length(rng, testCase);
            Buffer from(rng, n * 4, 4 * rng.Below(8)), k(rng, n, rng.Below(32));
            Buffer out(rng, n * 4, 4 * rng.Below(8)), bytes(rng, n, rng.Below(32));
            Buffer want = out, wantBytes = bytes;
            const auto pixels = [](Buffer& b) { return reinterpret_cast<uint32_t*>(b.Data()); };
            reference.between(pixels(want), pixels(from), k.Data(), n);
            variant.fn->between(pixels(out), pixels(from), k.Data(), n);
            ok = SameBytes(want, out);
            reference.scale(pixels(want), pixels(from), k.Data(), n);
            variant.fn->scale(pixels(out), pixels(from), k.Data(), n);
            ok = ok && SameBytes(want, out);
            const uint32_t ground = rng.U32();
            reference.luminosity(wantBytes.Data(), pixels(from), ground, n);
            variant.fn->luminosity(bytes.Data(), pixels(from), ground, n);
            ok = ok && SameBytes(wantBytes, bytes);
            if (!ok) Report(variant.isa, testCase, "length");
        }
    }
    const uint32_t colors[] = {0xFFFFFFFFu, 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0, 0x80800000u};
    uint8_t lum[6];
    reference.luminosity(lum, colors, 0xFF000000u, 6);
    CHECK(lum[0] == 255 && lum[1] == 77 && lum[2] == 150 && lum[3] == 28 && lum[4] == 0 && lum[5] == 39);
    reference.luminosity(lum, colors + 4, 0xFFFFFFFFu, 1);
    CHECK_EQ(int(lum[0]), 255);
}

// ---- idct_islow, reduceBlock ----

// A dequantized block: full-range int16, only extremes, typical JPEG magnitudes, or DC only.
void Block(Rng& rng, uint32_t mode, int16_t (&block)[64]) {
    for (int i = 0; i < 64; i++) {
        const int row = i / 8;
        const int column = i % 8;
        int32_t value = 0;
        switch (mode) {
        case 0: value = static_cast<int16_t>(rng.U32()); break;
        case 1: {
            static const int16_t kEdges[] = {-32768, 32767, 0, -1, 1, -32767, 16384, -16384};
            value = kEdges[rng.Below(8)];
            break;
        }
        case 2: {
            // Quantized values shrinking with frequency (many zero), times a quantizer step.
            const int32_t limit = 1024 >> (row + column < 10 ? row + column : 10);
            const int32_t q = rng.Range(1, 64);
            value = rng.Below(3) == 0 ? 0 : rng.Range(-limit, limit) * q;
            break;
        }
        default: value = i == 0 ? rng.Range(-1024, 1023) * rng.Range(1, 16) : 0; break;
        }
        block[i] = static_cast<int16_t>(value < -32768 ? -32768 : (value > 32767 ? 32767 : value));
    }
}

RGUI_TEST("kernels.idct") {
    Rng rng{0x94D049BB133111EBull};
    for (int testCase = 0; testCase < kCases; testCase++) {
        int16_t block[64];
        Block(rng, rng.Below(4), block);
        const size_t stride = 8 + rng.Below(33);
        const size_t outBytes = 7 * stride + 8;
        Buffer outBuf(rng, outBytes, rng.Below(32));
        Buffer inBuf(rng, sizeof(block), 2 * rng.Below(16));
        inBuf.Put(block, sizeof(block));
        const Buffer inBefore = inBuf;
        std::vector<uint8_t> out(outBuf.Data(), outBuf.Data() + outBytes);
        rgui_idct_islow_scalar(block, out.data(), stride);
        Buffer expect = outBuf;
        expect.Put(out.data(), outBytes);

        rgui_idct_islow_sse2(reinterpret_cast<const int16_t*>(inBuf.Data()), outBuf.Data(), stride);
        if (!SameBytes(outBuf, expect) || !SameBytes(inBuf, inBefore)) {
            Report("sse2", testCase, "stride " + std::to_string(stride) + ", offsets " + std::to_string(inBuf.offset) +
                                         "/" + std::to_string(outBuf.offset));
            break;
        }
    }
}

RGUI_TEST("kernels.image_dequantize") {
    // Every level by every divisor of 8 bits, and by some of 16 at the ends.
    std::vector<uint16_t> divisors;
    for (int i = 0; i < 256; i++) divisors.push_back(static_cast<uint16_t>(i));
    for (const int i : {257, 1000, 32767, 32768, 32769, 40000, 65534, 65535}) {
        divisors.push_back(static_cast<uint16_t>(i));
    }
    for (const auto& variant :
         Variants<const ImageKernels*>("dequantize", &rgui::gfx::kImageSse2, &rgui::gfx::kImageAvx2)) {
        bool same = true;
        for (size_t first = 0; first < divisors.size(); first++) {
            uint16_t table[64];
            for (size_t i = 0; i < 64; i++) table[i] = divisors[(first + i) % divisors.size()];
            for (int level = -32768; level < 32768; level += 64) {
                int16_t levels[64], got[64], expect[64];
                for (int i = 0; i < 64; i++) levels[i] = static_cast<int16_t>(level + i);
                variant.fn->dequantize(levels, table, got);
                rgui::gfx::kImageScalar.dequantize(levels, table, expect);
                same = same && std::memcmp(got, expect, sizeof got) == 0;
            }
        }
        if (!same) Report(variant.isa, 0, "dequantize");
    }
}

RGUI_TEST("kernels.image_blocks") {
    // Random blocks, and every value of each coefficient alone.
    for (const auto& variant :
         Variants<const ImageKernels*>("reduceBlock", &rgui::gfx::kImageSse2, &rgui::gfx::kImageAvx2)) {
        Rng rng{0xBF58476D1CE4E5B9ull};
        for (int testCase = 0; testCase < 4 * kCases; testCase++) {
            int16_t block[64];
            Block(rng, rng.Below(4), block);
            const int shift = 1 + static_cast<int>(rng.Below(2));
            const size_t side = size_t(8) >> shift, stride = side + rng.Below(33);
            Buffer got(rng, (side - 1) * stride + side, rng.Below(32));
            Buffer expect = got;
            variant.fn->reduceBlock(block, got.Data(), stride, shift);
            rgui::gfx::kImageScalar.reduceBlock(block, expect.Data(), stride, shift);
            if (!SameBytes(got, expect)) {
                Report(variant.isa, testCase, "reduceBlock, shift " + std::to_string(shift));
                break;
            }
        }
        bool same = true;
        for (int i = 0; i < 64 && same; i++) {
            for (int value = -32768; value < 32768 && same; value += i == 0 ? 1 : 29) {
                int16_t block[64] = {};
                block[i] = static_cast<int16_t>(value);
                for (const int shift : {1, 2}) {
                    uint8_t got[16] = {}, expect[16] = {};
                    variant.fn->reduceBlock(block, got, size_t(8) >> shift, shift);
                    rgui::gfx::kImageScalar.reduceBlock(block, expect, size_t(8) >> shift, shift);
                    same = same && std::memcmp(got, expect, sizeof got) == 0;
                }
            }
            if (!same) Report(variant.isa, i, "reduceBlock, one coefficient");
        }
    }
    // The means themselves: those of the transform at full size, but for its own roundings, where nothing is clamped.
    Rng rng{42};
    int most = 0;
    for (int testCase = 0; testCase < 20000; testCase++) {
        int16_t block[64];
        for (int i = 0; i < 64; i++) block[i] = static_cast<int16_t>(rng.Range(-160, 160) >> (i / 8 + i % 8) / 2);
        uint8_t full[64];
        rgui_idct_islow_scalar(block, full, 8);
        if (*std::min_element(full, full + 64) == 0 || *std::max_element(full, full + 64) == 255) continue;
        for (const int shift : {1, 2}) {
            const int side = 8 >> shift;
            uint8_t means[16];
            rgui::gfx::kImageScalar.reduceBlock(block, means, static_cast<size_t>(side), shift);
            for (int i = 0; i < side * side; i++) {
                int sum = 0;
                for (int j = 0; j < 1 << 2 * shift; j++) {
                    sum +=
                        full[((i / side << shift) + (j >> shift)) * 8 + (i % side << shift) + (j & ((1 << shift) - 1))];
                }
                most = std::max(most, std::abs(((sum + (1 << (2 * shift - 1))) >> 2 * shift) - means[i]));
            }
        }
    }
    CHECK_EQ(most, 1);
}

} // namespace
