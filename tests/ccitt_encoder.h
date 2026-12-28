// SPDX-License-Identifier: Apache-2.0
// An encoder of CCITT Group 3 and 4 written from T.4 and T.6, with its own copy of the code tables as bit
// strings, for the tests and the seeds of the fuzzers. From RayoPDF (Apache-2.0, same authors),
// tests/test_image_ccitt.cpp at commit 90736c6.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rgui::ccitttest {

// ---------------------------------------------------------------- the encoder's code tables

inline const char* const kWhiteTerminating[64] = {
    "00110101", "000111",   "0111",     "1000",     "1011",     "1100",     "1110",     "1111",
    "10011",    "10100",    "00111",    "01000",    "001000",   "000011",   "110100",   "110101",
    "101010",   "101011",   "0100111",  "0001100",  "0001000",  "0010111",  "0000011",  "0000100",
    "0101000",  "0101011",  "0010011",  "0100100",  "0011000",  "00000010", "00000011", "00011010",
    "00011011", "00010010", "00010011", "00010100", "00010101", "00010110", "00010111", "00101000",
    "00101001", "00101010", "00101011", "00101100", "00101101", "00000100", "00000101", "00001010",
    "00001011", "01010010", "01010011", "01010100", "01010101", "00100100", "00100101", "01011000",
    "01011001", "01011010", "01011011", "01001010", "01001011", "00110010", "00110011", "00110100",
};

// Runs 64, 128, ..., 1728.
inline const char* const kWhiteMakeup[27] = {
    "11011",     "10010",     "010111",    "0110111",   "00110110",  "00110111",  "01100100",
    "01100101",  "01101000",  "01100111",  "011001100", "011001101", "011010010", "011010011",
    "011010100", "011010101", "011010110", "011010111", "011011000", "011011001", "011011010",
    "011011011", "010011000", "010011001", "010011010", "011000",    "010011011",
};

inline const char* const kBlackTerminating[64] = {
    "0000110111",   "010",          "11",           "10",           "011",
    "0011",         "0010",         "00011",        "000101",       "000100",
    "0000100",      "0000101",      "0000111",      "00000100",     "00000111",
    "000011000",    "0000010111",   "0000011000",   "0000001000",   "00001100111",
    "00001101000",  "00001101100",  "00000110111",  "00000101000",  "00000010111",
    "00000011000",  "000011001010", "000011001011", "000011001100", "000011001101",
    "000001101000", "000001101001", "000001101010", "000001101011", "000011010010",
    "000011010011", "000011010100", "000011010101", "000011010110", "000011010111",
    "000001101100", "000001101101", "000011011010", "000011011011", "000001010100",
    "000001010101", "000001010110", "000001010111", "000001100100", "000001100101",
    "000001010010", "000001010011", "000000100100", "000000110111", "000000111000",
    "000000100111", "000000101000", "000001011000", "000001011001", "000000101011",
    "000000101100", "000001011010", "000001100110", "000001100111",
};

inline const char* const kBlackMakeup[27] = {
    "0000001111",    "000011001000",  "000011001001",  "000001011011",  "000000110011",
    "000000110100",  "000000110101",  "0000001101100", "0000001101101", "0000001001010",
    "0000001001011", "0000001001100", "0000001001101", "0000001110010", "0000001110011",
    "0000001110100", "0000001110101", "0000001110110", "0000001110111", "0000001010010",
    "0000001010011", "0000001010100", "0000001010101", "0000001011010", "0000001011011",
    "0000001100100", "0000001100101",
};

// Runs 1792, 1856, ..., 2560, both colours.
inline const char* const kExtendedMakeup[13] = {
    "00000001000",  "00000001100",  "00000001101",  "000000010010", "000000010011",
    "000000010100", "000000010101", "000000010110", "000000010111", "000000011100",
    "000000011101", "000000011110", "000000011111",
};

inline const char* const kEol = "000000000001";

// ---------------------------------------------------------------- bit writer

class BitWriter {
public:
    void Put(const char* bits) {
        for (const char* p = bits; *p; p++) PutBit(*p == '1');
    }
    void PutBit(bool bit) {
        if (count_ % 8 == 0) bytes_.push_back(0);
        if (bit) bytes_.back() = static_cast<char>(bytes_.back() | (0x80 >> (count_ % 8)));
        count_++;
    }
    void Align() {
        while (count_ % 8 != 0) PutBit(false);
    }
    size_t Bits() const { return count_; }
    const std::string& Bytes() const { return bytes_; }

private:
    std::string bytes_;
    size_t count_ = 0;
};

// ---------------------------------------------------------------- encoder

using Row = std::vector<uint8_t>;  // one byte per pixel, 1 black
using Image = std::vector<Row>;

inline void PutRun(BitWriter& out, uint32_t run, bool black) {
    while (run >= 2560 + 64) {  // longer runs repeat the largest make-up code
        out.Put(kExtendedMakeup[12]);
        run -= 2560;
    }
    if (run >= 64) {
        const uint32_t makeup = run / 64;  // 1-40
        if (makeup <= 27) {
            out.Put(black ? kBlackMakeup[makeup - 1] : kWhiteMakeup[makeup - 1]);
        } else {
            out.Put(kExtendedMakeup[makeup - 28]);
        }
        run %= 64;
    }
    out.Put(black ? kBlackTerminating[run] : kWhiteTerminating[run]);
}

inline void Encode1D(BitWriter& out, const Row& row) {
    const uint32_t columns = static_cast<uint32_t>(row.size());
    uint32_t x = 0;
    bool black = false;
    while (x < columns) {
        uint32_t end = x;
        while (end < columns && (row[end] != 0) == black) end++;
        PutRun(out, end - x, black);
        x = end;
        black = !black;
    }
}

// The first changing element right of `from` (-1: the row's start) whose colour is `black`
// (a changing element's colour is that of its pixel), or columns.
inline uint32_t NextChangeOf(const Row& row, int64_t from, bool black) {
    const uint32_t columns = static_cast<uint32_t>(row.size());
    for (int64_t x = from + 1; x < columns; x++) {
        const bool previous = x > 0 ? row[size_t(x - 1)] != 0 : false;
        const bool here = row[size_t(x)] != 0;
        if (here != previous && here == black) return static_cast<uint32_t>(x);
    }
    return columns;
}

inline uint32_t NextChange(const Row& row, int64_t from) {
    const uint32_t columns = static_cast<uint32_t>(row.size());
    for (int64_t x = from + 1; x < columns; x++) {
        const bool previous = x > 0 ? row[size_t(x - 1)] != 0 : false;
        if ((row[size_t(x)] != 0) != previous) return static_cast<uint32_t>(x);
    }
    return columns;
}

// T.4 4.2.1.3.4: pass, vertical or horizontal mode for each changing element.
inline void Encode2D(BitWriter& out, const Row& reference, const Row& row) {
    static const char* const kVertical[7] = {"0000010", "000010", "010", "1", "011", "000011", "0000011"};
    const uint32_t columns = static_cast<uint32_t>(row.size());
    int64_t a0 = -1;
    bool black = false;
    while (a0 < int64_t(columns)) {
        const uint32_t a1 = NextChange(row, a0);
        const uint32_t b1 = NextChangeOf(reference, a0, !black);
        const uint32_t b2 = NextChange(reference, b1);
        if (b2 < a1) {
            out.Put("0001");
            a0 = b2;
        } else if (int64_t(a1) - b1 >= -3 && int64_t(a1) - b1 <= 3) {
            out.Put(kVertical[int64_t(a1) - b1 + 3]);
            a0 = a1;
            black = !black;
        } else {
            const uint32_t a2 = NextChange(row, a1);
            out.Put("001");
            const uint32_t start = a0 < 0 ? 0 : static_cast<uint32_t>(a0);
            PutRun(out, a1 - start, black);
            PutRun(out, a2 - a1, !black);
            a0 = a2;
        }
    }
}

enum class Align : uint8_t {
    None,
    Rows,         // every row starts on a byte boundary (no end-of-line patterns)
    FillThenEol,  // fill bits so that each end-of-line pattern ends on a byte boundary
    EolAtByte,    // each end-of-line pattern starts on a byte boundary, the row follows directly
};

struct Mode {
    int32_t k = -1;
    bool eol = false;
    Align align = Align::None;
    bool terminator = true;  // EOFB (K < 0) or RTC
};

inline void PutEol(BitWriter& out, Align align) {
    if (align == Align::FillThenEol) {
        while ((out.Bits() + 12) % 8 != 0) out.PutBit(false);
    } else if (align == Align::EolAtByte) {
        out.Align();
    }
    out.Put(kEol);
}

inline std::string Encode(const Image& image, const Mode& mode) {
    BitWriter out;
    Row white(image.empty() ? 0 : image[0].size(), 0);
    for (size_t y = 0; y < image.size(); y++) {
        if (mode.eol) {
            PutEol(out, mode.align);
        } else if (mode.align == Align::Rows) {
            out.Align();
        }
        const bool twoDimensional = mode.k < 0 || (mode.k > 0 && y % static_cast<size_t>(mode.k) != 0);
        if (mode.k > 0) out.PutBit(!twoDimensional);
        if (twoDimensional) {
            Encode2D(out, y == 0 ? white : image[y - 1], image[y]);
        } else {
            Encode1D(out, image[y]);
        }
    }
    if (mode.terminator) {
        if (mode.align == Align::Rows) out.Align();
        const int count = mode.k < 0 ? 2 : 6;
        for (int i = 0; i < count; i++) {
            PutEol(out, mode.align == Align::Rows ? Align::None : mode.align);
            if (mode.k > 0) out.PutBit(true);
        }
    }
    return out.Bytes();
}

// ---------------------------------------------------------------- test images

inline uint32_t g_seed = 1;

inline uint32_t Next() {
    g_seed = (1103515245u * g_seed + 12345u) & 0x7FFFFFFFu;
    return g_seed >> 8;
}

// Rows that mostly follow the row above (so every two-dimensional mode occurs), with new runs,
// shifted edges and the occasional unrelated row.
inline Image MakeImage(uint32_t columns, uint32_t height) {
    Image image;
    Row previous(columns, 0);
    for (uint32_t y = 0; y < height; y++) {
        Row row = previous;
        const uint32_t kind = Next() % 8;
        if (kind == 0 || y == 0) {
            bool black = Next() % 2 != 0;
            for (uint32_t x = 0; x < columns;) {
                const uint32_t run = 1 + Next() % (Next() % 4 == 0 ? 300 : 12);
                for (uint32_t i = 0; i < run && x < columns; i++, x++) row[x] = black ? 1 : 0;
                black = !black;
            }
        } else {
            const uint32_t edits = 1 + Next() % 6;
            for (uint32_t e = 0; e < edits; e++) {
                const uint32_t x = Next() % columns;
                const uint32_t length = 1 + Next() % 9;
                const uint8_t value = static_cast<uint8_t>(Next() % 2);
                for (uint32_t i = 0; i < length && x + i < columns; i++) row[x + i] = value;
            }
            if (kind == 1 && columns > 4) {  // shift right by 1-4
                const uint32_t shift = 1 + Next() % 4;
                for (uint32_t x = columns; x-- > shift;) row[x] = row[x - shift];
            }
        }
        if (y % 17 == 5) row.assign(columns, 0);
        if (y % 23 == 7) row.assign(columns, 1);
        image.push_back(row);
        previous = row;
    }
    return image;
}

} // namespace rgui::ccitttest
