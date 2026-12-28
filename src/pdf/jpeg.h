// SPDX-License-Identifier: Apache-2.0
// The JPEG decoder of DCTDecode images: baseline and extended sequential (SOF0, SOF1) and
// progressive (SOF2) Huffman-coded JPEG with 8-bit samples and 1, 3 or 4 components, sampling
// factors 1 or 2 per axis, restart intervals. Arithmetic coding (SOF9-SOF15, DAC), 12-bit
// samples, lossless and hierarchical frames, and DNL fail with a reason.
//
// The output matches libjpeg's `djpeg -dct int -nosmooth`: the islow integer IDCT
// (gfx::IdctBlock), chroma upsampled by replication, the libjpeg YCbCr constants
// (gfx::ActiveKernels().yccToBgra). Dequantized coefficients are saturated to int16 before the
// IDCT.
//
// Colour models, chosen as libjpeg does from the Adobe APP14 marker's transform byte:
// - 1 component: gray.
// - 3 components: YCbCr, unless APP14 says transform 0, or without APP14 and JFIF markers the
//   components are named R, G and B, then RGB.
// - 4 components: YCCK when APP14 says transform 2, otherwise CMYK. With an APP14 marker the
//   samples are Adobe-inverted (Adobe stores 255 - ink), so R = c * k / 255; without one they are
//   plain ink amounts, so R = (255 - c) * (255 - k) / 255 (G from m, B from y the same way).
//   Each product is rounded to nearest as (t + (t >> 8)) >> 8 with t = a * b + 128 (gfx::Mul255),
//   which equals round(a * b / 255) for every pair of bytes (no ties) and so djpeg's
//   (int)(a * b / 255.0 + 0.5). YCCK is first turned into Adobe CMYK as libjpeg does:
//   c = 255 - R'(Y, Cr), m = 255 - G'(Y, Cb, Cr), y = 255 - B'(Y, Cb) with R', G', B' the
//   clamped YCbCr conversion, k as stored.
//
// Failures return false and set `reason` to a short token ("jpeg-arithmetic", "jpeg-12-bit",
// "jpeg-dnl", "jpeg-truncated", "jpeg-corrupt", ...), which callers report as `image:<reason>`.
// Every read is bounds-checked; buffers are sized from validated headers (no dimension 0 or
// above 65535, at most 2^28 pixels, no more blocks than the data could code). Work is bounded
// apart from the data size, which progressive scans do not bound (an end-of-band run codes
// 32767 blocks in a few bits): at most 1000 scans, which together visit each coefficient of the
// frame at most 32 times ("jpeg-too-much-work").
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "gfx/surface.h"
#include "pdf/image_rows.h"
#include "pdf/pagework.h"

namespace rgui::pdf {

struct JpegInfo {
    int width = 0;
    int height = 0;
    int components = 0;  // 1, 3 or 4
    bool progressive = false;
};

// Reads the markers up to the frame header. False (with a reason) when there is no supported
// frame header: the same checks the decoder makes before it decodes anything.
bool ReadJpegInfo(const uint8_t* data, size_t size, JpegInfo& info, std::string* reason);

// What the rows of a JPEG are to be.
enum class JpegColors : uint8_t {
    Own,      // pixels, by the file's own colour model
    Rgb,      // pixels for three components, samples otherwise
    Samples,  // gray, RGB or CMYK samples; inks as they are stored (a PDF's /Decode inverts them, not Adobe's marker)
};

struct JpegUse {
    JpegColors colors = JpegColors::Own;
    // s in 0..3: the image at 1/2^s of its size, ceil(width / 2^s) by ceil(height / 2^s), each sample the
    // rounded mean of a 2^s x 2^s square of its block, made from the coefficients (no sample of the full size is
    // made, nor clamped before the mean), the colour model applied after. A component with half the columns and rows
    // of the others is reduced by half as much: each of its samples is that of the others' square.
    int scaleShift = 0;
    // A PDF's /ColorTransform, 0 or 1, which counts where the file has no Adobe marker; -1 for none.
    int transform = -1;
};

inline constexpr size_t kMaxWholeJpegBytes = size_t(256) << 20;

// Opens a JPEG as rows. One whose first scan has every component of a sequential frame is decoded as
// its rows are asked for, a row of MCUs held; the scans of any other are decoded here, at most
// kMaxWholeJpegBytes: a progressive frame's coefficients are held, or the samples of a sequential one.
// Where the data breaks the rows end, or for a file decoded here show what its scans gave until then,
// with `damaged` set. nullptr, with `reason`, for what has no picture, and "budget" when `work` stops.
std::unique_ptr<ImageRows> OpenJpeg(const uint8_t* data, size_t size, const JpegUse& use, PageWork& work,
                                    std::string* reason);

// Decodes a whole JPEG to opaque pixels 0xFFRRGGBB by its own colour model, at 1/2^scaleShift of its
// size as OpenJpeg does; sets out.width, out.height, out.pixels and out.opaque (id and version are the
// caller's). False, `out` left unchanged, for damage of any kind too.
bool DecodeJpeg(const uint8_t* data, size_t size, gfx::Image& out, std::string* reason, int scaleShift = 0);

} // namespace rgui::pdf
