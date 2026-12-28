// SPDX-License-Identifier: Apache-2.0
// Reading the spaces follows RayoPDF's src/image/image.cpp (Apache-2.0, the same authors) at commit
// 90736c6, with functions of every type and of several inputs, and inks as they look printed.
#include "pdf/colorspace.h"

#include "gfx/kernels.h"
#include "gfx/surface.h"
#include "pdf/approx.h"
#include "pdf/filters.h"
#include "pdf/numeric.h"

#include <algorithm>

namespace rgui::pdf {
namespace {

// Linear light to sRGB's encoding (IEC 61966-2-1).
uint8_t EncodeSrgb(double v) {
    v = Within(v, 0, 1);
    return ToByte(v <= 0.0031308 ? 12.92 * v : 1.055 * approx::Power(v, 1 / 2.4) - 0.055);
}

uint32_t LabToRgb(double l, double a, double b) {
    const double y = (l + 16) / 116;
    const double f[3] = {y + a / 500, y, y - b / 200};
    constexpr double kD65[3] = {0.95047, 1.0, 1.08883};
    constexpr double kLinear = 6.0 / 29;
    double xyz[3];
    for (int i = 0; i < 3; i++) {
        xyz[i] = kD65[i] * (f[i] > kLinear ? f[i] * f[i] * f[i] : 3 * kLinear * kLinear * (f[i] - 4.0 / 29));
    }
    return gfx::PackArgb(255, EncodeSrgb(3.2404542 * xyz[0] - 1.5371385 * xyz[1] - 0.4985314 * xyz[2]),
                         EncodeSrgb(-0.9692660 * xyz[0] + 1.8760108 * xyz[1] + 0.0415560 * xyz[2]),
                         EncodeSrgb(0.0556434 * xyz[0] - 0.2040259 * xyz[1] + 1.0572252 * xyz[2]));
}

uint32_t CmykToRgb(const double* c) {
    const uint8_t inks[4] = {ToByte(c[0]), ToByte(c[1]), ToByte(c[2]), ToByte(c[3])};
    uint32_t pixel;
    rgui_cmyk_to_bgra_scalar(inks, &pixel, 1);
    return pixel;
}

} // namespace

class ColorSpace::Reader {
public:
    using Shared = std::shared_ptr<const ColorSpace>;

    Reader(const PdfFile& file, const PdfValue& resources, PageWork& work) : file_(file), resources_(resources), work_(work) {}

    // nullptr for a space that cannot be read; Failed() names the one it was.
    Shared Read(const PdfValue& value, int depth) {
        const PdfValue& cs = file_.Resolve(value);
        const auto items = cs.Array();
        const std::string_view family = cs.IsArray() && !items.empty() ? file_.Resolve(items[0]).Name() : cs.Name();
        Shared space;
        if (depth <= kMaxDepth && !work_.Stopped()) {
            if (items.size() > 1) {
                space = Array(family, items, depth);
            } else {
                space = Named(family, depth);
            }
        }
        if (!space && failed_.empty()) failed_ = family.empty() ? std::string_view("?") : family;
        return space;
    }

    std::string_view Failed() const { return failed_; }

private:
    static Shared Make(ColorSpace&& space) { return std::make_shared<const ColorSpace>(std::move(space)); }

    Shared Named(std::string_view name, int depth) {
        if (name == "DeviceGray" || name == "G" || name == "CalGray") return Device(1);
        if (name == "DeviceRGB" || name == "RGB" || name == "CalRGB") return Device(3);
        if (name == "DeviceCMYK" || name == "CMYK") return Device(4);
        if (name == "Pattern") return Device(0);
        const PdfValue& named = file_.Get(file_.Get(resources_, "ColorSpace"), name);
        return named.IsNull() ? nullptr : Read(named, depth + 1);
    }

    Shared Array(std::string_view family, PdfSpan<PdfValue> items, int depth) {
        if (family == "ICCBased") return Profiled(items, depth);
        if (family == "Indexed" || family == "I") return Indexed(items, depth);
        if (family == "Separation" || family == "DeviceN") return Tinted(family == "DeviceN", items, depth);
        if (family == "Lab") {
            ColorSpace lab;
            lab.family_ = Family::Lab;
            lab.components_ = 3;
            double range[4];
            const bool read = file_.Numbers(file_.Get(file_.Resolve(items[1]), "Range"), range, 4);
            if (read && range[0] <= range[1] && range[2] <= range[3]) std::copy(range, range + 4, lab.range_);
            return Make(std::move(lab));
        }
        if (family == "Pattern") {
            ColorSpace pattern;
            pattern.family_ = Family::Pattern;
            pattern.base_ = Read(items[1], depth + 1);
            if (!pattern.base_ || pattern.base_->family_ == Family::Pattern) return nullptr;
            pattern.components_ = pattern.base_->components_;
            return Make(std::move(pattern));
        }
        return Named(family, depth);  // [/CalRGB ...], [/DeviceRGB ...]
    }

    Shared Profiled(PdfSpan<PdfValue> items, int depth) {
        const PdfValue& profile = file_.Resolve(items[1]);
        const int64_t n = file_.Get(profile, "N").Int(0);
        const PdfValue& alternate = file_.Get(profile, "Alternate");
        if (!alternate.IsNull()) {
            Shared space = Read(alternate, depth + 1);
            // Some files leave /N out, which they must not.
            if (space && (space->components_ == n || n == 0) && space->family_ <= Family::Lab) return space;
            failed_ = {};
        }
        return n == 1 || n == 3 || n == 4 ? Device(static_cast<int>(n)) : nullptr;
    }

    Shared Indexed(PdfSpan<PdfValue> items, int depth) {
        if (items.size() < 4) return nullptr;
        ColorSpace indexed;
        indexed.family_ = Family::Indexed;
        indexed.base_ = Read(items[1], depth + 1);
        const int64_t last = file_.Resolve(items[2]).Int(-1);
        if (!indexed.base_ || indexed.base_->family_ == Family::Indexed || indexed.base_->family_ == Family::Pattern ||
            last < 0) {
            return nullptr;
        }
        const PdfValue& table = file_.Resolve(items[3]);
        DecodedStream stored;
        if (table.IsString()) {
            stored.data.bytes = table.String();
        } else if (!DecodeStream(file_, table, kMaxTableBytes, work_, stored, nullptr) || stored.codec != ImageCodec::None) {
            return nullptr;
        }
        const std::string_view bytes = stored.data.bytes;
        const size_t count = static_cast<size_t>(std::min<int64_t>(last, 255)) + 1;
        const size_t components = static_cast<size_t>(indexed.base_->components_);
        if (!work_.Pay(count * indexed.base_->Cost())) return nullptr;
        double pairs[2 * kMaxComponents], c[kMaxComponents];
        indexed.base_->DefaultDecode(8, pairs);
        indexed.palette_.resize(count);
        for (size_t i = 0; i < count; i++) {
            for (size_t j = 0; j < components; j++) {
                const size_t at = i * components + j;  // a short table goes on with zeros
                const double byte = at < bytes.size() ? static_cast<uint8_t>(bytes[at]) : 0;
                c[j] = pairs[2 * j] + byte * (pairs[2 * j + 1] - pairs[2 * j]) / 255;
            }
            indexed.palette_[i] = indexed.base_->Rgb(c);
        }
        return Make(std::move(indexed));
    }

    Shared Tinted(bool several, PdfSpan<PdfValue> items, int depth) {
        if (items.size() < 4) return nullptr;
        ColorSpace tint;
        tint.family_ = Family::Tint;
        const PdfValue& ink = file_.Resolve(items[1]);
        const PdfSpan<PdfValue> inks = several ? ink.Array() : PdfSpan<PdfValue>(&ink, 1);
        if (inks.empty() || inks.size() > static_cast<size_t>(kMaxComponents)) return nullptr;
        tint.components_ = static_cast<int>(inks.size());
        tint.marks_ = std::any_of(inks.begin(), inks.end(),
                                  [&](const PdfValue& name) { return !file_.Resolve(name).IsName("None"); });
        tint.base_ = Read(items[2], depth + 1);
        if (!tint.base_ || tint.base_->family_ > Family::Lab) return nullptr;
        tint.tint_ = PdfFunction::Read(file_, items[3], tint.components_, work_, nullptr);
        if (!tint.tint_ || tint.tint_->Outputs() != tint.base_->components_) return nullptr;
        return Make(std::move(tint));
    }

    const PdfFile& file_;
    const PdfValue& resources_;
    PageWork& work_;
    std::string_view failed_;
};

std::shared_ptr<const ColorSpace> ColorSpace::Read(const PdfFile& file, const PdfValue& value, const PdfValue& resources,
                                                   PageWork& work, std::string* reason) {
    Reader reader(file, resources, work);
    auto space = reader.Read(value, 0);
    if (!space && reason) *reason = work.Stopped() ? "budget" : "colorspace:" + std::string(reader.Failed());
    return space;
}

const std::shared_ptr<const ColorSpace>& ColorSpace::Device(int components) {
    const auto make = [](Family family, int count) {
        auto space = std::make_shared<ColorSpace>();
        space->family_ = family;
        space->components_ = count;
        return std::shared_ptr<const ColorSpace>(std::move(space));
    };
    static const std::shared_ptr<const ColorSpace> spaces[] = {make(Family::Pattern, 0), make(Family::Gray, 1),
                                                               make(Family::Rgb, 3), make(Family::Cmyk, 4)};
    return spaces[components == 1 ? 1 : components == 3 ? 2 : components == 4 ? 3 : 0];
}

void ColorSpace::Initial(double* c) const {
    std::fill(c, c + components_, family_ == Family::Tint ? 1.0 : 0.0);
    if (family_ == Family::Cmyk) c[3] = 1;
    if (family_ == Family::Lab) {
        c[1] = Within(0, range_[0], range_[1]);
        c[2] = Within(0, range_[2], range_[3]);
    }
    if (family_ == Family::Pattern && base_) base_->Initial(c);
}

uint32_t ColorSpace::Rgb(const double* c) const {
    switch (family_) {
        case Family::Gray: return gfx::PackArgb(255, ToByte(c[0]), ToByte(c[0]), ToByte(c[0]));
        case Family::Rgb: return gfx::PackArgb(255, ToByte(c[0]), ToByte(c[1]), ToByte(c[2]));
        case Family::Cmyk: return CmykToRgb(c);
        case Family::Lab:
            return LabToRgb(Within(c[0], 0, 100), Within(c[1], range_[0], range_[1]), Within(c[2], range_[2], range_[3]));
        case Family::Indexed: {
            const double last = static_cast<double>(palette_.size() - 1);
            return palette_[static_cast<size_t>(Within(RayoMd::ExactMath::Floor(c[0] + 0.5), 0, last))];
        }
        case Family::Tint: {
            double alternate[kMaxComponents];
            tint_->Eval(c, alternate);
            return base_->Rgb(alternate);
        }
        case Family::Pattern: break;
    }
    return 0xFF000000u;
}

void ColorSpace::DefaultDecode(int bits, double* pairs) const {
    for (int i = 0; i < components_; i++) {
        pairs[2 * i] = 0;
        pairs[2 * i + 1] = 1;
    }
    if (family_ == Family::Indexed) pairs[1] = static_cast<double>((1 << bits) - 1);
    if (family_ == Family::Lab) {
        pairs[1] = 100;
        std::copy(range_, range_ + 4, pairs + 2);
    }
}

uint32_t ColorSpace::Cost() const {
    switch (family_) {
        case Family::Cmyk: return 45;
        case Family::Lab: return 200;
        case Family::Tint: return tint_->Cost() + base_->Cost();
        default: return 12;
    }
}

} // namespace rgui::pdf
