// SPDX-License-Identifier: Apache-2.0
// What every codec of images becomes: rows of samples, top to bottom, one at a time, so that no
// picture is held but the one drawn. The readers are pdf/stream_rows.h (Flate and what is stored), pdf/jpeg.h,
// pdf/jpx.h, pdf/ccitt.h and pdf/jbig2.h; pdf/images.h reads them.
#pragma once

#include <cstdint>

namespace rgui::pdf {

class ImageRows {
public:
    virtual ~ImageRows() = default;

    int width = 0;
    int height = 0;
    int components = 1;
    int bits = 8;          // of a sample: 1, 2, 4, 8 or 16
    bool pixels = false;   // the rows are pixels, by NextPixels, not samples, by Next
    bool damaged = false;  // the data broke: what is given is what was read before that
    // Whether the data has an opacity of its own: beside the colours, or multiplied into them already.
    enum class Opacity : uint8_t { None, Straight, Multiplied } opacity = Opacity::None;

    // The next row, `width` pixels of packed samples from the most significant bit on, valid until the
    // next call; nullptr at the end, at damage and once the PageWork it was opened with stops.
    virtual const uint8_t* Next() = 0;
    // The next row as `width` opaque pixels; false where Next gives nullptr.
    virtual bool NextPixels(uint32_t*) { return false; }
    // The opacities of the row given last, a byte each, where there are any.
    virtual const uint8_t* OpacityRow() const { return nullptr; }
};

} // namespace rgui::pdf
