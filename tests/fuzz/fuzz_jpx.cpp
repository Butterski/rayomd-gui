// SPDX-License-Identifier: Apache-2.0
// The JPEG 2000 decoder: a byte that says how a PDF uses the picture, then a JP2 file or a codestream.
#include "harness.h"

#include "pdf/jpx.h"

#include <algorithm>
#include <string>
#include <vector>

namespace rgui::fuzz {

int FuzzJpx(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    pdf::JpxUse use;
    use.components = data[0] & 7;
    use.indexed = (data[0] & 7) == 1 && (data[0] & 0x80) != 0;
    use.rgb = (data[0] & 0x80) != 0;
    use.opacity = std::min(data[0] >> 3 & 3, 2);
    use.level = data[0] >> 5 & 3;
    pdf::PageWork work;
    work.decode = uint64_t(1) << 26;
    std::string reason;
    int applied = 0;
    const auto rows = pdf::OpenJpx(data + 1, size - 1, use, work, applied, &reason);
    if (!rows) {
        if (reason.empty()) Fail("OpenJpx fails without a reason");
        return 0;
    }
    const size_t width = static_cast<size_t>(rows->width);
    if (rows->width < 1 || rows->height < 1 || applied > use.level) Fail("OpenJpx rows of no size");
    int count = 0;
    unsigned sum = 0;
    std::vector<uint32_t> pixels(width);
    for (;;) {
        if (rows->pixels) {
            if (!rows->NextPixels(pixels.data())) break;
            for (const uint32_t pixel : pixels) sum += pixel;
        } else {
            const uint8_t* const row = rows->Next();
            if (!row) break;
            for (size_t i = 0; i < width * static_cast<size_t>(rows->components); i++) sum += row[i];
        }
        if (rows->opacity != pdf::ImageRows::Opacity::None) {
            for (size_t i = 0; i < width; i++) sum += rows->OpacityRow()[i];
        }
        count++;
    }
    if (count != rows->height) Fail("OpenJpx rows");
    volatile unsigned read = sum;
    (void)read;
    return 0;
}

} // namespace rgui::fuzz
