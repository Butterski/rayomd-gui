// SPDX-License-Identifier: Apache-2.0
// Colour spaces (ISO 32000-1 section 8.6). Rows of images in them become pixels in pdf/pixel_rows.h.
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
    // Whether its colours leave a mark: those of the ink /None do not, whatever their alternate looks like.
    bool Marks() const { return marks_; }
    // The space under a Pattern (nullptr for none), Indexed or Tint space.
    const ColorSpace* Base() const { return base_.get(); }

    // The colour a space starts with, Components() values.
    void Initial(double* c) const;
    // 0xFFRRGGBB of Components() values in the space's own ranges (an index for Indexed); any value is
    // brought into range. Black for a Pattern.
    uint32_t Rgb(const double* c) const;
    // The /Decode an image has without one: Components() pairs.
    void DefaultDecode(int bits, double* pairs) const;
    // What an Rgb takes in units of PageWork::Pay.
    uint32_t Cost() const;

private:
    class Reader;

    Family family_ = Family::Gray;
    int components_ = 1;
    bool marks_ = true;
    double range_[4] = {-100, 100, -100, 100};  // Lab: of a* and b*
    std::vector<uint32_t> palette_;             // Indexed
    std::shared_ptr<const ColorSpace> base_;
    std::shared_ptr<const PdfFunction> tint_;
};

} // namespace rgui::pdf
