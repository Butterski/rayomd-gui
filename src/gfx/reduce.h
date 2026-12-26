// SPDX-License-Identifier: Apache-2.0
// An image at 1/2^shift of its size from its rows, top to bottom, without holding them: each pixel of
// the result is the rounded mean of its square of 2^shift x 2^shift premultiplied pixels (of those
// the image has, at its right and lower edges). What is held is the result and one row of sums.
#pragma once

#include "gfx/surface.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rgui::gfx {

inline constexpr int kMaxReduceShift = 6;

// ceil(size / 2^shift).
inline constexpr int ReducedSize(int size, int shift) {
    return static_cast<int>((static_cast<int64_t>(size) + (int64_t(1) << shift) - 1) >> shift);
}

// Rows of pixels.
class Reducer {
public:
    // Sizes `out`, which must outlive the reducer, for an image of `width` x `height`, both at least
    // 1, and `shift` 0 to kMaxReduceShift. Its `opaque` is the caller's to say.
    Reducer(int width, int height, int shift, Image& out);

    // Where the next row may be made: in the result itself when nothing is reduced.
    uint32_t* Room() { return shift_ == 0 ? Target() : room_.data() + (shift_ == 1 && added_ == 1 ? width_ : 0); }
    // The next row, `width` pixels, in Room() or elsewhere, where it stays until the next; at most `height` of them.
    void Add(const uint32_t* row);
    // The image ends before its height: the next row of the result is `pixel`, but that of squares which had some of
    // their rows, the mean of those. False once the result is whole.
    bool FillRow(uint32_t pixel);

private:
    uint32_t* Target() { return out_.pixels.data() + static_cast<size_t>(done_) * static_cast<size_t>(out_.width); }
    void Finish();

    Image& out_;
    const int width_;
    const int shift_;
    int left_;       // rows still to come
    int added_ = 0;  // rows in sums_
    int done_ = 0;   // rows of the result
    const uint32_t* above_ = nullptr;  // shift 1: the first of two rows
    std::vector<uint32_t> room_;       // a row; two of them for shift 1
    std::vector<uint16_t> sums_;  // a channel of a column over the rows added, at most 64 x 255
};

// Rows of bits, most significant first, each the one or the other of two colours: the result a Reducer
// gives for their pixels, by counting bits. `shift` 1 to kMaxReduceShift.
class BitReducer {
public:
    BitReducer(int width, int height, int shift, const uint32_t* colors, Image& out);

    void Add(const uint8_t* bits);
    bool FillRow(uint32_t pixel);

private:
    uint32_t Mixed(uint32_t ones, uint32_t pixels) const;
    void Finish();

    Image& out_;
    const int width_;
    const int shift_;
    const uint32_t colors_[2];
    int left_;
    int added_ = 0;
    int done_ = 0;
    std::vector<uint16_t> counts_;  // of the ones in each square
    std::vector<uint32_t>
        mixed_;  // the pixel of each count of a whole square, where there are more of them than counts
};

} // namespace rgui::gfx
