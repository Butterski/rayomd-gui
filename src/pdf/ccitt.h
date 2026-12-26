// SPDX-License-Identifier: Apache-2.0
// The CCITTFaxDecode filter (ISO 32000-1 section 7.4.6; ITU-T T.4, Group 3 in one and two dimensions,
// and T.6, Group 4), a row at a time. From RayoPDF (Apache-2.0, same authors), src/image/ccitt.h at commit
// 90736c6: here rows are decoded as they are asked for, within a PageWork.
//
// - /K < 0: Group 4. /K = 0: Group 3 in one dimension. /K > 0: Group 3 mixed, a tag bit before each row. The
//   row above the first is white.
// - End-of-line patterns (eleven or more 0 bits and a 1) are read before any row. Every row after the first needs
//   one with /EndOfLine, and, as poppler reads such data, when the data starts with one: what lies between a
//   row's end and the next pattern is then skipped.
// - /EncodedByteAlign: a row starts at a byte, but where patterns do it, which say themselves where a row starts.
// - Two patterns in a row (EOFB, the start of RTC) end the data, as do /Rows rows without /EndOfBlock.
// - /DamagedRowsBeforeError, with /EndOfLine and /K >= 0: a row that breaks is the one before it once more (white
//   when that broke too), and decoding goes on at the next pattern. Otherwise the rows end there, as they do at the
//   uncompressed mode, which nothing writes.
// - Runs and changes past /Columns end the row there.
#pragma once

#include "pdf/image_rows.h"
#include "pdf/pagework.h"
#include "pdf/room.h"
#include "pdf/stream_rows.h"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace rgui::pdf {

struct CcittParams {
    int64_t k = 0;
    bool endOfLine = false;
    bool byteAlign = false;
    int columns = 1728;
    int64_t rows = 0;  // 0: not said
    bool endOfBlock = true;
    bool blackIs1 = false;
    int64_t damagedRowsBeforeError = 0;
};

inline constexpr int kMaxCcittColumns = 65535;

// Reads the data from its most significant bit; past the end it reads 0 bits, which no code is made of alone.
class CcittBits {
public:
    CcittBits(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    // The next `count` bits (1 to 32), the first in the highest place.
    uint32_t Peek(int count) {
        if (count_ < count) Refill();
        return static_cast<uint32_t>(bits_ >> (64 - count));
    }
    // Skips `count` bits, at most those there are.
    void Skip(int count) {
        bits_ <<= count;
        count_ -= count;
    }
    void AlignToByte() { Skip(count_ & 7); }
    uint64_t Position() const { return static_cast<uint64_t>(loaded_) * 8 - static_cast<uint64_t>(count_); }
    bool AtEnd() const { return Position() >= static_cast<uint64_t>(size_) * 8; }
    bool PastEnd() const { return Position() > static_cast<uint64_t>(size_) * 8; }

private:
    void Refill();

    const uint8_t* data_;
    size_t size_;
    size_t loaded_ = 0;  // bytes moved into bits_, those past the end too
    uint64_t bits_ = 0;
    int count_ = 0;
};

class CcittReader {
public:
    // `data` and `work` outlive the reader; params.columns is 1 to kMaxCcittColumns. After `maxRows` rows it ends,
    // and with /EndOfBlock reads an EOFB or RTC that follows at once, so that BytesUsed is where what follows starts.
    CcittReader(const uint8_t* data, size_t size, const CcittParams& params, int maxRows, PageWork& work);

    // The next row; false after the last one, at damage and once the work stops.
    bool Next();
    // The row, (columns + 7) / 8 bytes, white behind its last column.
    void Write(uint8_t* out) const;
    bool Damaged() const { return damaged_; }
    size_t BytesUsed() const;

private:
    // A row as the columns where its colour changes, rising: at the first a black run starts, at the second a white
    // one, and so on. Behind them stand kSentinels times the row's end, where every search of the next row stops.
    struct Changes {
        Room<uint32_t> at;  // not cleared: a row may be far shorter than /Columns
        size_t count = 0;
    };
    static constexpr size_t kSentinels = 4;

    bool End(bool damaged) {
        ended_ = true;
        damaged_ = damaged;
        return false;
    }
    bool Pay(uint32_t step);
    bool ReadEol();
    bool SkipToEol();
    void ReadRtcRest();
    void ReadEndOfBlock();
    bool ReadLine(bool twoDimensional);
    bool ReadLine1D();
    bool ReadLine2D();

    CcittBits in_;
    const size_t size_;
    const CcittParams params_;
    const uint32_t columns_;
    const int maxRows_;
    PageWork& work_;
    Changes above_;
    Changes row_;
    int rows_ = 0;
    bool needsEol_;
    bool afterEol_ = false;    // the last row started behind a pattern
    bool eolRead_ = false;     // a broken row's search took the next row's pattern
    bool lastBroke_ = false;
    int64_t broken_ = 0;
    bool ended_ = false;
    bool damaged_ = false;
};

// An image's rows from CCITT data, which `work`, too, outlives. The filter's bytes are taken as they come where its
// rows have another size than the image's.
std::unique_ptr<ImageRows> OpenCcitt(const uint8_t* data, size_t size, const CcittParams& params, const RowShape& shape,
                                     PageWork& work);

} // namespace rgui::pdf
