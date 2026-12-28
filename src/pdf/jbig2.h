// SPDX-License-Identifier: Apache-2.0
// The JBIG2Decode filter (ISO 32000-1 section 7.4.7; ITU-T T.88, the embedded organisation: segments without a file
// header, those of /JBIG2Globals first). From RayoPDF (Apache-2.0, same authors), src/image/jbig2.h at commit 90736c6;
// its globals are decoded once here for every image that names them, and its work is a page's.
//
// - Read are symbol dictionaries and text regions (arithmetic and Huffman, refinement and aggregates, retained
//   contexts, standard and own tables), pattern dictionaries and halftones, generic regions (MMR through pdf/ccitt.h,
//   arithmetic with templates 0 to 3, TPGDON, any AT pixels, data of unknown length), refinement regions, stripes and
//   pages of unknown height. Other segments are skipped. The template of 12 AT pixels (amendment 2) is not read.
// - The image is the first page's bitmap, a bit a pixel, 0 for black. A region goes into it by its own operator.
// - A segment that breaks ends the stream: the page is what the ones before made of it, and "damaged". A generic
//   region keeps the rows before the damage.
// - The page and every other bitmap has at most 32 MiB; what a decode keeps, 64 MiB; symbols of a dictionary, lines
//   of a code table, segments and references are bounded, and nothing recurses. An arithmetic decoder that went on
//   past the end of its data stops its region. The bitmap of the page is held whole, a bit a pixel.
#pragma once

#include "pdf/image_rows.h"
#include "pdf/pagework.h"
#include "pdf/stream_rows.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace rgui::pdf {

// The segments of a /JBIG2Globals stream, decoded: dictionaries that any number of images, on any thread, refer to.
class Jbig2Globals;
// nullptr when they cannot be read, or `work` stops.
std::shared_ptr<const Jbig2Globals> ReadJbig2Globals(const uint8_t* data, size_t size, PageWork& work);
// What they hold, for a cache.
size_t BytesOf(const Jbig2Globals& globals);

// An image's rows from JBIG2 data, decoded here, with `globals` or nullptr. The filter's bytes are taken as they come
// where its rows have another size than the image's. nullptr, with `reason`, for what gives no page.
std::unique_ptr<ImageRows> OpenJbig2(const uint8_t* data, size_t size, const Jbig2Globals* globals,
                                     const RowShape& shape, PageWork& work, std::string* reason);

} // namespace rgui::pdf
