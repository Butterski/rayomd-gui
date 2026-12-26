// SPDX-License-Identifier: Apache-2.0
// The JPEG decoder (DCTDecode images and soft masks): header, whole pictures and rows of samples.
#include "harness.h"

#include "gfx/surface.h"
#include "pdf/jpeg.h"

#include <string>

namespace rgui::fuzz {

int FuzzJpeg(const uint8_t* data, size_t size) {
    std::string reason;
    pdf::JpegInfo info;
    const bool header = pdf::ReadJpegInfo(data, size, info, &reason);

    gfx::Image image;
    if (pdf::DecodeJpeg(data, size, image, &reason)) {
        if (!header) Fail("DecodeJpeg accepted what ReadJpegInfo refused");
        if (image.width != info.width || image.height != info.height) Fail("DecodeJpeg size differs from ReadJpegInfo");
        if (image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
            Fail("DecodeJpeg pixel count");
        }
    }
    // As a PDF reads it: inks as stored, at a level, the rows until the damage. A budget as a page has.
    for (const int shift : {0, 1, 2, 3}) {
        pdf::PageWork work;
        work.decode = uint64_t(1) << 28;
        const auto rows = pdf::OpenJpeg(data, size, {pdf::JpegColors::Samples, shift, static_cast<int>(size % 3) - 1},
                                        work, &reason);
        if (!rows) continue;
        if (rows->width < 1 || rows->height < 1 || rows->pixels) Fail("OpenJpeg rows of no size");
        const size_t bytes = static_cast<size_t>(rows->width) * static_cast<size_t>(rows->components);
        int count = 0;
        unsigned sum = 0;
        while (const uint8_t* const row = rows->Next()) {
            for (size_t i = 0; i < bytes; i++) sum += row[i];
            count++;
        }
        if (count > rows->height || (count < rows->height && !rows->damaged)) Fail("OpenJpeg rows");
        volatile unsigned read = sum;
        (void)read;
    }
    return 0;
}

} // namespace rgui::fuzz
