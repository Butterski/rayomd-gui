// SPDX-License-Identifier: Apache-2.0
// Internal interfaces of the JPEG 2000 decoder (pdf/jpx.h), from RayoPDF (Apache-2.0, same authors),
// src/image/jpx_internal.h at commit 90736c6: the codestream decoder
// (jpx_codestream.cpp), tier-1 code-block decoding (jpx_t1.cpp) and the inverse wavelet and
// component transforms (jpx_dwt.cpp).
#pragma once

#include "common/compiler.h"
#include "pdf/bigendian.h"
#include "pdf/pagework.h"
#include "pdf/room.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rgui::pdf::jpx {

enum class Result : uint8_t {
    Ok,
    Unsupported,  // a feature of Part 2 or HTJ2K, or more than 16 bits
    TooLarge,     // at this size
    TooMany,      // code-blocks or precincts of a tile, at whatever size
    Corrupt,
    Stopped,      // the page's work is spent
};

constexpr int kMaxComponents = 256;
constexpr int kMaxLevels = 32;
constexpr int kMaxPrecision = 16;

inline uint32_t CeilDiv(uint32_t a, uint32_t b) { return static_cast<uint32_t>((uint64_t(a) + b - 1) / b); }
inline uint32_t CeilDivPow2(uint32_t a, uint32_t n) {
    return static_cast<uint32_t>((uint64_t(a) + (uint64_t(1) << n) - 1) >> n);
}

// ------------------------------------------------------------------------------------- tier-1

// Code-block styles (COD/COC SPcod, T.800 table A.19).
constexpr uint8_t kStyleBypass = 0x01;
constexpr uint8_t kStyleReset = 0x02;
constexpr uint8_t kStyleTermAll = 0x04;
constexpr uint8_t kStyleCausal = 0x08;
constexpr uint8_t kStylePredictable = 0x10;
constexpr uint8_t kStyleSegmentation = 0x20;
constexpr uint8_t kStyleHt = 0x40;  // HTJ2K (T.814): not supported

// One code-block to decode. `data` holds the concatenated segments and has two writable bytes past
// its end (the decoder puts a 0xFF 0xFF marker after each segment, as OpenJPEG does, and restores
// the bytes).
struct CodeBlockJob {
    uint8_t* data = nullptr;
    const uint32_t* segmentLengths = nullptr;
    const uint32_t* segmentPasses = nullptr;
    int segments = 0;
    int width = 0;
    int height = 0;
    int orientation = 0;  // 0 LL, 1 HL, 2 LH, 3 HH
    int bitplanes = 0;    // the code-block's magnitude bit-planes (Mb + 1 - zero bit-planes)
    int roiShift = 0;
    uint8_t style = 0;
};

// Scratch buffers reused across code-blocks.
class T1Decoder {
public:
    // Decodes into `out` (width x height, row-major): the coefficients with one fractional bit
    // (twice the magnitude, reconstructed at the midpoint of the decoded interval), after the ROI
    // shift. Corrupt when the code-block has too many bit-planes to represent. Every pass is paid.
    Result Decode(const CodeBlockJob& job, int32_t* out, PageWork& work);

private:
    std::vector<uint32_t> flags_;
};

// ------------------------------------------------------------------------------ transforms

// Samples kept from tile to tile, not cleared: whoever takes them writes every one before it is read.
template <typename T>
class SampleBuffer {
public:
    // Null without memory.
    T* Resize(size_t count) {
        if (count > capacity_) {
            data_.reset();
            data_ = NewRoom<T>(count);
            capacity_ = data_ ? count : 0;
        }
        return data_.get();
    }
    T* Data() { return data_.get(); }

private:
    Room<T> data_;
    size_t capacity_ = 0;
};

// One resolution step of the inverse 2-D wavelet transform: the region (width x height) holds the lower resolution's
// LL (lowWidth x lowHeight) at the top left, HL to its right, LH below and HH at the bottom right. xOdd/yOdd: the
// parity of the resolution's first column and row on its grid.
struct Step {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t lowWidth = 0;
    uint32_t lowHeight = 0;
    bool xOdd = false;
    bool yOdd = false;
};
// In place on `data` (row stride `stride`); false once the work stops.
bool Inverse53(int32_t* data, size_t stride, const Step& step, SampleBuffer<int32_t>& scratch, PageWork& work);
bool Inverse97(float* data, size_t stride, const Step& step, SampleBuffer<int32_t>& scratch, PageWork& work);

// Inverse reversible and irreversible component transforms on three equal-size planes.
void InverseRct(int32_t* c0, int32_t* c1, int32_t* c2, size_t count);
void InverseIct(float* c0, float* c1, float* c2, size_t count);

// DC level shift and clipping to [low, high], from integer or floating-point (rounded to nearest
// even as lrintf does) coefficients, into int32 samples.
void ShiftClamp(const int32_t* in, int32_t* out, size_t count, int32_t shift, int32_t low, int32_t high);
void ShiftClampFloat(const float* in, int32_t* out, size_t count, int32_t shift, int32_t low, int32_t high);
// The same for 8-bit unsigned components (shift 128, clipping to [0, 255]), into bytes.
void ShiftClampBytes(const int32_t* in, uint8_t* out, size_t count);
void ShiftClampFloatBytes(const float* in, uint8_t* out, size_t count);

// A code-block's coefficients (one fractional bit, tier-1's output) into the tile: halved,
// truncating toward zero as C division does (5/3), or converted to float and multiplied by `step`
// (9/7), one row of `count` samples.
void Dequantize53(const int32_t* in, int32_t* out, size_t count);
void Dequantize97(const int32_t* in, float* out, size_t count, float step);

// ------------------------------------------------------------------------------ codestream

struct ComponentInfo {
    uint32_t dx = 1;
    uint32_t dy = 1;
    int precision = 8;
    bool isSigned = false;
};

struct CodestreamInfo {
    uint32_t x0 = 0;  // image area on the reference grid (SIZ)
    uint32_t y0 = 0;
    uint32_t x1 = 0;
    uint32_t y1 = 0;
    int levels = 0;   // the fewest decomposition levels of a component, in the main header or a tile's
    std::vector<ComponentInfo> components;
};

// One decoded tile component at the decoded resolution, `width` x `height` at (x0, y0) of the
// component's reduced grid: its coefficients after the inverse wavelet and component transforms
// (integers with the 5/3 wavelet, floats with the 9/7), which Row turns into samples a row at a
// time.
struct TileComponent {
    const int32_t* ints = nullptr;
    const float* floats = nullptr;
    size_t stride = 0;
    uint32_t x0 = 0;
    uint32_t y0 = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t shift = 0;  // the DC level shift and the clipping range
    int32_t low = 0;
    int32_t high = 0;

    // The first `count` samples of row j (DC level shifted and clipped) into `out`.
    void Row(uint32_t j, uint32_t count, int32_t* out) const {
        if (floats) ShiftClampFloat(floats + size_t(j) * stride, out, count, shift, low, high);
        else ShiftClamp(ints + size_t(j) * stride, out, count, shift, low, high);
    }

    // The same as bytes, for an 8-bit unsigned component (shift 128, low 0, high 255).
    void RowBytes(uint32_t j, uint32_t count, uint8_t* out) const {
        if (floats) ShiftClampFloatBytes(floats + size_t(j) * stride, out, count);
        else ShiftClampBytes(ints + size_t(j) * stride, out, count);
    }
};

class TileSink {
public:
    // The components of a tile, all that the codestream has; false to stop.
    virtual bool Tile(const TileComponent* components) = 0;

protected:
    ~TileSink() = default;
};

// The most samples of a tile, at the decoded resolution, which are held at once with four bytes each.
constexpr uint64_t kMaxTileSamples = uint64_t(1) << 26;

// Reads the headers only.
Result ReadMainHeader(const uint8_t* data, size_t size, CodestreamInfo& info, PageWork& work);

// Decodes the codestream tile by tile into `sink`, at 1/2^`reduce` of its size, at most the fewest levels. Ok, with
// `damaged`, for data that breaks: what a tile's packets gave until then is decoded, a tile without any left out.
Result DecodeCodestream(const uint8_t* data, size_t size, int reduce, PageWork& work, TileSink& sink, bool& damaged);

} // namespace rgui::pdf::jpx
