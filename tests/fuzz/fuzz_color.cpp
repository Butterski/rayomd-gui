// SPDX-License-Identifier: Apache-2.0
// The preview's functions, colour spaces and stream filters: the input is the bodies of the objects 1
// on of a PDF, parted by a line "endobj". Object 1 is read as a stream, as a function of one to
// four inputs and as a colour space, whose colours must be opaque and whose rows PixelRows turns into
// pixels at every depth.
#include "harness.h"

#include "pdf/colorspace.h"
#include "pdf/filters.h"
#include "pdf/function.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace rgui::fuzz {
namespace {

// The smallest page tree and the input's objects before it.
std::string Pdf(std::string_view input) {
    constexpr std::string_view kEnd = "\nendobj";
    std::string out = "%PDF-1.7\n";
    std::vector<size_t> offsets;
    const auto object = [&](std::string_view body) {
        offsets.push_back(out.size());
        out += std::to_string(offsets.size()) + " 0 obj\n";
        out += body;
        out += "\nendobj\n";
    };
    while (offsets.size() < 16) {
        const size_t end = std::min(input.find(kEnd), input.size());
        object(input.substr(0, end));
        if (end == input.size()) break;
        input.remove_prefix(end + kEnd.size());
    }
    const std::string root = std::to_string(offsets.size() + 1), pages = std::to_string(offsets.size() + 2),
                      page = std::to_string(offsets.size() + 3);
    object("<< /Pages " + pages + " 0 R >>");
    object("<< /Kids [" + page + " 0 R] /Count 1 >>");
    object("<< /Type /Page >>");
    const size_t xref = out.size();
    out += "xref\n0 " + std::to_string(offsets.size() + 1) + "\n0000000000 65535 f \n";
    for (const size_t offset : offsets) {
        char entry[32];
        std::snprintf(entry, sizeof entry, "%010zu 00000 n \n", offset);
        out += entry;
    }
    return out + "trailer\n<< /Size " + std::to_string(offsets.size() + 1) + " /Root " + root + " 0 R >>\nstartxref\n" +
           std::to_string(xref) + "\n%%EOF\n";
}

} // namespace

int FuzzColor(const uint8_t* data, size_t size) {
    const auto file = pdf::PdfFile::Parse(Pdf({reinterpret_cast<const char*>(data), size}), nullptr);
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
    if (pdf::DecodeStream(*file, object, kLimit, work, stream, nullptr) && stream.data.owner && stream.data.bytes.size() > kLimit) {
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
        pdf::PixelRows rows(space, bits, nullptr);
        rows.Row(reinterpret_cast<const uint8_t*>(samples.data()), kPixels, pixels);
        for (const uint32_t pixel : pixels) {
            if (pixel >> 24 != 255) Fail("a pixel that is not opaque");
        }
    }
    return 0;
}

} // namespace rgui::fuzz
