// SPDX-License-Identifier: Apache-2.0
// The JPXDecode filter (ISO 32000-1 section 7.4.9): JPEG 2000 (ITU-T T.800), JP2 files and bare codestreams. From
// RayoPDF (Apache-2.0, same authors), src/image/jpx.h at commit 90736c6; here on one thread, within a page's work, with
// eight bits a sample, and what comes before damage is kept.
//
// - Read is all of Part 1's codestream: tiles and tile-parts, the five progressions and their changes, layers,
//   precincts, every style of code-blocks, regions of interest, both wavelets, both component transforms, components
//   of any size and 1 to 16 bits. Extensions (Part 2, HTJ2K) fail with "filter:JPXDecode".
// - The coefficients, wavelets and their single-precision arithmetic are OpenJPEG's, bit for bit.
// - The channels are those of the JP2 header: through its palette, colours by their channel definitions, sYCC as RGB.
//   Samples of another depth are scaled to 8 bits (a palette's indices are not).
// - A picture drawn smaller is made from the first resolutions alone. A tile is held whole at that resolution, four
//   bytes a sample, at most 2^26 of them, and the picture, a byte a sample, at most kMaxJpxPixels and kMaxJpxSamples.
// - Packets that break end their tile, whose other data is decoded; tiles without any are white.
#pragma once

#include "pdf/image_rows.h"
#include "pdf/pagework.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace rgui::pdf {

inline constexpr uint64_t kMaxJpxPixels = uint64_t(1) << 25;
inline constexpr uint64_t kMaxJpxSamples = 5 * kMaxJpxPixels;  // of all channels: four inks and an opacity

struct JpxUse {
    int components = 0;       // of the PDF's /ColorSpace, which goes before the file's; 0 without one
    bool indexed = false;     // it is Indexed: the samples are indices, and no palette of the file's is used
    bool rgb = false;         // three colours are wanted as pixels, by NextPixels
    int opacity = 0;          // the PDF's /SMaskInData: 1 takes the file's opacity, 2 one the colours are multiplied by
    int level = 0;            // the picture at 1/2^level of its size, as far as the file has resolutions
};

// An image's rows from JPEG 2000 data, which is decoded here. `applied`: the halvings made. nullptr, with `reason`, for
// what gives no picture.
std::unique_ptr<ImageRows> OpenJpx(const uint8_t* data, size_t size, const JpxUse& use, PageWork& work, int& applied,
                                   std::string* reason);

} // namespace rgui::pdf
