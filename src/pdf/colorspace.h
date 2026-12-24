// SPDX-License-Identifier: Apache-2.0
// Colour spaces (ISO 32000-1 section 8.6), and the rows of images in them as pixels.
//
// - DeviceGray, DeviceRGB, and CalGray and CalRGB read as them.
// - DeviceCMYK as the colours that inks have on paper (gfx/kernels.h, cmyk_to_bgra).
// - ICCBased as its /Alternate when that has as many components, else the device space of /N; the
//   profile itself is not read.
// - Lab, to sRGB; Indexed; Separation and DeviceN through their function into the alternate space.
// - Pattern, with the space of uncoloured patterns under it.
#pragma once

#include "pdf/function.h"
#include "pdf/pagework.h"
#include "pdf/reader.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rgui::pdf {

class ColorSpace {
public:
    enum class Family : uint8_t { Gray, Rgb, Cmyk, Lab, Indexed, Tint, Pattern };  // Tint: Separation and DeviceN

    static constexpr int kMaxComponents = PdfFunction::kMaxValues;
    static constexpr int kMaxDepth = 8;  // of spaces within spaces

    // The space `value` names or is; a name of no device space is looked up in the /ColorSpace of
    // `resources` (inline images abbreviate the names of device spaces and Indexed, which is taken
    // everywhere). nullptr, with `reason` when given, for one that cannot be read:
    // "colorspace:<name>", or "budget".
    static std::shared_ptr<const ColorSpace> Read(const PdfFile& file, const PdfValue& value, const PdfValue& resources,
                                                  PageWork& work, std::string* reason);
    // The device space of 1, 3 or 4 components; for 0 the Pattern space of coloured patterns. They
    // live as long as the process.
    static const std::shared_ptr<const ColorSpace>& Device(int components);

    Family Kind() const { return family_; }
    // Of a colour; of a Pattern space those of the space under it, 0 without one.
    int Components() const { return components_; }
    // The space under a Pattern (nullptr for none), Indexed or Tint space.
    const ColorSpace* Base() const { return base_.get(); }

    // The colour a space starts with, Components() values.
    void Initial(double* c) const;
    // 0xFFRRGGBB of Components() values in the space's own ranges (an index for Indexed); any value is
    // brought into range. Black for a Pattern.
    uint32_t Rgb(const double* c) const;
    // The /Decode an image has without one: Components() pairs.
    void DefaultDecode(int bits, double* pairs) const;
    // What an Rgb takes in units of PageWork::Decode.
    uint32_t Cost() const;

private:
    class Reader;

    Family family_ = Family::Gray;
    int components_ = 1;
    double range_[4] = {-100, 100, -100, 100};  // Lab: of a* and b*
    std::vector<uint32_t> palette_;             // Indexed
    std::shared_ptr<const ColorSpace> base_;
    std::shared_ptr<const PdfFunction> tint_;
};

// Turns the packed rows of an image into opaque pixels.
class PixelRows {
public:
    // Samples of `bits` (1, 2, 4, 8 or 16), `decode` a pair a component, nullptr for the default one.
    // `space` is no Pattern.
    PixelRows(std::shared_ptr<const ColorSpace> space, int bits, const double* decode);

    // The `pixels` pixels of `packed`, samples most significant bit first.
    void Row(const uint8_t* packed, size_t pixels, uint32_t* out);
    // Units of PageWork::Decode that a pixel takes at most.
    uint32_t Cost() const;

private:
    enum class Way : uint8_t { Table, Rgb, Cmyk, Any };

    void Unpack(const uint8_t* packed, size_t samples);
    uint32_t Color(const uint8_t* codes);

    // The last colours met by the hash of their codes, for spaces that take long.
    struct Known {
        uint64_t codes = ~uint64_t(0);
        uint32_t pixel = 0;
    };
    static constexpr size_t kKnown = 1024;

    std::shared_ptr<const ColorSpace> space_;
    size_t components_;
    int bits_;
    Way way_ = Way::Any;
    bool plain_ = false;               // codes are the bytes the kernels take
    std::vector<double> decode_;       // a pair a component
    std::vector<uint32_t> table_;      // Table: the pixel of each code
    std::vector<uint8_t> bytes_;       // Rgb, Cmyk: the byte of each code, a table a component
    std::vector<uint8_t> codes_;       // a row unpacked
    std::vector<Known> known_;
};

} // namespace rgui::pdf
