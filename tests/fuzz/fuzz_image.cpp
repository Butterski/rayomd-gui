// SPDX-License-Identifier: Apache-2.0
// The images of the preview: the input is the bodies of the objects 1 on of a PDF, parted by a line
// "endobj", of which object 1 is an image (its masks, tables and spaces the others). Decoded at five levels, as an
// XObject and as an inline image with its data, within the work a page may spend.
#include "harness.h"

#include "gfx/surface.h"
#include "pdf/images.h"

#include <string>
#include <string_view>

namespace rgui::fuzz {
namespace {

void Decode(const pdf::PdfFile& file, const pdf::ImageSource& source, int level) {
    pdf::PageWork work;
    work.decode = uint64_t(1) << 26;
    gfx::Image image;
    std::string reason;
    if (!pdf::DecodeImage(file, source, image, &reason, level, work)) {
        if (reason.empty()) Fail("an image that fails without a reason");
        if (work.Stopped() && reason != "budget") Fail("an image that stops the page for another reason");
        return;
    }
    if (image.width < 1 || image.height < 1 ||
        image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        Fail("an image of another size than its pixels");
    }
    uint32_t all = ~0u;
    for (const uint32_t pixel : image.pixels) {
        const uint32_t alpha = pixel >> 24;
        if ((pixel >> 16 & 255) > alpha || (pixel >> 8 & 255) > alpha || (pixel & 255) > alpha) {
            Fail("a pixel that is not premultiplied");
        }
        all &= pixel;
    }
    if (image.opaque && all >> 24 != 255) Fail("an opaque image with a transparent pixel");
}

} // namespace

int FuzzImage(const uint8_t* data, size_t size) {
    const auto file = pdf::PdfFile::Parse(PdfOfObjects({reinterpret_cast<const char*>(data), size}), nullptr);
    if (!file) return 0;
    const pdf::PdfValue& object = file->Object(1);
    if (!object.IsDict()) return 0;
    const pdf::PdfValue& resources = file->Object(2);
    for (const int level : {0, 1, 2, 3, 6}) Decode(*file, {&object, &resources, {}, false}, level);
    pdf::PdfRawStream raw;
    if (file->RawStream(object, raw)) Decode(*file, {&object, &resources, raw.data, true}, 1);
    return 0;
}

} // namespace rgui::fuzz
