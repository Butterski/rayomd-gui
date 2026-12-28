// SPDX-License-Identifier: Apache-2.0
#include "gfx/reduce.h"

#include "gfx/kernels.h"

#include <algorithm>

namespace rgui::gfx {
namespace {

void SizeFor(Image& out, int width, int height, int shift) {
    out.width = ReducedSize(width, shift);
    out.height = ReducedSize(height, shift);
    out.pixels.resize(static_cast<size_t>(out.width) * static_cast<size_t>(out.height));
}

bool FillNext(Image& out, int& done, uint32_t pixel) {
    if (done == out.height) return false;
    std::fill_n(out.pixels.begin() + static_cast<std::ptrdiff_t>(done) * out.width, out.width, pixel);
    done++;
    return true;
}

} // namespace

Reducer::Reducer(int width, int height, int shift, Image& out)
    : out_(out), width_(width), shift_(shift), left_(height) {
    SizeFor(out, width, height, shift);
    if (shift > 0) {
        room_.resize((shift == 1 ? 2 : 1) * static_cast<size_t>(width));
        sums_.resize(4 * static_cast<size_t>(width));
    }
}

void Reducer::Add(const uint32_t* row) {
    left_--;
    if (shift_ == 0) {
        if (row != Target()) std::copy_n(row, width_, Target());
        done_++;
        return;
    }
    if (shift_ == 1 && added_ + left_ > 0) {
        // Two rows are reduced together, without sums; a last one alone as any other.
        if (added_++ == 0) {
            above_ = row;
            return;
        }
        ActiveKernels().image.meanOfFour(above_, row, Target(), static_cast<size_t>(width_ / 2));
        if (width_ % 2 == 1) {
            const uint32_t column[2] = {above_[width_ - 1], row[width_ - 1]};
            ActiveKernels().image.meanOfFour(column, column, Target() + width_ / 2, 1);
        }
        added_ = 0;
        done_++;
        return;
    }
    ActiveKernels().image.addPixels(row, sums_.data(), static_cast<size_t>(width_));
    if (++added_ == 1 << shift_ || left_ == 0) Finish();
}

// The squares over the rows added, as a row of the result.
void Reducer::Finish() {
    const int side = 1 << shift_;
    uint32_t* const target = Target();
    int whole = 0;
    if (added_ == side) {
        whole = width_ >> shift_;
        ActiveKernels().image.meanPixels(sums_.data(), target, static_cast<size_t>(whole), shift_);
    }
    for (int cell = whole; cell < out_.width; cell++) {
        const int first = cell << shift_, end = std::min(width_, first + side);
        const uint32_t pixels = static_cast<uint32_t>((end - first) * added_);
        uint32_t pixel = 0;
        for (int channel = 0; channel < 4; channel++) {
            uint32_t sum = pixels / 2;
            const uint16_t* const sums = sums_.data() + channel;
            for (int x = first; x < end; x++) sum += sums[4 * x];
            pixel |= sum / pixels << 8 * channel;
        }
        target[cell] = pixel;
    }
    std::fill(sums_.begin(), sums_.end(), uint16_t(0));
    added_ = 0;
    done_++;
}

bool Reducer::FillRow(uint32_t pixel) {
    if (added_ == 0) return FillNext(out_, done_, pixel);
    if (shift_ == 1) ActiveKernels().image.addPixels(above_, sums_.data(), static_cast<size_t>(width_));
    Finish();
    return true;
}

BitReducer::BitReducer(int width, int height, int shift, const uint32_t* colors, Image& out)
    : out_(out), width_(width), shift_(shift), colors_{colors[0], colors[1]}, left_(height) {
    SizeFor(out, width, height, shift);
    counts_.resize(static_cast<size_t>(out.width));
    const uint32_t pixels = 1u << 2 * shift;
    if (out.pixels.size() <= pixels) return;
    mixed_.resize(pixels + 1);
    for (uint32_t ones = 0; ones <= pixels; ones++) mixed_[ones] = Mixed(ones, pixels);
}

uint32_t BitReducer::Mixed(uint32_t ones, uint32_t pixels) const {
    uint32_t pixel = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        const uint32_t sum = (colors_[0] >> shift & 0xFF) * (pixels - ones) + (colors_[1] >> shift & 0xFF) * ones;
        pixel |= (sum + pixels / 2) / pixels << shift;
    }
    return pixel;
}

void BitReducer::Add(const uint8_t* bits) {
    left_--;
    ActiveKernels().image.countBits(bits, counts_.data(), static_cast<size_t>(width_), shift_);
    if (++added_ == 1 << shift_ || left_ == 0) Finish();
}

void BitReducer::Finish() {
    const int side = 1 << shift_, whole = added_ == side && !mixed_.empty() ? width_ >> shift_ : 0;
    uint32_t* const target = out_.pixels.data() + static_cast<size_t>(done_) * static_cast<size_t>(out_.width);
    const uint16_t* const counts = counts_.data();
    const uint32_t* const mixed = mixed_.data();
    for (int cell = 0; cell < whole; cell++) target[cell] = mixed[counts[cell]];
    for (int cell = whole; cell < out_.width; cell++) {
        const int columns = std::min(side, width_ - (cell << shift_));
        target[cell] = Mixed(counts[cell], static_cast<uint32_t>(columns * added_));
    }
    std::fill(counts_.begin(), counts_.end(), uint16_t(0));
    added_ = 0;
    done_++;
}

bool BitReducer::FillRow(uint32_t pixel) {
    if (added_ == 0) return FillNext(out_, done_, pixel);
    Finish();
    return true;
}

} // namespace rgui::gfx
