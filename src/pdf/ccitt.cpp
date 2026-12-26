// SPDX-License-Identifier: Apache-2.0
// See ccitt.h. The code tables are ITU-T T.4 Tables 2 and 3 (terminating and make-up codes of white and
// black runs, the extended make-up codes shared by both colours) and T.4 Table 4 / T.6 Table 1 (the
// two-dimensional mode codes).
#include "pdf/ccitt.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace rgui::pdf {
namespace {

struct Code {
    uint16_t bits;
    uint8_t length;
    uint16_t run;
};

// Marks the end-of-line pattern in the run tables (000000000001, a valid prefix in neither).
constexpr uint16_t kEolRun = 4095;

constexpr Code kWhiteCodes[] = {
    // terminating codes, runs 0-63
    {0b00110101, 8, 0}, {0b000111, 6, 1}, {0b0111, 4, 2}, {0b1000, 4, 3}, {0b1011, 4, 4},
    {0b1100, 4, 5}, {0b1110, 4, 6}, {0b1111, 4, 7}, {0b10011, 5, 8}, {0b10100, 5, 9},
    {0b00111, 5, 10}, {0b01000, 5, 11}, {0b001000, 6, 12}, {0b000011, 6, 13}, {0b110100, 6, 14},
    {0b110101, 6, 15}, {0b101010, 6, 16}, {0b101011, 6, 17}, {0b0100111, 7, 18},
    {0b0001100, 7, 19}, {0b0001000, 7, 20}, {0b0010111, 7, 21}, {0b0000011, 7, 22},
    {0b0000100, 7, 23}, {0b0101000, 7, 24}, {0b0101011, 7, 25}, {0b0010011, 7, 26},
    {0b0100100, 7, 27}, {0b0011000, 7, 28}, {0b00000010, 8, 29}, {0b00000011, 8, 30},
    {0b00011010, 8, 31}, {0b00011011, 8, 32}, {0b00010010, 8, 33}, {0b00010011, 8, 34},
    {0b00010100, 8, 35}, {0b00010101, 8, 36}, {0b00010110, 8, 37}, {0b00010111, 8, 38},
    {0b00101000, 8, 39}, {0b00101001, 8, 40}, {0b00101010, 8, 41}, {0b00101011, 8, 42},
    {0b00101100, 8, 43}, {0b00101101, 8, 44}, {0b00000100, 8, 45}, {0b00000101, 8, 46},
    {0b00001010, 8, 47}, {0b00001011, 8, 48}, {0b01010010, 8, 49}, {0b01010011, 8, 50},
    {0b01010100, 8, 51}, {0b01010101, 8, 52}, {0b00100100, 8, 53}, {0b00100101, 8, 54},
    {0b01011000, 8, 55}, {0b01011001, 8, 56}, {0b01011010, 8, 57}, {0b01011011, 8, 58},
    {0b01001010, 8, 59}, {0b01001011, 8, 60}, {0b00110010, 8, 61}, {0b00110011, 8, 62},
    {0b00110100, 8, 63},
    // make-up codes, runs 64-1728
    {0b11011, 5, 64}, {0b10010, 5, 128}, {0b010111, 6, 192}, {0b0110111, 7, 256},
    {0b00110110, 8, 320}, {0b00110111, 8, 384}, {0b01100100, 8, 448}, {0b01100101, 8, 512},
    {0b01101000, 8, 576}, {0b01100111, 8, 640}, {0b011001100, 9, 704}, {0b011001101, 9, 768},
    {0b011010010, 9, 832}, {0b011010011, 9, 896}, {0b011010100, 9, 960}, {0b011010101, 9, 1024},
    {0b011010110, 9, 1088}, {0b011010111, 9, 1152}, {0b011011000, 9, 1216},
    {0b011011001, 9, 1280}, {0b011011010, 9, 1344}, {0b011011011, 9, 1408},
    {0b010011000, 9, 1472}, {0b010011001, 9, 1536}, {0b010011010, 9, 1600}, {0b011000, 6, 1664},
    {0b010011011, 9, 1728},
    // extended make-up codes, runs 1792-2560
    {0b00000001000, 11, 1792}, {0b00000001100, 11, 1856}, {0b00000001101, 11, 1920},
    {0b000000010010, 12, 1984}, {0b000000010011, 12, 2048}, {0b000000010100, 12, 2112},
    {0b000000010101, 12, 2176}, {0b000000010110, 12, 2240}, {0b000000010111, 12, 2304},
    {0b000000011100, 12, 2368}, {0b000000011101, 12, 2432}, {0b000000011110, 12, 2496},
    {0b000000011111, 12, 2560},
    {0b000000000001, 12, kEolRun},
};

constexpr Code kBlackCodes[] = {
    // terminating codes, runs 0-63
    {0b0000110111, 10, 0}, {0b010, 3, 1}, {0b11, 2, 2}, {0b10, 2, 3}, {0b011, 3, 4},
    {0b0011, 4, 5}, {0b0010, 4, 6}, {0b00011, 5, 7}, {0b000101, 6, 8}, {0b000100, 6, 9},
    {0b0000100, 7, 10}, {0b0000101, 7, 11}, {0b0000111, 7, 12}, {0b00000100, 8, 13},
    {0b00000111, 8, 14}, {0b000011000, 9, 15}, {0b0000010111, 10, 16}, {0b0000011000, 10, 17},
    {0b0000001000, 10, 18}, {0b00001100111, 11, 19}, {0b00001101000, 11, 20},
    {0b00001101100, 11, 21}, {0b00000110111, 11, 22}, {0b00000101000, 11, 23},
    {0b00000010111, 11, 24}, {0b00000011000, 11, 25}, {0b000011001010, 12, 26},
    {0b000011001011, 12, 27}, {0b000011001100, 12, 28}, {0b000011001101, 12, 29},
    {0b000001101000, 12, 30}, {0b000001101001, 12, 31}, {0b000001101010, 12, 32},
    {0b000001101011, 12, 33}, {0b000011010010, 12, 34}, {0b000011010011, 12, 35},
    {0b000011010100, 12, 36}, {0b000011010101, 12, 37}, {0b000011010110, 12, 38},
    {0b000011010111, 12, 39}, {0b000001101100, 12, 40}, {0b000001101101, 12, 41},
    {0b000011011010, 12, 42}, {0b000011011011, 12, 43}, {0b000001010100, 12, 44},
    {0b000001010101, 12, 45}, {0b000001010110, 12, 46}, {0b000001010111, 12, 47},
    {0b000001100100, 12, 48}, {0b000001100101, 12, 49}, {0b000001010010, 12, 50},
    {0b000001010011, 12, 51}, {0b000000100100, 12, 52}, {0b000000110111, 12, 53},
    {0b000000111000, 12, 54}, {0b000000100111, 12, 55}, {0b000000101000, 12, 56},
    {0b000001011000, 12, 57}, {0b000001011001, 12, 58}, {0b000000101011, 12, 59},
    {0b000000101100, 12, 60}, {0b000001011010, 12, 61}, {0b000001100110, 12, 62},
    {0b000001100111, 12, 63},
    // make-up codes, runs 64-1728
    {0b0000001111, 10, 64}, {0b000011001000, 12, 128}, {0b000011001001, 12, 192},
    {0b000001011011, 12, 256}, {0b000000110011, 12, 320}, {0b000000110100, 12, 384},
    {0b000000110101, 12, 448}, {0b0000001101100, 13, 512}, {0b0000001101101, 13, 576},
    {0b0000001001010, 13, 640}, {0b0000001001011, 13, 704}, {0b0000001001100, 13, 768},
    {0b0000001001101, 13, 832}, {0b0000001110010, 13, 896}, {0b0000001110011, 13, 960},
    {0b0000001110100, 13, 1024}, {0b0000001110101, 13, 1088}, {0b0000001110110, 13, 1152},
    {0b0000001110111, 13, 1216}, {0b0000001010010, 13, 1280}, {0b0000001010011, 13, 1344},
    {0b0000001010100, 13, 1408}, {0b0000001010101, 13, 1472}, {0b0000001011010, 13, 1536},
    {0b0000001011011, 13, 1600}, {0b0000001100100, 13, 1664}, {0b0000001100101, 13, 1728},
    // extended make-up codes, runs 1792-2560
    {0b00000001000, 11, 1792}, {0b00000001100, 11, 1856}, {0b00000001101, 11, 1920},
    {0b000000010010, 12, 1984}, {0b000000010011, 12, 2048}, {0b000000010100, 12, 2112},
    {0b000000010101, 12, 2176}, {0b000000010110, 12, 2240}, {0b000000010111, 12, 2304},
    {0b000000011100, 12, 2368}, {0b000000011101, 12, 2432}, {0b000000011110, 12, 2496},
    {0b000000011111, 12, 2560},
    {0b000000000001, 12, kEolRun},
};

// The bits of the longest code.
constexpr int kRunBits = 13;

// The codes of a colour by the next kRunBits bits: (run << 4) | code length, 0 where none starts. Every long code
// begins with zeros, so that two short tables do for one of 2^13: by all the bits where they are a number below
// kRare, behind them by the first kUsual bits.
template <int kUsual, uint32_t kRare>
struct RunTable {
    uint16_t entry[kRare + (size_t(1) << kUsual)] = {};
    bool sound = true;  // no code begins with another, none is too long for its part

    static constexpr uint32_t Place(uint32_t bits) {
        const uint32_t usual = kRare + (bits >> (kRunBits - kUsual));
        return bits < kRare ? bits : usual;
    }
};

template <int kUsual, uint32_t kRare, size_t kCount>
constexpr RunTable<kUsual, kRare> BuildRunTable(const Code (&codes)[kCount]) {
    RunTable<kUsual, kRare> table;
    for (const Code& code : codes) {
        const uint32_t first = uint32_t(code.bits) << (kRunBits - code.length);
        const int spare = (first < kRare ? kRunBits : kUsual) - code.length;
        table.sound = table.sound && spare >= 0;
        for (uint32_t i = 0; spare >= 0 && i < uint32_t(1) << spare; i++) {
            uint16_t& entry = table.entry[table.Place(first) + i];
            table.sound = table.sound && entry == 0;
            entry = static_cast<uint16_t>(code.run << 4 | code.length);
        }
    }
    return table;
}

constexpr auto kWhite = BuildRunTable<9, 1u << 6>(kWhiteCodes);
constexpr auto kBlack = BuildRunTable<6, 1u << 9>(kBlackCodes);
static_assert(kWhite.sound && kBlack.sound, "prefix codes, the long ones behind six and three zeros");

// Two-dimensional mode codes, looked up by the next 7 bits.
enum class Mode : uint8_t { Vertical, Pass, Horizontal, Invalid };

struct ModeEntry {
    Mode mode = Mode::Invalid;
    int8_t delta = 0;  // a1 - b1 of the vertical modes
    uint8_t length = 0;
};

struct ModeTable {
    ModeEntry entry[128] = {};
};

constexpr ModeTable BuildModeTable() {
    struct ModeCode {
        uint8_t bits;
        uint8_t length;
        Mode mode;
        int8_t delta;
    };
    constexpr ModeCode kCodes[] = {
        {0b1, 1, Mode::Vertical, 0},        {0b011, 3, Mode::Vertical, 1},
        {0b000011, 6, Mode::Vertical, 2},   {0b0000011, 7, Mode::Vertical, 3},
        {0b010, 3, Mode::Vertical, -1},     {0b000010, 6, Mode::Vertical, -2},
        {0b0000010, 7, Mode::Vertical, -3}, {0b0001, 4, Mode::Pass, 0},
        {0b001, 3, Mode::Horizontal, 0},
    };
    ModeTable table;
    for (const ModeCode& code : kCodes) {
        const int spare = 7 - code.length;
        for (int i = 0; i < (1 << spare); i++) {
            ModeEntry& entry = table.entry[(code.bits << spare) + i];
            entry.mode = code.mode;
            entry.delta = code.delta;
            entry.length = code.length;
        }
    }
    return table;
}

constexpr ModeTable kModes = BuildModeTable();

// What a row costs beside its changes, and a change or a code.
constexpr uint64_t kRowUnits = 60;
constexpr uint64_t kCodeUnits = 8;
// Steps of a loop that only the data's size bounds, between two looks at the work.
constexpr uint32_t kSteps = 4096;

// Longer than any row; further make-up codes of a run are no run.
constexpr uint32_t kMaxRun = 1u << 17;
constexpr uint32_t kBadRun = ~0u;

// A run: make-up codes and a terminating code. kBadRun for a code that is none, an end-of-line pattern included.
uint32_t ReadRun(CcittBits& in, bool black) {
    uint32_t total = 0;
    for (;;) {
        const uint32_t bits = in.Peek(kRunBits);
        const uint32_t entry = black ? kBlack.entry[kBlack.Place(bits)] : kWhite.entry[kWhite.Place(bits)];
        const uint32_t run = entry >> 4;
        if (entry == 0 || run == kEolRun) return kBadRun;
        in.Skip(static_cast<int>(entry & 15));
        total += run;
        if (run < 64) return total;
        if (total > kMaxRun) return kBadRun;
    }
}

} // namespace

void CcittBits::Refill() {
    if (loaded_ + 8 <= size_) {
        uint64_t word;
        std::memcpy(&word, data_ + loaded_, sizeof word);
        // The bytes past the whole ones taken are put in again, unchanged, by the next refill.
        bits_ |= __builtin_bswap64(word) >> count_;
        loaded_ += static_cast<size_t>((63 - count_) >> 3);
        count_ |= 56;
        return;
    }
    while (count_ <= 56) {
        const uint64_t byte = loaded_ < size_ ? data_[loaded_] : 0;
        bits_ |= byte << (56 - count_);
        loaded_++;
        count_ += 8;
    }
}

CcittReader::CcittReader(const uint8_t* data, size_t size, const CcittParams& params, int maxRows, PageWork& work)
    : in_(data, size),
      size_(size),
      params_(params),
      columns_(static_cast<uint32_t>(params.columns)),
      maxRows_(maxRows),
      work_(work),
      needsEol_(params.endOfLine) {
    // Changes rise, so a row has no more than columns; a horizontal mode may write one more.
    for (Changes* changes : {&above_, &row_}) {
        changes->at = NewRoom<uint32_t>(columns_ + 1 + kSentinels);
        if (!changes->at) {
            End(true);
            return;
        }
    }
    std::fill_n(above_.at.get(), kSentinels, columns_);
}

size_t CcittReader::BytesUsed() const {
    return static_cast<size_t>(std::min<uint64_t>((in_.Position() + 7) / 8, size_));
}

bool CcittReader::Pay(uint32_t step) {
    return step % kSteps != 0 || work_.Decode(kSteps * kCodeUnits);
}

// Fill bits and an end-of-line pattern, when the data stands at one. Zeros up to the data's end are read, and no
// pattern.
bool CcittReader::ReadEol() {
    if (in_.Peek(12) > 1 || in_.AtEnd()) return false;
    for (uint32_t step = 1; Pay(step); step++) {
        const uint32_t bits = in_.Peek(32);
        if (bits != 0) {
            in_.Skip(__builtin_clz(bits) + 1);
            return true;
        }
        in_.Skip(32);
        if (in_.AtEnd()) return false;
    }
    return false;
}

// Behind the next pattern, wherever it is; false when the data ends first.
bool CcittReader::SkipToEol() {
    int zeros = 0;
    for (uint32_t step = 1; !in_.AtEnd() && Pay(step); step++) {
        const uint32_t bits = in_.Peek(32);
        if (bits == 0) {
            zeros = 32;
            in_.Skip(32);
            continue;
        }
        const int more = __builtin_clz(bits);
        in_.Skip(more + 1);
        if (zeros + more >= 11) return !in_.PastEnd();
        zeros = 0;
    }
    return false;
}

// After the second pattern of RTC the other four, as far as they are there; for /K > 0 a tag bit 1 follows each.
void CcittReader::ReadRtcRest() {
    const bool tags = params_.k > 0;
    for (int i = 2; i < 6; i++) {
        if (tags) {
            const uint32_t next = in_.Peek(13);
            if (next >> 12 != 1 || (next & 0xFFF) > 1) return;
            in_.Skip(1);
        }
        if (!ReadEol()) return;
    }
    if (tags && in_.Peek(1) == 1 && !in_.AtEnd()) in_.Skip(1);
}

// An EOFB or RTC that follows the last row at once, without fill bits.
void CcittReader::ReadEndOfBlock() {
    const bool tags = params_.k > 0;
    const int length = tags ? 25 : 24;
    if (in_.Peek(length) != (tags ? 0x001u << 13 | 1u << 12 | 0x001u : 0x001001u)) return;
    in_.Skip(length);
    if (params_.k >= 0) ReadRtcRest();
}

bool CcittReader::ReadLine1D() {
    uint32_t at = 0;
    bool black = false;
    size_t count = 0;
    uint32_t* const changes = row_.at.get();
    for (uint32_t step = 1; at < columns_; step++, black = !black) {
        const uint32_t run = ReadRun(in_, black);
        if (run == kBadRun || !Pay(step)) return false;
        at = std::min(columns_, at + run);
        // A run of nothing takes back the change before it.
        if (at == columns_) break;
        if (count > 0 && changes[count - 1] == at) {
            count--;
        } else {
            changes[count++] = at;
        }
    }
    row_.count = count;
    return true;
}

bool CcittReader::ReadLine2D() {
    const uint32_t* const above = above_.at.get();
    uint32_t* const changes = row_.at.get();
    const int64_t columns = columns_;
    size_t count = 0;
    const auto change = [&](int64_t at) {
        if (at >= columns) return;
        if (count > 0 && changes[count - 1] == at) {
            count--;
        } else {
            changes[count++] = static_cast<uint32_t>(at);
        }
    };
    int64_t at = -1;   // a0: a white pixel before the row
    size_t next = 0;   // b1 in `above`: the first change right of a0 to the colour that is not a0's
    for (uint32_t step = 1; at < columns; step++) {
        if (!Pay(step)) return false;
        // The change at an even place starts a black run: the row has as many changes, modulo 2.
        if ((next & 1) != (count & 1)) next++;
        while (above[next] <= at) next += 2;
        // One mode at a time: copying a row of V(0) at once has fewer instructions and takes as long (Zen 2).
        const ModeEntry mode = kModes.entry[in_.Peek(7)];
        if (mode.mode == Mode::Invalid) return false;
        in_.Skip(mode.length);
        if (mode.mode == Mode::Vertical) {
            const int64_t to = std::min(columns, int64_t(above[next]) + mode.delta);
            if (to < 0 || to < at) return false;
            change(to);
            at = to;
            next = mode.delta < 0 && next > 0 ? next - 1 : next + 1;
        } else if (mode.mode == Mode::Pass) {
            at = above[next + 1];
            next += 2;
        } else {
            const bool black = (count & 1) != 0;
            const uint32_t first = ReadRun(in_, black);
            const uint32_t second = first == kBadRun ? kBadRun : ReadRun(in_, !black);
            if (second == kBadRun) return false;
            const int64_t middle = std::min(columns, std::max<int64_t>(at, 0) + first);
            at = std::min(columns, middle + second);
            change(middle);
            change(at);
        }
    }
    row_.count = count;
    return true;
}

bool CcittReader::Next() {
    if (ended_) return false;
    if (rows_ >= maxRows_) {
        if (params_.endOfBlock) ReadEndOfBlock();
        return End(false);
    }
    if (!params_.endOfBlock && params_.rows > 0 && rows_ >= params_.rows) return End(false);

    bool eol = std::exchange(eolRead_, false);
    if (!eol) {
        if (rows_ > 0 && params_.byteAlign && !needsEol_ && !afterEol_) in_.AlignToByte();
        eol = ReadEol();
        if (rows_ == 0) {
            needsEol_ = needsEol_ || eol;
        } else if (needsEol_ && !eol) {
            if (!SkipToEol()) return End(false);
            eol = true;
        }
    }
    const bool mixed = params_.k > 0;
    bool oneDimensional = params_.k == 0;
    const auto readTag = [&] {
        oneDimensional = in_.Peek(1) == 1;
        in_.Skip(1);
    };
    if (eol) {
        if (mixed) readTag();
        if (ReadEol()) {
            if (params_.k >= 0) ReadRtcRest();
            return End(false);
        }
    }
    if (in_.AtEnd()) return End(false);
    if (!eol && mixed) readTag();
    afterEol_ = eol;

    if (rows_ > 0) std::swap(above_, row_);
    const bool good = (oneDimensional ? ReadLine1D() : ReadLine2D()) && !in_.PastEnd();
    if (!good) {
        const bool goesOn = params_.endOfLine && params_.k >= 0 && broken_ < params_.damagedRowsBeforeError &&
                            SkipToEol();
        if (!goesOn) return End(true);
        eolRead_ = true;
        broken_++;
        row_.count = lastBroke_ ? 0 : above_.count;
        std::copy_n(above_.at.get(), row_.count, row_.at.get());
    }
    lastBroke_ = !good;
    std::fill_n(row_.at.get() + row_.count, kSentinels, columns_);
    rows_++;
    return work_.Decode(kRowUnits + columns_ / 64 + kCodeUnits * row_.count) || End(false);
}

void CcittReader::Write(uint8_t* out) const {
    const uint8_t white = params_.blackIs1 ? 0x00 : 0xFF;
    std::memset(out, white, (columns_ + 7) / 8);
    // The row's end stands behind its changes.
    for (size_t i = 0; i < row_.count; i += 2) {
        const uint32_t start = row_.at[i], last = row_.at[i + 1] - 1;
        const uint32_t first = start >> 3, end = last >> 3;
        const uint8_t head = static_cast<uint8_t>(0xFF >> (start & 7)),
                      tail = static_cast<uint8_t>(0xFF << (7 - (last & 7)));
        if (first == end) {
            out[first] ^= static_cast<uint8_t>(head & tail);
            continue;
        }
        out[first] ^= head;
        std::memset(out + first + 1, white ^ 0xFF, end - first - 1);
        out[end] ^= tail;
    }
}

namespace {

class CcittRows final : public ImageRows {
public:
    CcittRows(const uint8_t* data, size_t size, const CcittParams& params, const RowShape& shape, PageWork& work)
        : reader_(data, size, params, std::numeric_limits<int>::max(), work),
          work_(work),
          line_((static_cast<size_t>(params.columns) + 7) / 8),
          row_(shape.RowBytes()),
          given_(line_.size()),
          left_(shape.height) {
        width = shape.width;
        height = shape.height;
        components = shape.components;
        bits = shape.bits;
    }

    const uint8_t* Next() override {
        if (left_ == 0) return nullptr;
        left_--;
        if (line_.size() == row_.size()) {
            if (!reader_.Next()) return Ended();
            reader_.Write(line_.data());
            return line_.data();
        }
        size_t filled = 0;
        while (filled < row_.size()) {
            if (given_ == line_.size()) {
                if (!reader_.Next()) break;
                reader_.Write(line_.data());
                given_ = 0;
            }
            const size_t n = std::min(row_.size() - filled, line_.size() - given_);
            std::memcpy(row_.data() + filled, line_.data() + given_, n);
            filled += n;
            given_ += n;
        }
        if (filled < row_.size()) Ended();
        if (filled == 0 || work_.Stopped()) return nullptr;
        std::fill(row_.begin() + static_cast<std::ptrdiff_t>(filled), row_.end(), uint8_t(0));
        return row_.data();
    }

private:
    const uint8_t* Ended() {
        damaged = true;
        left_ = 0;
        return nullptr;
    }

    CcittReader reader_;
    PageWork& work_;
    std::vector<uint8_t> line_;  // a row of the filter's
    std::vector<uint8_t> row_;   // one of the image's, of another size
    size_t given_;               // of line_
    int left_;
};

} // namespace

std::unique_ptr<ImageRows> OpenCcitt(const uint8_t* data, size_t size, const CcittParams& params, const RowShape& shape,
                                     PageWork& work) {
    return std::make_unique<CcittRows>(data, size, params, shape, work);
}

} // namespace rgui::pdf
