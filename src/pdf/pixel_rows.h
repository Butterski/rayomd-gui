// SPDX-License-Identifier: Apache-2.0
// The packed samples of an image, a row at a time, as pixels: through a table for one component,
// the kernels of gfx/kernels_image.h and gfx/kernels.h for RGB and CMYK, and for the other spaces
// colour by colour, those met last kept.
#pragma once

#include "pdf/colorspace.h"
#include "pdf/pagework.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace rgui::pdf {

class PixelRows {
public:
    // Samples of `bits` (1, 2, 4, 8 or 16), `decode` a pair a component, nullptr for the default one.
    // `space` is no Pattern. `key`, when given, is a pair a component too: a pixel whose codes as
    // stored all lie within them is 0, transparent (ISO 32000-1 section 8.9.6.4). Pays `work` for the colours of its
    // table, which are not whole once that stops.
    PixelRows(std::shared_ptr<const ColorSpace> space, int bits, const double* decode, const int* key, PageWork& work);
    // The bits of an image mask: opaque black where it paints, which bits of `painted` do, else 0.
    static PixelRows Stencil(int painted);

    // The `pixels` pixels of `packed`, samples most significant bit first, opaque but for the key.
    // Pays `work` for them; false, with the row unfinished, once that stops.
    bool Row(const uint8_t* packed, size_t pixels, uint32_t* out, PageWork& work);
    // For samples of one bit and one component the pixels of 0 and 1, for gfx::BitReducer; else nullptr.
    const uint32_t* BitColors() const { return way_ == Way::Table && bits_ == 1 ? table_.data() : nullptr; }
    // Units of PageWork::Decode that a pixel takes at most.
    uint32_t Cost() const;

    // What a row costs beside its pixels, in the same units.
    static constexpr uint64_t kRowUnits = 100;

private:
    enum class Way : uint8_t { Table, Gray, Rgb, Cmyk, Any };

    // The last colours met by the hash of their codes, for spaces that take long.
    struct Known {
        uint64_t codes = ~uint64_t(0);
        uint32_t pixel = 0;
    };
    static constexpr size_t kKnown = 1024;

    PixelRows() = default;
    void Fast(const uint8_t* codes, size_t pixels, uint32_t* out);
    uint32_t Color(const uint8_t* codes, uint64_t& units);
    bool Keyed(const uint8_t* codes) const;

    std::shared_ptr<const ColorSpace> space_;
    size_t components_ = 1;
    int bits_ = 1;
    Way way_ = Way::Table;
    bool plain_ = false;               // codes are the bytes the kernels take
    bool inverted_ = false;            // ... or 255 less them
    std::vector<double> decode_;       // a pair a component
    std::vector<uint8_t> key_;         // a pair of codes a component, or empty
    std::vector<uint32_t> table_;      // Table: the pixel of each code
    std::vector<uint32_t> packed_;     // ... of 2 or 4 bits: the pixels of each byte
    std::vector<uint8_t> bytes_;       // Rgb, Cmyk: the byte of each code, a table a component
    std::vector<uint8_t> codes_;       // a row unpacked
    std::vector<uint8_t> values_;      // ... and through bytes_
    std::vector<uint32_t> keyed_;      // Rgb: the codes as pixels, for the key
    std::vector<double> step_;         // Any: what a code more adds to each component
    std::vector<Known> known_;
};

} // namespace rgui::pdf
