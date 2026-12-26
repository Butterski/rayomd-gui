// SPDX-License-Identifier: Apache-2.0
// Encoders of JBIG2 segments written from ITU-T T.88 (its MQ coder, integers, generic and refinement regions, symbol
// dictionaries), pixel by pixel, for the tests and the seeds of the fuzzers. From RayoPDF (Apache-2.0, same
// authors), tests/test_image_jbig2.cpp at commit 90736c6.
#pragma once

#include "pdf/jbig2_internal.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace rgui::jbig2test {

using namespace rgui::pdf::jbig2;

// ---------------------------------------------------------------- bits and bitmaps

inline std::string Hex(const char* hex) {
    std::string out;
    for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) {
        const auto nibble = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
        out += static_cast<char>(nibble(hex[i]) << 4 | nibble(hex[i + 1]));
    }
    return out;
}

inline void Put32(std::string& s, uint32_t v) {
    for (int i = 3; i >= 0; i--) s += static_cast<char>((v >> (8 * i)) & 0xFF);
}
inline void Put16(std::string& s, uint32_t v) {
    s += static_cast<char>((v >> 8) & 0xFF);
    s += static_cast<char>(v & 0xFF);
}

class BitWriter {
public:
    void Bits(uint64_t v, int n) {
        for (int i = n - 1; i >= 0; i--) Bit(uint32_t(v >> i) & 1u);
    }
    void Bit(uint32_t b) {
        if (count_ % 8 == 0) bytes_ += '\0';
        if (b) bytes_.back() = static_cast<char>(bytes_.back() | (0x80 >> (count_ % 8)));
        count_++;
    }
    void Code(const char* bits) {
        for (const char* p = bits; *p; p++)
            if (*p == '0' || *p == '1') Bit(uint32_t(*p - '0'));
    }
    void Align() { count_ = 8 * bytes_.size(); }
    const std::string& Bytes() const { return bytes_; }

private:
    std::string bytes_;
    size_t count_ = 0;
};

// One byte per pixel, 1 = black.
struct Image {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> px;
    Image() = default;
    Image(int w, int h, uint8_t v = 0) : width(w), height(h), px(size_t(w) * size_t(h), v) {}
    uint32_t Get(int64_t x, int64_t y) const {
        return x < 0 || y < 0 || x >= width || y >= height ? 0u : px[size_t(y) * size_t(width) + size_t(x)];
    }
    void Set(int x, int y, uint32_t v) { px[size_t(y) * size_t(width) + size_t(x)] = static_cast<uint8_t>(v); }
};

inline uint32_t g_seed = 12345;
inline uint32_t Random() {
    g_seed = g_seed * 1103515245u + 12345u;
    return (g_seed >> 16) & 0x7FFF;
}

// Blobs and noise, with repeated and blank rows (so typical prediction has rows to skip).
inline Image RandomImage(int w, int h, int density) {
    Image img(w, h);
    for (int y = 0; y < h; y++) {
        if (y > 0 && Random() % 5 == 0) {
            for (int x = 0; x < w; x++) img.Set(x, y, img.Get(x, y - 1));
            continue;
        }
        if (Random() % 7 == 0) continue;
        for (int x = 0; x < w; x++) {
            const uint32_t near = img.Get(x - 1, y) + img.Get(x, y - 1);
            img.Set(x, y, Random() % 100 < uint32_t(density + int(near) * 25) ? 1u : 0u);
        }
    }
    return img;
}

// ---------------------------------------------------------------- test-side encoders

// The MQ encoder of T.88 E.2 (INITENC, CODEMPS/CODELPS, RENORME, BYTEOUT, FLUSH).
class MqEncoder {
public:
    MqEncoder() { out_.push_back(0); }  // the byte before the first (B = 0)

    void Encode(Context& cx, uint32_t d) {
        const QeEntry& e = kQeTable[cx >> 1];
        uint32_t mps = cx & 1u;
        const uint32_t qe = e.qe;
        a_ -= qe;
        if (d == mps) {
            if ((a_ & 0x8000) != 0) {
                c_ += qe;
                return;
            }
            if (a_ < qe) a_ = qe;
            else c_ += qe;
            cx = static_cast<Context>(e.nmps << 1 | mps);
        } else {
            if (a_ < qe) c_ += qe;
            else a_ = qe;
            if (e.switchMps) mps ^= 1u;
            cx = static_cast<Context>(e.nlps << 1 | mps);
        }
        do {
            a_ <<= 1;
            c_ <<= 1;
            if (--ct_ == 0) ByteOut();
        } while ((a_ & 0x8000) == 0);
    }

    std::string Finish() {
        const uint32_t top = c_ + a_;
        c_ |= 0xFFFF;
        if (c_ >= top) c_ -= 0x8000;
        c_ <<= ct_;
        ByteOut();
        c_ <<= ct_;
        ByteOut();
        if (out_.back() != 0xFF) out_.push_back(0xFF);
        out_.push_back(0xAC);
        return std::string(out_.begin() + 1, out_.end());
    }

private:
    void ByteOut() {
        if (out_.back() == 0xFF) {
            out_.push_back(static_cast<uint8_t>(c_ >> 20));
            c_ &= 0xFFFFF;
            ct_ = 7;
        } else if (c_ < 0x8000000) {
            out_.push_back(static_cast<uint8_t>(c_ >> 19));
            c_ &= 0x7FFFF;
            ct_ = 8;
        } else {
            out_.back()++;
            if (out_.back() == 0xFF) {
                c_ &= 0x7FFFFFF;
                out_.push_back(static_cast<uint8_t>(c_ >> 20));
                c_ &= 0xFFFFF;
                ct_ = 7;
            } else {
                out_.push_back(static_cast<uint8_t>(c_ >> 19));
                c_ &= 0x7FFFF;
                ct_ = 8;
            }
        }
    }

    std::vector<uint8_t> out_;
    uint32_t a_ = 0x8000;
    uint32_t c_ = 0;
    int ct_ = 12;
};

// Annex A.2 in reverse; `oob` codes OOB.
inline void EncodeInt(MqEncoder& e, IntContexts& cx, int64_t value, bool oob = false) {
    uint32_t prev = 1;
    const auto bit = [&](uint32_t d) {
        e.Encode(cx.cx[prev], d);
        prev = prev < 256 ? (prev << 1 | d) : (((prev << 1 | d) & 511u) | 256u);
    };
    if (oob) {
        bit(1), bit(0), bit(0), bit(0);
        return;
    }
    const uint64_t magnitude = value < 0 ? uint64_t(-value) : uint64_t(value);
    struct Range {
        uint64_t last;
        uint32_t prefix;
        int prefixBits;
        int bits;
        uint64_t offset;
    };
    static const Range kRanges[] = {{3, 0, 1, 2, 0},        {19, 2, 2, 4, 4},      {83, 6, 3, 6, 20},
                                    {339, 14, 4, 8, 84},    {4435, 30, 5, 12, 340}, {~0ull, 31, 5, 32, 4436}};
    bit(value < 0 ? 1u : 0u);
    for (const Range& r : kRanges) {
        if (magnitude > r.last) continue;
        for (int i = r.prefixBits - 1; i >= 0; i--) bit((r.prefix >> i) & 1u);
        const uint64_t v = magnitude - r.offset;
        for (int i = r.bits - 1; i >= 0; i--) bit(uint32_t(v >> i) & 1u);
        return;
    }
}

inline void EncodeIaid(MqEncoder& e, Context* cx, int length, uint32_t id) {
    uint32_t prev = 1;
    for (int i = length - 1; i >= 0; i--) {
        const uint32_t d = (id >> i) & 1u;
        e.Encode(cx[prev], d);
        prev = prev << 1 | d;
    }
}

// The generic region templates of T.88 figures 3-6 as (dx, dy) by context bit, bit 0 first;
// (99, k) marks AT pixel A<k+1>.
struct Pixel {
    int dx;
    int dy;
};
inline const std::vector<Pixel> kGenericTemplates[4] = {
    {{-1, 0}, {-2, 0}, {-3, 0}, {-4, 0}, {99, 0}, {2, -1}, {1, -1}, {0, -1}, {-1, -1}, {-2, -1}, {99, 1}, {99, 2},
     {1, -2}, {0, -2}, {-1, -2}, {99, 3}},
    {{-1, 0}, {-2, 0}, {-3, 0}, {99, 0}, {2, -1}, {1, -1}, {0, -1}, {-1, -1}, {-2, -1}, {2, -2}, {1, -2}, {0, -2},
     {-1, -2}},
    {{-1, 0}, {-2, 0}, {99, 0}, {1, -1}, {0, -1}, {-1, -1}, {-2, -1}, {1, -2}, {0, -2}, {-1, -2}},
    {{-1, 0}, {-2, 0}, {-3, 0}, {-4, 0}, {99, 0}, {1, -1}, {0, -1}, {-1, -1}, {-2, -1}, {-3, -1}},
};
constexpr uint32_t kSltp[4] = {0x9B25, 0x0795, 0x00E5, 0x0195};

// 6.2.5.7 in reverse. `skip` (may be null) marks pixels not coded (they must be 0).
inline void EncodeGeneric(MqEncoder& e, std::vector<Context>& cx, const Image& img, int templ, bool tpgdon,
                          const int* at, const Image* skip = nullptr) {
    uint32_t ltp = 0;
    for (int y = 0; y < img.height; y++) {
        if (tpgdon) {
            bool same = true;
            for (int x = 0; x < img.width && same; x++) same = img.Get(x, y) == img.Get(x, y - 1);
            e.Encode(cx[kSltp[templ]], (same ? 1u : 0u) ^ ltp);
            ltp = same ? 1u : 0u;
            if (same) continue;
        }
        for (int x = 0; x < img.width; x++) {
            if (skip != nullptr && skip->Get(x, y)) continue;
            uint32_t context = 0;
            const std::vector<Pixel>& t = kGenericTemplates[templ];
            for (size_t b = 0; b < t.size(); b++) {
                const Pixel p = t[b].dx == 99 ? Pixel{at[2 * t[b].dy], at[2 * t[b].dy + 1]} : t[b];
                context |= img.Get(x + p.dx, y + p.dy) << b;
            }
            e.Encode(cx[context], img.Get(x, y));
        }
    }
}

// 6.3.5.6 in reverse, with the decoder's context bit order (any one order is valid as long as
// encoder and decoder agree, apart from the SLTP context: the reference pixel alone).
inline void EncodeRefinement(MqEncoder& e, std::vector<Context>& cx, const Image& img, const Image& ref, int templ,
                      bool tpgron, const int* at, int64_t dx, int64_t dy) {
    const auto context = [&](int64_t x, int64_t y) {
        const int64_t rx = x - dx;
        const int64_t ry = y - dy;
        if (templ == 0)
            return img.Get(x - 1, y) | img.Get(x + 1, y - 1) << 1 | img.Get(x, y - 1) << 2 |
                   img.Get(x + at[0], y + at[1]) << 3 | ref.Get(rx + 1, ry + 1) << 4 | ref.Get(rx, ry + 1) << 5 |
                   ref.Get(rx - 1, ry + 1) << 6 | ref.Get(rx + 1, ry) << 7 | ref.Get(rx, ry) << 8 |
                   ref.Get(rx - 1, ry) << 9 | ref.Get(rx + 1, ry - 1) << 10 | ref.Get(rx, ry - 1) << 11 |
                   ref.Get(rx + at[2], ry + at[3]) << 12;
        return img.Get(x - 1, y) | img.Get(x + 1, y - 1) << 1 | img.Get(x, y - 1) << 2 | img.Get(x - 1, y - 1) << 3 |
               ref.Get(rx + 1, ry + 1) << 4 | ref.Get(rx, ry + 1) << 5 | ref.Get(rx + 1, ry) << 6 |
               ref.Get(rx, ry) << 7 | ref.Get(rx - 1, ry) << 8 | ref.Get(rx, ry - 1) << 9;
    };
    // The prediction of a pixel: 0 or 1 when its 3 x 3 reference neighbourhood is uniform, else -1.
    const auto predicted = [&](int64_t x, int64_t y) {
        const uint32_t v = ref.Get(x - dx, y - dy);
        for (int j = -1; j <= 1; j++)
            for (int i = -1; i <= 1; i++)
                if (ref.Get(x - dx + i, y - dy + j) != v) return -1;
        return int(v);
    };
    uint32_t ltp = 0;
    for (int y = 0; y < img.height; y++) {
        if (tpgron) {
            bool typical = true;
            for (int x = 0; x < img.width && typical; x++) {
                const int p = predicted(x, y);
                typical = p < 0 || uint32_t(p) == img.Get(x, y);
            }
            e.Encode(cx[templ == 0 ? 1u << 8 : 1u << 7], (typical ? 1u : 0u) ^ ltp);
            ltp = typical ? 1u : 0u;
        }
        for (int x = 0; x < img.width; x++) {
            if (ltp && predicted(x, y) >= 0) continue;
            e.Encode(cx[context(x, y)], img.Get(x, y));
        }
    }
}

// ---------------------------------------------------------------- segments

inline std::string RegionInfo(uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint32_t flags) {
    std::string s;
    Put32(s, w), Put32(s, h), Put32(s, x), Put32(s, y);
    s += static_cast<char>(flags);
    return s;
}

inline std::string PageInfo(uint32_t w, uint32_t h, uint32_t flags, uint32_t striping = 0) {
    std::string s;
    Put32(s, w), Put32(s, h), Put32(s, 0), Put32(s, 0);
    s += static_cast<char>(flags);
    Put16(s, striping);
    return s;
}

// A segment (7.2) with short-form fields; `length` overrides the data length field.
inline void Segment(std::string& out, uint32_t number, uint32_t type, const std::vector<uint32_t>& refs,
             const std::string& data, uint32_t length = 0xFFFFFFFEu) {
    Put32(out, number);
    out += static_cast<char>(type);
    if (refs.size() <= 4) {
        out += static_cast<char>(refs.size() << 5);
    } else {
        Put32(out, 0xE0000000u | uint32_t(refs.size()));
        out.append((refs.size() + 8) / 8, '\0');
    }
    for (uint32_t r : refs) {
        if (number <= 256) out += static_cast<char>(r);
        else if (number <= 65536) Put16(out, r);
        else Put32(out, r);
    }
    out += '\1';  // page 1
    Put32(out, length == 0xFFFFFFFEu ? uint32_t(data.size()) : length);
    out += data;
}

inline std::string GenericData(const Image& img, uint32_t x, uint32_t y, uint32_t op, int templ, bool tpgdon,
                               const int* at) {
    std::string d = RegionInfo(uint32_t(img.width), uint32_t(img.height), x, y, op);
    d += static_cast<char>(templ << 1 | (tpgdon ? 8 : 0));
    for (int i = 0; i < (templ == 0 ? 8 : 2); i++) d += static_cast<char>(at[i]);
    MqEncoder e;
    std::vector<Context> cx(65536, 0);
    EncodeGeneric(e, cx, img, templ, tpgdon, at);
    return d + e.Finish();
}

inline void Draw(Image& page, const Image& src, int64_t x, int64_t y, uint32_t op) {
    for (int j = 0; j < src.height; j++)
        for (int i = 0; i < src.width; i++) {
            const int64_t px = x + i;
            const int64_t py = y + j;
            if (px < 0 || py < 0 || px >= page.width || py >= page.height) continue;
            const uint32_t d = page.Get(px, py);
            const uint32_t s = src.Get(i, j);
            uint32_t v = s;
            if (op == 0) v = d | s;
            else if (op == 1) v = d & s;
            else if (op == 2) v = d ^ s;
            else if (op == 3) v = (d ^ s) ^ 1u;
            page.Set(int(px), int(py), v);
        }
}

// A symbol dictionary segment's data (arithmetic, template `templ`, nominal AT), coding `symbols`
// in height classes of their order (each class one height), exporting all of them.
inline std::string SymbolDictionary(const std::vector<Image>& symbols, int templ, std::vector<Context>& gb,
                                    uint32_t flags = 0, uint32_t numInputs = 0) {
    std::string d;
    Put16(d, flags | uint32_t(templ) << 10);
    const int at[8] = {templ <= 1 ? 3 : 2, -1, -3, -1, 2, -2, -2, -2};
    for (int i = 0; i < (templ == 0 ? 8 : 2); i++) d += static_cast<char>(at[i]);
    Put32(d, uint32_t(symbols.size()) + numInputs);
    Put32(d, uint32_t(symbols.size()));
    MqEncoder e;
    IntContexts iadh, iadw, iaex;
    iadh.Reset(), iadw.Reset(), iaex.Reset();
    int height = 0;
    size_t i = 0;
    while (i < symbols.size()) {
        EncodeInt(e, iadh, symbols[i].height - height);
        height = symbols[i].height;
        int width = 0;
        for (; i < symbols.size() && symbols[i].height == height; i++) {
            EncodeInt(e, iadw, symbols[i].width - width);
            width = symbols[i].width;
            EncodeGeneric(e, gb, symbols[i], templ, false, at);
        }
        EncodeInt(e, iadw, 0, true);
    }
    // Export the inputs and the new symbols: a run of 0 not exported, then all.
    EncodeInt(e, iaex, 0);
    EncodeInt(e, iaex, int64_t(symbols.size() + numInputs));
    return d + e.Finish();
}

// T.88 H.1: a file header, then 21 segments; page 1 (segments 1-7) and page 2 (8-14) code the
// same 64 x 56 page with Huffman/MMR and with arithmetic coding, page 3 (15-19) a 37 x 8 page.
inline constexpr char kAnnexH[] =
    "974A42320D0A1A0A0100000003000000000001000000001800010000000100000001E9CBF40026AF04BFF0782FE00040"
    "000000013000010000001300000040000000380000000000000000010000000000020001010000001C00010000000200"
    "000002E5CDF80079E0841081F08210861079F00080000000030742000201000000310000002500000008000000040000"
    "0001000C0900100000000501100000000000000000000000000000000C4007087041D0000000042700010000002C0000"
    "00360000002C000000040000000B000126A071CEA7FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF8F0000000051001"
    "010000002D0104040000000F20D184611845F2F97C8F11C39E45F2F97D42850AAA84622FEEEC446222352A0A83B9DCEE"
    "77800000000617200501000000570000002000000024000000100000000F000100000008000000090000000000000000"
    "04000000AAAAAAAA8008008036D5556B5AD40040042EE952D2D2D28AA54A00200223E09524B4928A4A925492D24A292A"
    "494004004000000007310001000000000000000830000200000013000000400000003800000000000000000100000000"
    "00090001020000001B080002FF00000002000000024FE78C200E1DC7CF0111C4B26FFFAC0000000A0740000902000000"
    "1F00000025000000080000000400000001000C08000000058D6E5A124085FFAC0000000B270002000000230000003600"
    "00002C000000040000000B000803FFFDFF02FEFEFE04EEED87FBCB2BFFAC0000000C1001020000001C0604040000000F"
    "90716B6D99A7AA497DF2E5481FDC68BC6E40BBFFAC0000000D17200C020000003E000000200000002400000010000000"
    "0F0002000000080000000900000000000000000400000087CB821E66A414EB3C4A15FACCD6F3B16F4CEDBFA7BFFFAC00"
    "00000E310002000000000000000F30000300000013000000250000000800000000000000000100000000001000010000"
    "000016080002FF00000001000000014FE78D681B142F3FFFAC000000110021100300000020080202FFFFFFFFFF000000"
    "03000000024FE9D7D590C3B526A7FB6D14983FFFAC000000120720110300000025000000250000000800000000000000"
    "00008C1200000004A95C8BF4C37D966A28E5768FFFAC00000013310003000000000000001433000000000000";

} // namespace rgui::jbig2test
