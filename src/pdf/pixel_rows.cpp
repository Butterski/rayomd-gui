// SPDX-License-Identifier: Apache-2.0
#include "pdf/pixel_rows.h"

#include "gfx/kernels.h"
#include "pdf/numeric.h"

#include <algorithm>
#include <cstring>

namespace rgui::pdf {
namespace {

// What Row pays at once at most, a quarter of a millisecond.
constexpr uint32_t kStep = 1u << 18;

} // namespace

PixelRows::PixelRows(std::shared_ptr<const ColorSpace> space, int bits, const double* decode, const int* key,
                     PageWork& work)
    : space_(std::move(space)),
      components_(static_cast<size_t>(space_->Components())),
      bits_(bits),
      decode_(2 * components_) {
    using Family = ColorSpace::Family;
    std::vector<double> usual(2 * components_);
    space_->DefaultDecode(bits, usual.data());
    if (decode) {
        std::copy_n(decode, decode_.size(), decode_.begin());
    } else {
        decode_ = usual;
    }
    // Of 16 bits the upper 8 are read: a step of them is a step of a pixel's.
    const size_t count = size_t(1) << std::min(bits, 8);
    const double most = static_cast<double>(count - 1);
    const auto value = [&](size_t component, size_t code) {
        const double* const pair = &decode_[2 * component];
        return pair[0] + static_cast<double>(code) * (pair[1] - pair[0]) / most;
    };
    for (size_t i = 0; key && i < 2 * components_; i++) {
        // A pair out of the codes' range keys nothing: 1 to 0.
        const int* const pair = key + (i & ~size_t(1));
        const int last = (1 << bits) - 1;
        const int bound = pair[0] > last || pair[1] < 0 || pair[0] > pair[1]
                              ? (i & 1 ? 0 : 1)
                              : std::clamp(key[i], 0, last) >> (bits == 16 ? 8 : 0);
        key_.push_back(static_cast<uint8_t>(bound));
    }
    if (components_ == 1 && bits >= 8 && space_->Kind() == Family::Gray && decode_ == usual && key_.empty()) {
        way_ = Way::Gray;
    } else if (components_ == 1) {
        table_.resize(count);
        for (size_t code = 0; code < count && work.Decode(space_->Cost()); code++) {
            const double v = value(0, code);
            const uint8_t stored = static_cast<uint8_t>(code);
            table_[code] = !key_.empty() && Keyed(&stored) ? 0 : space_->Rgb(&v);
        }
        const size_t each = 8 / static_cast<size_t>(std::min(bits, 8));
        if (bits == 2 || bits == 4) packed_.resize(256 * each);
        for (size_t i = 0; i < packed_.size(); i++) {
            packed_[i] = table_[i / each >> (each - 1 - i % each) * static_cast<size_t>(bits) & (count - 1)];
        }
    } else if (space_->Kind() == Family::Rgb || space_->Kind() == Family::Cmyk) {
        way_ = space_->Kind() == Family::Rgb ? Way::Rgb : Way::Cmyk;
        plain_ = bits >= 8 && decode_ == usual;
        inverted_ = bits >= 8 && !plain_;
        for (size_t i = 0; i < components_ && inverted_; i++) {
            inverted_ = decode_[2 * i] == 1 && decode_[2 * i + 1] == 0;
        }
        bytes_.resize(plain_ || inverted_ ? 0 : components_ * count);
        for (size_t i = 0; i < bytes_.size(); i++) bytes_[i] = ToByte(value(i / count, i % count));
    } else {
        way_ = Way::Any;
        for (size_t i = 0; i < components_; i++) step_.push_back((decode_[2 * i + 1] - decode_[2 * i]) / most);
        known_.resize(components_ <= sizeof(Known::codes) ? kKnown : 0);
    }
}

PixelRows PixelRows::Stencil(int painted) {
    PixelRows rows;
    rows.table_ = {painted == 0 ? 0xFF000000u : 0u, painted == 0 ? 0u : 0xFF000000u};
    return rows;
}

uint32_t PixelRows::Cost() const {
    return way_ == Way::Any ? space_->Cost() + 4 * static_cast<uint32_t>(components_) : 1;
}

bool PixelRows::Keyed(const uint8_t* codes) const {
    bool inside = true;
    for (size_t i = 0; i < components_; i++) inside = inside && codes[i] >= key_[2 * i] && codes[i] <= key_[2 * i + 1];
    return inside;
}

// A colour that no kernel knows, or the one kept since its codes were last seen.
uint32_t PixelRows::Color(const uint8_t* codes, uint64_t& units) {
    if (!key_.empty() && Keyed(codes)) return 0;
    Known* known = nullptr;
    uint64_t packed = 0;
    if (!known_.empty()) {
        for (size_t i = 0; i < components_; i++) packed = packed << 8 | codes[i];
        // Fewer than eight bytes never have the codes an empty entry has; of eight, all full.
        known = &known_[packed * 0x9E3779B97F4A7C15ull >> 54];
        if (known->codes == packed && packed != ~uint64_t(0)) return known->pixel;
    }
    double c[ColorSpace::kMaxComponents];
    for (size_t i = 0; i < components_; i++) c[i] = decode_[2 * i] + codes[i] * step_[i];
    const uint32_t pixel = space_->Rgb(c);
    units += space_->Cost();
    if (known) *known = {packed, pixel};
    return pixel;
}

// The ways that take about a unit a pixel, from codes of a byte each.
void PixelRows::Fast(const uint8_t* codes, size_t pixels, uint32_t* out) {
    const gfx::Kernels& kernels = gfx::ActiveKernels();
    if (way_ == Way::Gray) return kernels.image.grayToPixels(codes, out, pixels);
    if (way_ == Way::Table) {
        // One by one: a gather of AVX2 takes 1.6 times as long (Zen 2).
        const uint32_t* const table = table_.data();
        for (size_t i = 0; i < pixels; i++) out[i] = table[codes[i]];
        return;
    }
    const uint8_t* values = codes;
    const size_t samples = pixels * components_;
    if (!plain_) {
        values_.resize(samples);
        uint8_t* const to = values_.data();
        if (inverted_) {
            kernels.image.invertSamples(codes, to, samples);
        } else {
            const size_t count = bytes_.size() / components_;
            for (size_t component = 0; component < components_; component++) {
                const uint8_t* const bytes = bytes_.data() + component * count;
                for (size_t i = component; i < samples; i += components_) to[i] = bytes[codes[i]];
            }
        }
        values = to;
    }
    (way_ == Way::Rgb ? kernels.rgbToBgra : kernels.cmykToBgra)(values, out, pixels);
    if (key_.empty()) return;
    // Codes of three bytes are compared as pixels: the first component above the last, any alpha.
    const bool rgb = way_ == Way::Rgb;
    uint32_t low = 0, high = rgb ? 0xFF000000u : 0u;
    for (size_t i = 0; i < components_; i++) {
        const size_t place = rgb ? 16 - 8 * i : 8 * i;
        low |= static_cast<uint32_t>(key_[2 * i]) << place;
        high |= static_cast<uint32_t>(key_[2 * i + 1]) << place;
    }
    if (rgb) {
        keyed_.resize(pixels);
        kernels.rgbToBgra(codes, keyed_.data(), pixels);
        codes = reinterpret_cast<const uint8_t*>(keyed_.data());
    }
    kernels.image.clearKeyed(codes, low, high, out, pixels);
}

bool PixelRows::Row(const uint8_t* packed, size_t pixels, uint32_t* out, PageWork& work) {
    const gfx::ImageKernels& kernels = gfx::ActiveKernels().image;
    if (const uint32_t* const colors = BitColors()) {
        kernels.bitsToPixels(packed, colors, out, pixels);
        return work.Decode(pixels / 4 + kRowUnits);
    }
    if (!packed_.empty()) {
        const size_t each = 8 / static_cast<size_t>(bits_), whole = pixels / each;
        const uint32_t* const colors = packed_.data();
        if (each == 2) {
            for (size_t i = 0; i < whole; i++) std::memcpy(out + 2 * i, colors + 2 * packed[i], 2 * sizeof(uint32_t));
        } else {
            for (size_t i = 0; i < whole; i++) std::memcpy(out + 4 * i, colors + 4 * packed[i], 4 * sizeof(uint32_t));
        }
        if (whole * each < pixels) {
            std::copy_n(&packed_[packed[whole] * each], pixels - whole * each, out + whole * each);
        }
        return work.Decode(pixels + kRowUnits);
    }
    if (bits_ != 8) {
        codes_.resize(pixels * components_);
        kernels.unpackSamples(packed, bits_, codes_.data(), codes_.size());
        packed = codes_.data();
    }
    if (way_ != Way::Any) {
        Fast(packed, pixels, out);
        return work.Decode(pixels + kRowUnits);
    }
    const size_t step = std::max<size_t>(1, kStep / Cost());
    for (size_t i = 0; i < pixels;) {
        const size_t end = std::min(pixels, i + step);
        uint64_t units = 4 * (end - i);
        for (; i < end; i++) out[i] = Color(packed + i * components_, units);
        if (!work.Decode(units)) return false;
    }
    return true;
}

} // namespace rgui::pdf
