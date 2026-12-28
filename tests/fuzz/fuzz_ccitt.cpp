// SPDX-License-Identifier: Apache-2.0
// The CCITT decoder: a byte of flags, one of /K, two of /Columns and one of /DamagedRowsBeforeError, then the data.
#include "harness.h"

#include "pdf/ccitt.h"

#include <vector>

namespace rgui::fuzz {

int FuzzCcitt(const uint8_t* data, size_t size) {
    if (size < 5) return 0;
    pdf::CcittParams params;
    params.endOfLine = (data[0] & 1) != 0;
    params.byteAlign = (data[0] & 2) != 0;
    params.endOfBlock = (data[0] & 4) != 0;
    params.blackIs1 = (data[0] & 8) != 0;
    params.k = static_cast<int8_t>(data[1]);
    params.columns = 1 + (data[2] << 8 | data[3]) % pdf::kMaxCcittColumns;
    params.rows = (data[0] & 16) != 0 ? 50 : 0;
    params.damagedRowsBeforeError = data[4];
    pdf::PageWork work;
    work.decode = uint64_t(1) << 26;
    constexpr int kRows = 4000;
    pdf::CcittReader reader(data + 5, size - 5, params, kRows, work);
    std::vector<uint8_t> row((static_cast<size_t>(params.columns) + 7) / 8);
    int rows = 0;
    while (reader.Next()) {
        reader.Write(row.data());
        rows++;
        // White behind the last column.
        const int behind = static_cast<int>(row.size()) * 8 - params.columns;
        if (((row.back() ^ (params.blackIs1 ? 0 : 0xFF)) & ((1 << behind) - 1)) != 0) {
            Fail("CcittReader wrote behind a row");
        }
    }
    if (rows > kRows || reader.Next()) Fail("CcittReader rows");
    if (reader.BytesUsed() > size - 5) Fail("CcittReader read more than there is");
    return 0;
}

} // namespace rgui::fuzz
