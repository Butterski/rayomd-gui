// SPDX-License-Identifier: Apache-2.0
// The JBIG2 decoder: two bytes with the size of the globals, the globals, then the stream.
#include "harness.h"

#include "pdf/jbig2.h"

#include <algorithm>
#include <string>

namespace rgui::fuzz {

int FuzzJbig2(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    const size_t first = std::min<size_t>(static_cast<size_t>(data[0] << 8 | data[1]), size - 2);
    pdf::PageWork work;
    work.decode = uint64_t(1) << 26;
    const auto globals = pdf::ReadJbig2Globals(std::string(reinterpret_cast<const char*>(data + 2), first), work);
    pdf::RowShape shape;
    shape.width = 100;
    shape.height = 80;
    shape.bits = 1;
    std::string reason;
    const auto rows = pdf::OpenJbig2(data + 2 + first, size - 2 - first, globals.get(), shape, work, &reason);
    if (!rows) {
        if (reason.empty()) Fail("OpenJbig2 fails without a reason");
        return 0;
    }
    int count = 0;
    unsigned sum = 0;
    while (const uint8_t* const row = rows->Next()) {
        for (size_t i = 0; i < shape.RowBytes(); i++) sum += row[i];
        count++;
    }
    if (count > shape.height || (count < shape.height && !rows->damaged)) Fail("OpenJbig2 rows");
    volatile unsigned read = sum;
    (void)read;
    return 0;
}

} // namespace rgui::fuzz
