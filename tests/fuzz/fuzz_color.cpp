// SPDX-License-Identifier: Apache-2.0
// The preview's functions, colour spaces and stream filters, in the objects of PdfOfObjects. Object 1 is
// read as a stream, as a function of one to four inputs and as a colour space, whose colours must be
// opaque and whose rows PixelRows turns into pixels at every depth; as a shading it is placed twice and its
// rows are drawn whole and in part.
#include "harness.h"

#include "pdf/colorspace.h"
#include "pdf/filters.h"
#include "pdf/function.h"
#include "pdf/pixel_rows.h"
#include "pdf/shading.h"

#include <algorithm>
#include <string>
#include <string_view>

namespace rgui::fuzz {

int FuzzColor(const uint8_t* data, size_t size) {
    const auto file = pdf::PdfFile::Parse(PdfOfObjects({reinterpret_cast<const char*>(data), size}), nullptr);
    if (!file) return 0;
    const pdf::PdfValue& object = file->Object(1);
    const auto fresh = [] {
        pdf::PageWork work;
        work.decode = uint64_t(1) << 26;
        return work;
    };

    constexpr size_t kLimit = size_t(1) << 20;
    pdf::PageWork work = fresh();
    pdf::DecodedStream stream;
    if (pdf::DecodeStream(*file, object, kLimit, work, stream, nullptr) && stream.data.bytes.size() > kLimit) {
        Fail("DecodeStream passed its limit");
    }

    constexpr double kInputs[][4] = {{0, 0, 0, 0}, {1, 1, 1, 1}, {0.3, 0.7, 0.1, 0.9}, {-5, 1e300, 1e-300, 255}};
    double out[pdf::PdfFunction::kMaxValues * pdf::PdfFunction::kMaxValues];
    for (int inputs = 1; inputs <= 4; inputs++) {
        work = fresh();
        const auto function = pdf::PdfFunction::Read(*file, object, inputs, work, nullptr);
        if (!function) continue;
        if (function->Outputs() < 1 || function->Outputs() > pdf::PdfFunction::kMaxValues) Fail("a function's outputs");
        for (const auto& in : kInputs) {
            function->Eval(in, out);
            if (!std::all_of(out, out + function->Outputs(), [](double v) { return v - v == 0; })) Fail("a function's value");
        }
    }

    // A shading's rows, its size a small page's.
    work = fresh();
    work.pixels = work.geometry = uint64_t(1) << 20;
    const auto painted = pdf::ColorSpace::Read(*file, file->Get(object, "ColorSpace"), object, work, nullptr);
    if (painted && painted->Components() > 0) {
        const auto shading = pdf::Shading::Read(*file, object, *painted, nullptr, work, nullptr);
        const gfx::RectI area{0, 0, 48, 48};
        for (const gfx::Matrix& at : {gfx::Matrix{1, 0, 0, -1, 0, 48}, gfx::Matrix{3, 1, -2, 0.5, 20, -9}}) {
            const auto shader = shading ? shading->Place(at, area, at.b != 0, work) : nullptr;
            for (int y = area.y0; shader && y < area.y1; y++) {
                uint32_t row[48];
                shader->Row(y, 0, 48, row);
                const bool whole = std::all_of(row, row + 48, [](uint32_t p) { return p >> 24 == 255; });
                if (shader->Opaque() && !whole) Fail("an opaque shader's hole");
                uint32_t part[17];
                shader->Row(y, 20, 17, part);
                if (!work.Stopped() && !std::equal(part, part + 17, row + 20)) Fail("a shader's row in parts");
                if (!std::all_of(row, row + 48, [](uint32_t p) { return p == 0 || p >> 24 == 255; })) Fail("a shader's pixel");
            }
        }
    }

    work = fresh();
    const auto space = pdf::ColorSpace::Read(*file, object, file->Object(2), work, nullptr);
    if (!space) return 0;
    double c[pdf::ColorSpace::kMaxComponents];
    space->Initial(c);
    if (space->Rgb(c) >> 24 != 255) Fail("a colour that is not opaque");
    if (space->Kind() == pdf::ColorSpace::Family::Pattern) return 0;
    constexpr size_t kPixels = 9;
    const std::string samples(kPixels * 2 * pdf::ColorSpace::kMaxComponents, size > 0 ? static_cast<char>(data[size / 2]) : '\x5A');
    for (const int bits : {1, 2, 4, 8, 16}) {
        uint32_t pixels[kPixels];
        work = fresh();
        pdf::PixelRows rows(space, bits, nullptr, nullptr, work);
        if (!rows.Row(reinterpret_cast<const uint8_t*>(samples.data()), kPixels, pixels, work)) continue;
        for (const uint32_t pixel : pixels) {
            if (pixel >> 24 != 255) Fail("a pixel that is not opaque");
        }
    }
    return 0;
}

} // namespace rgui::fuzz
