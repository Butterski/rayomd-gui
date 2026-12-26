// SPDX-License-Identifier: Apache-2.0
// The JBIG2 decoder: the arithmetic decoder and Huffman tables on the sequences of T.88 annexes B and H, the
// stream of annex H (Huffman and MMR, arithmetic, refinement), then streams of the tests' own encoder in every
// template, AT position, reference corner and operator, limits, damage, and images of a PDF that share their globals.
#include "runner.h"

#include "jbig2_encoder.h"
#include "pdf_testing.h"

#include "pdf/images.h"
#include "pdf/jbig2.h"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace rgui::jbig2test;

enum class Result : uint8_t { Ok, Unsupported, TooLarge, Corrupt };
struct Info {
    uint32_t width = 0;
    uint32_t height = 0;
    bool damaged = false;
};

// The filter's bytes: 0 for black, 1 behind a row.
Result Run(const std::string& data, Info& info, std::string& rows, const std::string& globals = "",
           uint64_t work = uint64_t(1) << 28) {
    rgui::pdf::PageWork budget;
    budget.decode = work;
    info = Info();
    rows.clear();
    const auto shared = globals.empty() ? nullptr
                                        : rgui::pdf::ReadJbig2Globals(reinterpret_cast<const uint8_t*>(globals.data()),
                                                                      globals.size(), budget);
    if (!globals.empty() && !shared) return Result::Corrupt;
    Bitmap page;
    const Status status = DecodePage(reinterpret_cast<const uint8_t*>(data.data()), data.size(), shared.get(), budget,
                                     page, info.damaged);
    if (status != Status::Ok) {
        return status == Status::Corrupt    ? Result::Corrupt
               : status == Status::TooLarge ? Result::TooLarge
                                            : Result::Unsupported;
    }
    info.width = page.width;
    info.height = page.height;
    for (const uint8_t byte : page.data) rows += static_cast<char>(~byte);
    return Result::Ok;
}

// A decoded page against `expected` (1 = black): the output is 0 for black, padding bits 1.
bool SamePage(const std::string& rows, const Info& info, const Image& expected) {
    if (int(info.width) != expected.width || int(info.height) != expected.height) return false;
    const size_t stride = (size_t(info.width) + 7) / 8;
    if (rows.size() != stride * info.height) return false;
    for (int y = 0; y < expected.height; y++)
        for (size_t x = 0; x < stride * 8; x++) {
            const uint32_t bit = (uint8_t(rows[size_t(y) * stride + x / 8]) >> (7 - x % 8)) & 1u;
            const uint32_t want = x < size_t(expected.width) ? expected.Get(int64_t(x), y) ^ 1u : 1u;
            if (bit != want) return false;
        }
    return true;
}

// The rows of `image`, a bit a pixel.
std::string PackBits(const Image& image) {
    BitWriter out;
    for (int y = 0; y < image.height; y++, out.Align()) {
        for (int x = 0; x < image.width; x++) out.Bit(image.Get(x, y));
    }
    return out.Bytes();
}

Code DecodeBits(const char* bits, int table, int64_t& value) {
    BitWriter w;
    w.Code(bits);
    BitReader r(reinterpret_cast<const uint8_t*>(w.Bytes().data()), w.Bytes().size());
    return DecodeHuffman(r, StandardTable(table), value);
}

// The page of H.1 as poppler 26.10 decodes page 2 (pdfimages, PBM rows: 1 = black).
constexpr char kAnnexHPage[] =
    "000000000000000007878F0F0F00000008404880908000000807C88F90000000080848909000000008484F10908000000787C80F8F000000"
    "00000800000000000000080000000000000000000000000000000000000000000FFFFFFFFFFFFFC00FFFFFFFFFFFFFC00C000000000000C0"
    "0C000000000000C00C000000022200C00C00026666EE00C00C000002666600C00C000000000400C00C000000222200C00C0026666EEE00C0"
    "0C000026666700C00C000000004400C00C000002222600C00C006666EEEE00C00C000266667F00C00C000000044400C00C000022226600C0"
    "0C00666EEEEE00C00C00266667FF00C00C000000444600C00C000222266600C00C0066EEEEEF00C00C0066667FFF00C00C000004446600C0"
    "0C002222666E00C00C006EEEEEFF00C00C006667FFFF00C00C000044466600C00C00222666EF00C00C00EEEEEFFF00C00C00667FFFFF00C0"
    "0C000444666600C00C0022666EFF00C00C00EEEEFFFF00C00C0067FFFFFF00C00C004446666700C00C002666EFFF00C00C00EEEFFFFF00C0"
    "0C007FFFFFFF00C00C004466667F00C00C000000000000C00C000000000000C00FFFFFFFFFFFFFC00FFFFFFFFFFFFFC00000000000000000";

} // namespace

RGUI_TEST("jbig2.arithmetic") {
    // T.88 H.2: 256 decisions with one context, and the 30 bytes they code to.
    const std::string decisions = Hex("00020051000000C00352872AAAAAAAAA82C02000FCD79EF6BF7FED904F46A3BF");
    const std::string coded = Hex("84C73BFCE1A1430402200000410DBB86F4317FFF88FF37471ADB6ADFFFAC");
    MqDecoder mq;
    mq.Start(reinterpret_cast<const uint8_t*>(coded.data()), coded.size());
    Context cx = 0;
    std::string out(32, '\0');
    for (int i = 0; i < 256; i++)
        if (mq.Decode(cx)) out[size_t(i / 8)] = static_cast<char>(out[size_t(i / 8)] | (0x80 >> (i % 8)));
    CHECK(out == decisions);
    // Well-formed data: decoding all of it reads the end at most a couple of times.
    CHECK(!mq.Exhausted());
    MqEncoder e;
    Context ecx = 0;
    for (int i = 0; i < 256; i++) e.Encode(ecx, (uint8_t(decisions[size_t(i / 8)]) >> (7 - i % 8)) & 1u);
    CHECK(e.Finish() == coded);

    // Integers (A.2) over every range, OOB, and IAID (A.3).
    const int64_t values[] = {0, 1, -1, 3, -3, 4, 19, -20, 83, 84, -339, 340, 4435, -4436, 70000, -1000000,
                              4294967295ll + 4436};
    MqEncoder ie;
    IntContexts icx;
    icx.Reset();
    for (int64_t v : values) EncodeInt(ie, icx, v);
    EncodeInt(ie, icx, 0, true);
    std::vector<Context> idcx(1 << 10, 0);
    for (uint32_t id = 0; id < 1024; id += 37) EncodeIaid(ie, idcx.data(), 10, id);
    const std::string ints = ie.Finish();
    MqDecoder id;
    id.Start(reinterpret_cast<const uint8_t*>(ints.data()), ints.size());
    IntContexts dcx;
    dcx.Reset();
    for (int64_t v : values) {
        int64_t got = -7;
        CHECK(DecodeInt(id, dcx, got) && got == v);
    }
    int64_t oob = 0;
    CHECK(!DecodeInt(id, dcx, oob));
    std::vector<Context> didcx(1 << 10, 0);
    for (uint32_t v = 0; v < 1024; v += 37) CHECK(DecodeIaid(id, didcx.data(), 10) == v);
}

RGUI_TEST("jbig2.huffman") {
    // Codes quoted in T.88 H.1.
    int64_t v = 0;
    CHECK(DecodeBits("1110 100", 4, v) == Code::Value && v == 8);
    CHECK(DecodeBits("1110 010", 2, v) == Code::Value && v == 5);
    CHECK(DecodeBits("1110 011", 2, v) == Code::Value && v == 6);
    CHECK(DecodeBits("111111", 2, v) == Code::Oob);
    CHECK(DecodeBits("01000", 1, v) == Code::Value && v == 8);
    CHECK(DecodeBits("00010", 1, v) == Code::Value && v == 2);
    CHECK(DecodeBits("00 0000000", 6, v) == Code::Value && v == 0);
    CHECK(DecodeBits("00 0", 8, v) == Code::Value && v == 0);
    CHECK(DecodeBits("0", 12, v) == Code::Value && v == 1);
    CHECK(DecodeBits("10", 12, v) == Code::Value && v == 2);
    // Range lines: B.3's lower line (11111111 + 32 bits: -257 - n), B.15's upper (1111111: 25 + n),
    // B.8's OOB (01), B.14 (no ranges).
    CHECK(DecodeBits("11111111 00000000000000000000000000000101", 3, v) == Code::Value && v == -262);
    CHECK(DecodeBits("1111111 00000000000000000000000000000011", 15, v) == Code::Value && v == 28);
    CHECK(DecodeBits("01", 8, v) == Code::Oob);
    CHECK(DecodeBits("100", 14, v) == Code::Value && v == -2);
    CHECK(DecodeBits("1", 1, v) == Code::Error);  // data ends inside a code
    // Every line of B.7, at its first value.
    const std::pair<const char*, int> places[] = {
        {"1000 000000000", -1024}, {"000 00000000", -512}, {"1001 0000000", -256}, {"11010 000000", -128},
        {"11011 00000", -64},      {"1010 00000", -32},    {"1011 00000", 0},      {"11100 00000", 32},
        {"11101 000000", 64},      {"1100 0000000", 128},  {"001 00000000", 256},  {"010 000000000", 512},
        {"011 0000000000", 1024},
    };
    for (const auto& [bits, value] : places) CHECK(DecodeBits(bits, 7, v) == Code::Value && v == value);
    CHECK(DecodeBits("11110 00000000000000000000000000000000", 7, v) == Code::Value && v == -1025);
    CHECK(DecodeBits("11111 00000000000000000000000000000000", 7, v) == Code::Value && v == 2048);

    // A code table segment (B.2): OOB, prefix lengths in 3 bits, range lengths in 4, HTLOW -10,
    // HTHIGH 3. Lines -10..-7 (prefix 3, range 2), -6 (1, 0), -5..2 (3, 3); lower 4, upper 4,
    // OOB 3. B.3 codes: -6 '0', -10.. '100', -5.. '101', OOB '110', lower '1110', upper '1111'.
    std::string good;
    good += static_cast<char>(1 | (3 - 1) << 1 | (4 - 1) << 4);
    Put32(good, uint32_t(-10)), Put32(good, 3);
    BitWriter gw;
    gw.Bits(3, 3), gw.Bits(2, 4), gw.Bits(1, 3), gw.Bits(0, 4), gw.Bits(3, 3), gw.Bits(3, 4);
    gw.Bits(4, 3), gw.Bits(4, 3), gw.Bits(3, 3);
    good += gw.Bytes();
    OwnHuffTable user;
    rgui::pdf::PageWork work;
    Budget budget{work};
    CHECK(ParseTableSegment(reinterpret_cast<const uint8_t*>(good.data()), good.size(), user, budget) ==
          Status::Ok);
    const auto decode = [&](const char* bits, int64_t& value) {
        BitWriter w;
        w.Code(bits);
        BitReader r(reinterpret_cast<const uint8_t*>(w.Bytes().data()), w.Bytes().size());
        return DecodeHuffman(r, user, value);
    };
    CHECK(decode("0", v) == Code::Value && v == -6);
    CHECK(decode("100 11", v) == Code::Value && v == -7);
    CHECK(decode("101 111", v) == Code::Value && v == 2);
    CHECK(decode("110", v) == Code::Oob);
    CHECK(decode("1110 00000000000000000000000000000000", v) == Code::Value && v == -11);
    CHECK(decode("1111 00000000000000000000000000001000", v) == Code::Value && v == 11);
    // Refused: prefix lengths 2, 1, 3, 4, 4, 3 overflow the 4-bit codes (B.3 gives the 4-bit lines
    // the first code 10000); a range length past 32; data ending inside the lines.
    std::string overflow = good.substr(0, 9);
    BitWriter ow;
    ow.Bits(2, 3), ow.Bits(2, 4), ow.Bits(1, 3), ow.Bits(0, 4), ow.Bits(3, 3), ow.Bits(3, 4);
    ow.Bits(4, 3), ow.Bits(4, 3), ow.Bits(3, 3);
    overflow += ow.Bytes();
    CHECK(ParseTableSegment(reinterpret_cast<const uint8_t*>(overflow.data()), overflow.size(), user, budget) ==
                      Status::Corrupt);
    std::string wide = good.substr(0, 9);
    wide[0] = static_cast<char>((3 - 1) << 1 | (8 - 1) << 4);
    BitWriter ww;
    ww.Bits(1, 3), ww.Bits(33, 8), ww.Bits(0, 16);
    wide += ww.Bytes();
    CHECK(ParseTableSegment(reinterpret_cast<const uint8_t*>(wide.data()), wide.size(), user, budget) ==
          Status::Corrupt);
    CHECK(ParseTableSegment(reinterpret_cast<const uint8_t*>(good.data()), 10, user, budget) == Status::Corrupt);

    // 7.4.3.1.7 example 1: 32 symbol ID code lengths.
    const std::string ids = Hex("500335325300000000" "00000000000000350F" "8B309EB85F1DD28300");
    BitReader r(reinterpret_cast<const uint8_t*>(ids.data()), 27);
    std::vector<HuffLine> lines;
    OwnHuffTable codes;
    CHECK(ReadSymbolCodes(r, 32, lines, codes, budget) == Status::Ok && r.Position() == 27);
    const int expected[32] = {0, 0, 0, 9, 6, 6, 6, 6, 3, 4, 4, 4, 4, 4, 4, 0,
                              7, 9, 8, 7, 5, 5, 5, 5, 5, 5, 3, 6, 7, 4, 7, 7};
    for (int i = 0; i < 32; i++) CHECK(lines[size_t(i)].prefixLength == expected[i]);
}

RGUI_TEST("jbig2.annex_h") {
    const std::string file = Hex(kAnnexH);
    CHECK(file.size() == 0x35C);
    const std::string globals = file.substr(0x0D, 0x30 - 0x0D);  // segment 0, no page
    const std::string page1 = file.substr(0x30, 0x190 - 0x30);
    const std::string page2 = file.substr(0x190, 0x2AA - 0x190);
    const std::string page3 = file.substr(0x2AA, 0x351 - 0x2AA);
    const std::string poppler = Hex(kAnnexHPage);
    Image expected(64, 56);
    for (int y = 0; y < 56; y++)
        for (int x = 0; x < 64; x++) expected.Set(x, y, (uint8_t(poppler[size_t(y * 8 + x / 8)]) >> (7 - x % 8)) & 1u);
    Info info;
    std::string rows;
    CHECK(Run(page1, info, rows, globals) == Result::Ok && !info.damaged);
    CHECK(SamePage(rows, info, expected));
    CHECK(Run(page2, info, rows, globals) == Result::Ok && !info.damaged);
    CHECK(SamePage(rows, info, expected));
    // Page 3 is page 1's text region: the 37 x 8 pixels at (4, 1).
    Image text(37, 8);
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 37; x++) text.Set(x, y, expected.Get(x + 4, y + 1));
    CHECK(Run(page3, info, rows) == Result::Ok && !info.damaged);
    CHECK(SamePage(rows, info, text));
    // Page 1 without its globals: the text region's dictionary is missing.
    CHECK(Run(page1, info, rows) == Result::Ok && info.damaged);
    // The whole file as one stream (its file header is no segment): corrupt.
    CHECK(Run(file, info, rows) == Result::Corrupt && rows.empty());
    // Globals and page in one stream decode the first page and stop at its end of page.
    CHECK(Run(file.substr(0x0D), info, rows) == Result::Ok && SamePage(rows, info, expected));
}

RGUI_TEST("jbig2.generic") {
    // Every template, with and without TPGDON, AT pixels nominal, near (inside the row windows)
    // and far (read from the bitmap); the region at (3, 4) of an 80 x 50 page.
    const int atSets[3][8] = {
        {3, -1, -3, -1, 2, -2, -2, -2}, {7, -1, -8, -2, -8, 0, 5, -2}, {20, -3, -9, 0, 0, -5, 100, -1}};
    int tested = 0;
    for (int templ = 0; templ < 4; templ++)
        for (int tpgdon = 0; tpgdon < 2; tpgdon++)
            for (const int* at : atSets) {
                int nominal[8];
                std::memcpy(nominal, at, sizeof nominal);
                if (templ != 0 && at == atSets[0]) nominal[0] = templ <= 1 ? 3 : 2;
                const Image img = RandomImage(70, 37, 20 + templ * 5);
                std::string s;
                Segment(s, 0, 48, {}, PageInfo(80, 50, 0));
                Segment(s, 1, 39, {}, GenericData(img, 3, 4, 0, templ, tpgdon != 0, nominal));
                Segment(s, 2, 49, {}, "");
                Image page(80, 50);
                Draw(page, img, 3, 4, 0);
                Info info;
                std::string rows;
                CHECK(Run(s, info, rows) == Result::Ok && !info.damaged);
                CHECK(SamePage(rows, info, page));
                tested++;
            }
    CHECK(tested == 24);

    // An immediate generic region of unknown length (7.2.7): the row count after 0xFF 0xAC
    // cuts the region to its first 30 rows.
    {
        const int at[8] = {3, -1, -3, -1, 2, -2, -2, -2};
        const Image img = RandomImage(33, 40, 30);
        std::string data = GenericData(img, 0, 0, 0, 0, true, at);
        Put32(data, 30);
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(33, 0xFFFFFFFFu, 0, 0x8000 | 64));
        Segment(s, 1, 38, {}, data, 0xFFFFFFFFu);
        Segment(s, 2, 49, {}, "");
        Image page(33, 30);
        Draw(page, img, 0, 0, 0);
        Info info;
        std::string rows;
        CHECK(Run(s, info, rows) == Result::Ok && SamePage(rows, info, page));
        // The marker missing: corrupt before the page has anything; the page so far is kept.
        std::string cut = s.substr(0, s.size() - 11 - 6);
        CHECK(Run(cut, info, rows) == Result::Ok && info.damaged && info.height == 0);
    }

    // Arithmetic data cut to half their length: the rows decoded before the data ran out are
    // placed, the rest of the region stays white, and the page is damaged (decoding on would
    // decode filler).
    {
        const int at[8] = {3, -1, -3, -1, 2, -2, -2, -2};
        const Image img = RandomImage(64, 40, 35);
        std::string data = GenericData(img, 0, 0, 0, 0, false, at);
        data.resize(26 + (data.size() - 26) / 2);  // region info, flags and AT pixels, half the data
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(64, 40, 0));
        Segment(s, 1, 39, {}, data);
        Segment(s, 2, 49, {}, "");
        Info info;
        std::string rows;
        const bool ok = Run(s, info, rows) == Result::Ok && info.damaged && info.width == 64 &&
                        info.height == 40 && rows.size() == 8 * 40;
        bool kept = ok;
        for (int y = 0; kept && y < 10; y++)
            for (int x = 0; kept && x < 64; x++)
                kept = ((uint8_t(rows[size_t(y) * 8 + size_t(x) / 8]) >> (7 - x % 8)) & 1u) == (img.Get(x, y) ^ 1u);
        bool white = ok;
        for (size_t i = 39 * 8; white && i < rows.size(); i++) white = uint8_t(rows[i]) == 0xFF;
        CHECK(kept && white);
    }

    // The 12 AT pixels of EXTTEMPLATE: not read.
    {
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(8, 8, 0));
        std::string d = RegionInfo(8, 8, 0, 0, 0);
        d += static_cast<char>(0x10);
        d.append(24, '\0');
        Segment(s, 1, 39, {}, d);
        Info info;
        std::string rows;
        CHECK(Run(s, info, rows) == Result::Unsupported && rows.empty());
    }
}

RGUI_TEST("jbig2.refinement") {
    const int at[8] = {3, -1, -3, -1, 2, -2, -2, -2};
    const int rat[4] = {-1, -1, -1, -1};
    const int rat2[4] = {2, -3, -2, 4};
    // An immediate refinement of the page (no reference segment) replaces the region it refines:
    // templates 0 (nominal and moved AT pixels) and 1, with TPGRON.
    for (int variant = 0; variant < 3; variant++) {
        const int templ = variant == 2 ? 1 : 0;
        const int* ra = variant == 1 ? rat2 : rat;
        const Image base = RandomImage(60, 40, 30);
        Image refined(31, 22);
        for (int y = 0; y < 22; y++)
            for (int x = 0; x < 31; x++) refined.Set(x, y, base.Get(x + 12, y + 9) ^ (Random() % 23 == 0 ? 1u : 0u));
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(60, 40, 2));
        Segment(s, 1, 39, {}, GenericData(base, 0, 0, 0, 0, false, at));
        std::string d = RegionInfo(31, 22, 12, 9, 4);
        d += static_cast<char>(templ | 2);
        if (templ == 0)
            for (int i = 0; i < 4; i++) d += static_cast<char>(ra[i]);
        Image reference(31, 22);
        for (int y = 0; y < 22; y++)
            for (int x = 0; x < 31; x++) reference.Set(x, y, base.Get(x + 12, y + 9));
        MqEncoder e;
        std::vector<Context> cx(8192, 0);
        EncodeRefinement(e, cx, refined, reference, templ, true, ra, 0, 0);
        Segment(s, 2, 43, {}, d + e.Finish());
        Segment(s, 3, 49, {}, "");
        Image page = base;
        Draw(page, refined, 12, 9, 4);
        Info info;
        std::string rows;
        CHECK(Run(s, info, rows) == Result::Ok && !info.damaged);
        CHECK(SamePage(rows, info, page));
    }

    // Every offset of a reference, whose pixels left of the first column count too.
    for (int templ = 0; templ < 2; templ++) {
        for (int offset = 0; offset < 21 * 5; offset++) {
            const int dx = offset % 21 - 10, dy = offset / 21 - 2;
            const Image reference = RandomImage(21, 9, 60), refined = RandomImage(19, 11, 40);
            MqEncoder e;
            std::vector<Context> cx(8192, 0);
            EncodeRefinement(e, cx, refined, reference, templ, offset % 2 == 1, rat, dx, dy);
            const std::string data = e.Finish();
            const std::string packed = PackBits(reference);
            RefinementParams params;
            params.templateId = templ;
            params.tpgron = offset % 2 == 1;
            for (int i = 0; i < 4; i++) params.at[i] = static_cast<int8_t>(rat[i]);
            params.reference = {reinterpret_cast<const uint8_t*>(packed.data()), 21, 9, 3};
            params.dx = dx;
            params.dy = dy;
            rgui::pdf::PageWork work;
            Budget budget{work};
            Bitmap out;
            MqDecoder mq;
            mq.Start(reinterpret_cast<const uint8_t*>(data.data()), data.size());
            std::vector<Context> contexts(8192, 0);
            CHECK(Allocate(out, 19, 11, 0, budget) == Status::Ok);
            CHECK(DecodeRefinement(mq, contexts.data(), params, out, budget) == Status::Ok);
            CHECK(std::string(out.data.begin(), out.data.end()) == PackBits(refined));
        }
    }

    // Intermediate generic region, refined by an intermediate refinement region, refined again by
    // an immediate one drawn with XOR on a page of default pixel 1 (8.2 step 5 b, e, d).
    {
        const Image first = RandomImage(40, 25, 25);
        Image second = first;
        Image third = first;
        for (int k = 0; k < 40; k++) second.Set(int(Random() % 40), int(Random() % 25), 1);
        third = second;
        for (int k = 0; k < 40; k++) third.Set(int(Random() % 40), int(Random() % 25), 0);
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(50, 30, 4));
        Segment(s, 1, 36, {}, GenericData(first, 5, 2, 2, 0, false, at));
        for (int step = 0; step < 2; step++) {
            std::string d = RegionInfo(40, 25, 5, 2, 2);
            d += static_cast<char>(1);  // template 1, no TPGRON
            MqEncoder e;
            std::vector<Context> cx(8192, 0);
            EncodeRefinement(e, cx, step == 0 ? second : third, step == 0 ? first : second, 1, false, rat, 0, 0);
            Segment(s, uint32_t(2 + step), step == 0 ? 40 : 42, {uint32_t(1 + step)}, d + e.Finish());
        }
        Segment(s, 4, 49, {}, "");
        Image page(50, 30, 1);
        Draw(page, third, 5, 2, 2);
        Info info;
        std::string rows;
        CHECK(Run(s, info, rows) == Result::Ok && !info.damaged && SamePage(rows, info, page));
    }

    // Every external combination operator, on a page of default pixel 1, regions overlapping.
    {
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(45, 31, 4 | 64));
        Image page(45, 31, 1);
        for (uint32_t op = 0; op < 5; op++) {
            const Image img = RandomImage(17 + int(op), 13, 40);
            const uint32_t x = op * 7;
            const uint32_t y = op * 4;
            Segment(s, 1 + op, 39, {}, GenericData(img, x, y, op, 1, false, at));
            Draw(page, img, x, y, op);
        }
        // A region partly outside the page is cut.
        const Image wide = RandomImage(30, 10, 50);
        Segment(s, 6, 39, {}, GenericData(wide, 30, 25, 2, 2, true, at));
        Draw(page, wide, 30, 25, 2);
        Segment(s, 7, 49, {}, "");
        Info info;
        std::string rows;
        CHECK(Run(s, info, rows) == Result::Ok && SamePage(rows, info, page));
    }

    // A striped page of unknown height (default pixel 1) grows with its regions and end of stripe
    // segments (7.4.8.2, 7.4.10).
    {
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(21, 0xFFFFFFFFu, 4, 0x8000 | 16));
        const Image a = RandomImage(21, 10, 30);
        const Image b = RandomImage(15, 5, 30);
        Segment(s, 1, 39, {}, GenericData(a, 0, 0, 2, 3, false, at));
        std::string row;
        Put32(row, 14);
        Segment(s, 2, 50, {}, row);
        Segment(s, 3, 39, {}, GenericData(b, 2, 15, 1, 3, false, at));
        row.clear();
        Put32(row, 24);
        Segment(s, 4, 50, {}, row);
        Segment(s, 5, 49, {}, "");
        Image page(21, 25, 1);
        Draw(page, a, 0, 0, 2);
        Draw(page, b, 2, 15, 1);
        Info info;
        std::string rows;
        CHECK(Run(s, info, rows) == Result::Ok && SamePage(rows, info, page));
    }
}

RGUI_TEST("jbig2.text") {
    std::vector<Image> symbols;
    symbols.push_back(RandomImage(5, 7, 45));
    symbols.push_back(RandomImage(9, 7, 45));
    symbols.push_back(RandomImage(4, 11, 45));
    symbols.push_back(RandomImage(13, 11, 45));
    std::vector<Context> gb(65536, 0);
    const std::string dictionary = SymbolDictionary(symbols, 1, gb);

    // Instances by (symbol, S of the leading edge, T within the strip), two strips of 4 rows (T
    // bases 4 and 16); the third refined. The page position follows from the reference corner
    // (6.4.5 3c vi-x): along S the instance starts at its S; along T its corner sits at T.
    struct Instance {
        uint32_t id;
        int s;
        int t;
        bool refine;
    };
    const Instance instances[] = {{0, 2, 0, false}, {1, 9, 1, false}, {3, 20, 3, true},  {2, 40, 2, false},
                                  {2, 3, 0, false}, {0, 6, 3, false}, {1, 30, 1, false}, {3, 44, 2, false}};
    const int bases[2] = {4, 16};
    const int rat[4] = {-1, -1, -1, -1};
    for (int transposed = 0; transposed < 2; transposed++)
        for (int corner = 0; corner < 4; corner++) {
            const bool right = corner == 2 || corner == 3;
            const bool bottom = corner == 0 || corner == 2;
            const int strips = 4;
            const int dsOffset = -2;
            std::string d = RegionInfo(64, 50, 6, 3, 0);
            const uint32_t flags = 2 /* refine */ | 2u << 2 /* 4 strips */ | uint32_t(corner) << 4 |
                                   uint32_t(transposed) << 6 | 2u << 7 /* XOR */ | 1u << 9 /* default 1 */ |
                                   (uint32_t(dsOffset) & 31u) << 10;
            Put16(d, flags);
            for (int i = 0; i < 4; i++) d += static_cast<char>(rat[i]);
            Put32(d, 8);
            MqEncoder e;
            IntContexts iadt, iafs, iads, iait, iari, iardw, iardh, iardx, iardy;
            for (IntContexts* c : {&iadt, &iafs, &iads, &iait, &iari, &iardw, &iardh, &iardx, &iardy}) c->Reset();
            std::vector<Context> iaid(4, 0), gr(8192, 0);
            Image region(64, 50, 1);
            int stripT = 0;
            int firstS = 0;
            EncodeInt(e, iadt, 0);  // initial STRIPT 0
            for (int strip = 0; strip < 2; strip++) {
                const Instance* group = instances + strip * 4;
                EncodeInt(e, iadt, (bases[strip] - stripT) / strips);
                stripT = bases[strip];
                EncodeInt(e, iafs, group[0].s - firstS);
                firstS = group[0].s;
                int curS = 0;
                for (int k = 0; k < 4; k++) {
                    const Instance& in = group[k];
                    Image img = symbols[in.id];
                    if (k > 0) EncodeInt(e, iads, in.s - curS - dsOffset);
                    EncodeInt(e, iait, in.t);
                    EncodeIaid(e, iaid.data(), 2, in.id);
                    EncodeInt(e, iari, in.refine ? 1 : 0);
                    if (in.refine) {
                        // RDW 2, RDH -1, RDX -1, RDY 1: GRREFERENCEDX = floor(2 / 2) - 1 = 0,
                        // GRREFERENCEDY = floor(-1 / 2) + 1 = 0 (table 12).
                        Image r(img.width + 2, img.height - 1);
                        for (int y = 0; y < r.height; y++)
                            for (int x = 0; x < r.width; x++) r.Set(x, y, img.Get(x, y) ^ ((x + y) % 9 == 0 ? 1u : 0u));
                        EncodeInt(e, iardw, 2), EncodeInt(e, iardh, -1), EncodeInt(e, iardx, -1),
                            EncodeInt(e, iardy, 1);
                        EncodeRefinement(e, gr, r, img, 0, false, rat, 0, 0);
                        img = r;
                    }
                    const int t = stripT + in.t;
                    const int x = transposed ? (right ? t - img.width + 1 : t) : in.s;
                    const int y = transposed ? in.s : (bottom ? t - img.height + 1 : t);
                    Draw(region, img, x, y, 2);
                    curS = in.s + (transposed ? img.height : img.width) - 1;
                }
                EncodeInt(e, iads, 0, true);
            }
            std::string s;
            Segment(s, 1, 0, {}, dictionary);
            Segment(s, 2, 48, {}, PageInfo(70, 45, 0));
            Segment(s, 3, 6, {1}, d + e.Finish());
            Segment(s, 4, 49, {}, "");
            Image page(70, 45);
            Draw(page, region, 6, 3, 0);
            Info info;
            std::string rows;
            CHECK(Run(s, info, rows) == Result::Ok && !info.damaged);
            CHECK(SamePage(rows, info, page));
        }

    // Two dictionaries, the second reusing the first's retained statistics (7.4.2.2 steps 3 and
    // 7) and re-exporting its symbols; a text region of one instance of each of the six symbols.
    {
        std::vector<Context> stats(65536, 0);
        std::vector<Image> first = {RandomImage(6, 8, 40), RandomImage(7, 8, 40)};
        std::vector<Image> second = {RandomImage(5, 9, 40), RandomImage(8, 9, 40), RandomImage(3, 10, 40),
                                     RandomImage(4, 10, 40)};
        const std::string a = SymbolDictionary(first, 0, stats, 1u << 9);
        const std::string b = SymbolDictionary(second, 0, stats, 1u << 8 | 1u << 9, 2);
        std::string d = RegionInfo(60, 12, 0, 0, 0);
        Put16(d, 1u << 4 /* TOPLEFT */);
        Put32(d, 6);
        MqEncoder e;
        IntContexts iadt, iafs, iads;
        iadt.Reset(), iafs.Reset(), iads.Reset();
        std::vector<Context> iaid(8, 0);
        EncodeInt(e, iadt, 0);
        EncodeInt(e, iadt, 0);
        EncodeInt(e, iafs, 1);
        Image page(60, 12);
        int x = 1;
        const Image* all[6] = {&first[0], &first[1], &second[0], &second[1], &second[2], &second[3]};
        for (uint32_t k = 0; k < 6; k++) {
            if (k > 0) EncodeInt(e, iads, 1);
            EncodeIaid(e, iaid.data(), 3, k);
            Draw(page, *all[k], x, 0, 0);
            x += all[k]->width;  // CURS = x + width - 1, plus IDS 1
        }
        EncodeInt(e, iads, 0, true);
        std::string s;
        Segment(s, 0, 0, {}, a);
        Segment(s, 1, 0, {0}, b);
        Segment(s, 2, 48, {}, PageInfo(60, 12, 0));
        Segment(s, 3, 7, {1}, d + e.Finish());
        Segment(s, 4, 49, {}, "");
        Info info;
        std::string rows;
        CHECK(Run(s, info, rows) == Result::Ok && !info.damaged && SamePage(rows, info, page));
        // The second dictionary without the retained statistics decodes other symbols.
        std::string t;
        Segment(t, 0, 0, {}, a);
        std::string b2 = b;
        b2[0] = static_cast<char>(uint8_t(b2[0]) & ~1u);  // "bitmap coding context used" off
        Segment(t, 1, 0, {0}, b2);
        Segment(t, 2, 48, {}, PageInfo(60, 12, 0));
        Segment(t, 3, 7, {1}, d + e.Finish());
        const Result fresh = Run(t, info, rows);
        CHECK(fresh != Result::Ok || !SamePage(rows, info, page));
    }
}

// `value` by the codes of `table`, or its OOB.
void PutCode(BitWriter& out, const HuffTable& table, int64_t value, bool oob = false) {
    for (int length = 1; length <= table.maxLength; length++) {
        for (uint32_t i = 0; i < table.count[length]; i++) {
            const HuffLine& line = table.lines[table.offset[length] + i];
            const int64_t offset = line.kind == kLineLower ? line.low - value : value - line.low;
            if ((line.kind == kLineOob) != oob) continue;
            if (!oob && (offset < 0 || offset >= int64_t(1) << line.rangeLength)) continue;
            out.Bits(table.firstCode[length] + i, length);
            if (!oob) out.Bits(uint64_t(offset), line.rangeLength);
            return;
        }
    }
    CHECK(false);
}

void PutBytes(BitWriter& out, const std::string& bytes) {
    out.Align();
    for (const char byte : bytes) out.Bits(static_cast<uint8_t>(byte), 8);
}

// A page with a text region by Huffman codes: `variant` chooses its standard tables, strips, corner, way, operator, and
// five symbols or 200 of which four are used; `own` has a bit for each table of its own, `refined` symbols refined.
std::string HuffmanText(int variant, bool refined, uint32_t own) {
    const int fs = variant % 2, ds = variant % 3, dt = variant / 3 % 3, delta = variant / 2 % 2;
    const int strips = variant / 2 % 4;
    const int templ = variant / 3 % 2, count = variant % 5 == 4 ? 200 : 5;
    std::vector<Image> symbols;
    for (int i = 0; i < count; i++) symbols.push_back(RandomImage(4 + i % 7, 8, 45));
    std::vector<Context> statistics(65536, 0);
    std::string s;
    Segment(s, 1, 0, {}, SymbolDictionary(symbols, 0, statistics));

    // The tables of S, its steps, T, the four of a refinement and its size.
    const HuffTable* tables[8] = {&StandardTable(6 + fs),     &StandardTable(8 + ds),     &StandardTable(11 + dt),
                                  &StandardTable(14 + delta), &StandardTable(14 + delta), &StandardTable(14 + delta),
                                  &StandardTable(14 + delta), &StandardTable(1)};
    uint32_t choice = uint32_t(fs | ds << 2 | dt << 4 | delta * 0x55 << 6);
    std::vector<uint32_t> references = {1};
    OwnHuffTable ownTables[8];
    rgui::pdf::PageWork work;
    Budget budget{work};
    for (int k = 0; k < 8; k++) {
        if (!(own >> k & 1)) continue;
        // Four lines of 32 values, for the sizes of 256, each table from another number on.
        const int range = k == 7 ? 8 : 5, low = k == 7 ? 0 : -64 - 8 * k;
        BitWriter lines;
        for (int i = 0; i < 4; i++) lines.Bits(3, 4), lines.Bits(uint32_t(range), 4);
        lines.Bits(3, 4), lines.Bits(3, 4), lines.Bits(2, 4);
        std::string d(1, static_cast<char>(1 | 3 << 1 | 3 << 4));
        Put32(d, uint32_t(low)), Put32(d, uint32_t(low + (4 << range)));
        d += lines.Bytes();
        CHECK(ParseTableSegment(reinterpret_cast<const uint8_t*>(d.data()), d.size(), ownTables[k], budget) ==
              Status::Ok);
        Segment(s, uint32_t(2 + k), 53, {}, d);
        references.push_back(uint32_t(2 + k));
        tables[k] = &ownTables[k];
        choice |= (k == 7 ? 1u : 3u) << (2 * k);
    }

    std::string d = RegionInfo(110, 90, 5, 4, 0);
    const uint32_t gaps = uint32_t(variant % 7 - 3) & 31;
    Put16(d, 1u | (refined ? 2u : 0u) | uint32_t(strips) << 2 | uint32_t(variant % 4) << 4 |
                 uint32_t(variant / 5 % 2) << 6 | uint32_t(refined ? 0 : variant / 3 % 4) << 7 |
                 uint32_t(refined ? 0 : variant / 11 % 2) << 9 | gaps << 10 | uint32_t(templ) << 15);
    Put16(d, choice);
    if (refined && templ == 0) d.append(4, '\xFF');
    const int instances = refined ? 3 : 24;
    Put32(d, uint32_t(instances));

    // The lengths of the symbols' codes: all 3, or of four symbols 2 with runs of none between them.
    BitWriter out;
    std::vector<int> used = {0, 1, 2, 3, 4};
    for (int i = 0; i < 35; i++) out.Bits(count == 5 ? i == 3 : i == 0 || i == 2 || i >= 33 ? 2 : 0, 4);
    if (count == 5) {
        out.Code("00000");
    } else {
        used = {0, 139, 140, 149};
        out.Code("01 11"), out.Bits(138 - 11, 7), out.Code("01 01 10"), out.Bits(8 - 3, 3);
        out.Code("01 11"), out.Bits(50 - 11, 7);
    }
    out.Align();
    std::vector<Context> refinement(8192, 0);
    PutCode(out, *tables[2], 1);
    for (int done = 0; done < instances;) {
        PutCode(out, *tables[2], 1 + int(Random() % 3));
        PutCode(out, *tables[0], int(Random() % 12));
        for (int left = std::min(instances - done, 1 + int(Random() % 7)); left > 0; left--, done++) {
            out.Bits(Random(), strips);
            const size_t which = Random() % used.size();
            out.Bits(which, count == 5 ? 3 : 2);
            if (refined && Random() % 4 != 0) {
                int by[4];
                out.Bit(1);
                for (int i = 0; i < 4; i++) PutCode(out, *tables[3 + i], by[i] = int(Random() % 5) - 2);
                const Image& from = symbols[size_t(used[which])];
                const Image to = RandomImage(from.width + by[0], from.height + by[1], 40);
                const int at[4] = {-1, -1, -1, -1};
                const auto half = [](int v) { return v >= 0 ? v / 2 : -((1 - v) / 2); };
                MqEncoder e;
                EncodeRefinement(e, refinement, to, from, templ, false, at, half(by[0]) + by[2], half(by[1]) + by[3]);
                const std::string data = e.Finish();
                PutCode(out, *tables[7], int64_t(data.size()));
                PutBytes(out, data);
            } else if (refined) {
                out.Bit(0);
            }
            PutCode(out, *tables[1], int(Random() % 12) - 2, left == 1);
        }
    }
    Segment(s, 12, 48, {}, PageInfo(120, 100, 0));
    Segment(s, 13, 6, references, d + out.Bytes());
    return s;
}

// The pictures are those of PDFium 156 for each stream without refinement, and for those with it of poppler 24.02 or
// PDFium wherever these read them.
RGUI_TEST("jbig2.text_huffman") {
    const auto hashOf = [](bool refined, uint32_t own) {
        g_seed = 4711;
        uint64_t hash = 14695981039346656037ull;
        for (int variant = 0; variant < 40; variant++) {
            Info info;
            std::string rows;
            CHECK(Run(HuffmanText(variant, refined, own), info, rows) == Result::Ok && !info.damaged);
            for (const char byte : rows) hash = (hash ^ static_cast<uint8_t>(byte)) * 1099511628211ull;
        }
        return hash;
    };
    CHECK_EQ(hashOf(false, 0), uint64_t(6606536227948234652ull));
    CHECK_EQ(hashOf(false, 0xFF), uint64_t(6606536227948234652ull));
    CHECK_EQ(hashOf(true, 0), uint64_t(11070115774622144904ull));
    CHECK_EQ(hashOf(true, 0xFF), uint64_t(11070115774622144904ull));
    // One alone, so that each is chosen by its own bits.
    for (int k = 0; k < 8; k++) CHECK_EQ(hashOf(true, 1u << k), uint64_t(11070115774622144904ull));
}

// A symbol dictionary (arithmetic) of one refined symbol for each of the `from` it is given, with refinement
// template 1.
std::string RefinedDictionary(const std::vector<Image>& from, const std::vector<Image>& to, std::vector<Context>& gr,
                              uint32_t flags) {
    std::string d;
    Put16(d, flags | 1u << 1 | 1u << 12);
    d.append(8, '\1');
    Put32(d, uint32_t(to.size())), Put32(d, uint32_t(to.size()));
    int length = 0;
    while (size_t(1) << length < from.size() + to.size()) length++;
    MqEncoder e;
    IntContexts height, width, instances, dx, dy, exported;
    for (IntContexts* c : {&height, &width, &instances, &dx, &dy, &exported}) c->Reset();
    std::vector<Context> ids(size_t(1) << length, 0);
    const int at[4] = {-1, -1, -1, -1};
    EncodeInt(e, height, to[0].height);
    for (size_t i = 0; i < to.size(); i++) {
        EncodeInt(e, width, to[i].width - (i > 0 ? to[i - 1].width : 0));
        EncodeInt(e, instances, 1);
        EncodeIaid(e, ids.data(), length, uint32_t(i));
        EncodeInt(e, dx, 0), EncodeInt(e, dy, 0);
        EncodeRefinement(e, gr, to[i], from[i], 1, false, at, 0, 0);
    }
    EncodeInt(e, width, 0, true);
    EncodeInt(e, exported, int64_t(from.size())), EncodeInt(e, exported, int64_t(to.size()));
    return d + e.Finish();
}

// Symbols cut out of one bitmap, whose neighbours, and what fills its rows up, are no part of them; and symbols refined
// from those with the statistics that the first refinement left.
RGUI_TEST("jbig2.refined_symbols") {
    const std::vector<Image> cut = {RandomImage(5, 8, 60), RandomImage(6, 8, 60)};
    std::vector<std::vector<Image>> refined(2);
    for (std::vector<Image>& to : refined) {
        for (const Image& from : cut) {
            to.push_back(Image(from.width + 2, 8));
            for (int y = 0; y < 8; y++) {
                for (int x = 0; x < from.width; x++) {
                    to.back().Set(x, y, from.Get(x, y) ^ (Random() % 9 == 0 ? 1u : 0u));
                }
            }
        }
    }
    BitWriter out;
    PutCode(out, StandardTable(4), 8);
    PutCode(out, StandardTable(2), 5), PutCode(out, StandardTable(2), 1), PutCode(out, StandardTable(2), 0, true);
    PutCode(out, StandardTable(1), 0);
    out.Align();
    for (int y = 0; y < 8; y++) {
        for (const Image& symbol : cut) {
            for (int x = 0; x < symbol.width; x++) out.Bit(symbol.Get(x, y));
        }
        out.Bits(31, 5);
    }
    PutCode(out, StandardTable(1), 0), PutCode(out, StandardTable(1), 2);
    std::string dictionary;
    Put16(dictionary, 1), Put32(dictionary, 2), Put32(dictionary, 2);
    std::vector<Context> statistics(8192, 0);
    std::string s;
    Segment(s, 0, 0, {}, dictionary + out.Bytes());
    Segment(s, 1, 0, {0}, RefinedDictionary(cut, refined[0], statistics, 1u << 9));
    // The second refers to the first for its statistics alone; its symbols come from the cut ones first.
    std::vector<Image> inputs = cut;
    inputs.insert(inputs.end(), refined[0].begin(), refined[0].end());
    std::string second = RefinedDictionary(inputs, refined[1], statistics, 1u << 8);
    Segment(s, 2, 0, {0, 1}, second);
    Segment(s, 3, 48, {}, PageInfo(60, 8, 0));
    Image page(60, 8);
    int left = 0;
    for (uint32_t which = 0; which < 3; which++) {
        const std::vector<Image>& symbols = which == 0 ? cut : refined[which - 1];
        std::string d = RegionInfo(60, 8, 0, 0, 0);
        Put16(d, 1u << 4), Put32(d, 2);
        MqEncoder e;
        IntContexts dt, fs, ds;
        dt.Reset(), fs.Reset(), ds.Reset();
        std::vector<Context> ids(2, 0);
        EncodeInt(e, dt, 0), EncodeInt(e, dt, 0), EncodeInt(e, fs, left);
        for (uint32_t i = 0; i < 2; i++) {
            if (i > 0) EncodeInt(e, ds, 1);
            EncodeIaid(e, ids.data(), 1, i);
            Draw(page, symbols[i], left, 0, 0);
            left += symbols[i].width;
        }
        EncodeInt(e, ds, 0, true);
        Segment(s, 4 + which, 6, {which}, d + e.Finish());
    }
    Info info;
    std::string rows;
    CHECK(Run(s, info, rows) == Result::Ok && !info.damaged && SamePage(rows, info, page));
}

// The tables a dictionary by Huffman codes may choose: of heights, of widths and of the size of the bitmap that its
// symbols are cut from. One that breaks is none.
RGUI_TEST("jbig2.dictionary_tables") {
    const Image symbol = RandomImage(11, 80, 50);
    BitWriter lines;
    for (int i = 0; i < 4; i++) lines.Bits(3, 4), lines.Bits(5, 4);
    lines.Bits(3, 4), lines.Bits(3, 4), lines.Bits(2, 4);
    std::string own(1, static_cast<char>(1 | 3 << 1 | 3 << 4));
    Put32(own, uint32_t(-32)), Put32(own, 96);
    own += lines.Bytes();
    OwnHuffTable table;
    rgui::pdf::PageWork work;
    Budget budget{work};
    CHECK(ParseTableSegment(reinterpret_cast<const uint8_t*>(own.data()), own.size(), table, budget) == Status::Ok);
    for (uint32_t choice = 0; choice < 19; choice++) {
        const uint32_t height = choice % 3, width = choice / 3 % 3, size = choice / 9;
        const HuffTable& heights = height == 2 ? table : StandardTable(4 + int(height));
        const HuffTable& widths = width == 2 ? table : StandardTable(2 + int(width));
        const HuffTable& sizes = size != 0 ? table : StandardTable(1);
        BitWriter out;
        PutCode(out, heights, 80);
        PutCode(out, widths, 11), PutCode(out, widths, 0, true), PutCode(out, sizes, 0);
        PutBytes(out, PackBits(symbol));
        PutCode(out, StandardTable(1), 0), PutCode(out, StandardTable(1), 1);
        std::string dictionary;
        Put16(dictionary, 1u | (height == 2 ? 3u : height) << 2 | (width == 2 ? 3u : width) << 4 | (size != 0) << 6);
        Put32(dictionary, 1), Put32(dictionary, 1);
        std::string s, broken = own;
        broken[9] = '\x15';  // a first line of one bit: more codes than there is room for
        const bool breaks = choice == 18;
        Segment(s, 0, 53, {}, breaks ? broken : own);
        Segment(s, 1, 0, {0, 0, 0}, dictionary + out.Bytes());
        Segment(s, 2, 48, {}, PageInfo(11, 80, 0));
        std::string d = RegionInfo(11, 80, 0, 0, 0);
        Put16(d, 1u << 4), Put32(d, 1);
        MqEncoder e;
        IntContexts dt, fs, ds;
        dt.Reset(), fs.Reset(), ds.Reset();
        EncodeInt(e, dt, 0), EncodeInt(e, dt, 0), EncodeInt(e, fs, 0), EncodeInt(e, ds, 0, true);
        Segment(s, 3, 6, {1}, d + e.Finish());
        Info info;
        std::string rows;
        const Result result = Run(s, info, rows);
        CHECK(breaks ? result == Result::Corrupt
                     : result == Result::Ok && !info.damaged && SamePage(rows, info, symbol));
    }
}

// How a segment names others by its own number, and which of two of one number counts.
RGUI_TEST("jbig2.numbers") {
    const int at[8] = {3, -1, -3, -1, 2, -2, -2, -2};
    const int rat[4] = {-1, -1, -1, -1};
    const Image other = RandomImage(20, 10, 40), first = RandomImage(20, 10, 40), second = RandomImage(20, 10, 40);
    for (const uint32_t number : {256u, 257u, 65536u, 65537u}) {
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(20, 10, 0));
        Segment(s, number - 1, 36, {}, GenericData(other, 0, 0, 0, 0, false, at));
        Segment(s, number - 1, 36, {}, GenericData(first, 0, 0, 0, 0, false, at));
        MqEncoder e;
        std::vector<Context> cx(8192, 0);
        EncodeRefinement(e, cx, second, first, 1, false, rat, 0, 0);
        Segment(s, number, 42, {number - 1}, RegionInfo(20, 10, 0, 0, 0) + '\1' + e.Finish());
        Info info;
        std::string rows;
        CHECK(Run(s, info, rows) == Result::Ok && !info.damaged && SamePage(rows, info, second));
    }
}

RGUI_TEST("jbig2.halftone") {
    // A pattern dictionary of 6 patterns 3 x 2 (template 0, A1 = (-HDPW, 0)), and a halftone
    // region (template 2, HENABLESKIP, XOR) on a rotated grid, some cells outside the region.
    const int width = 3;
    const int height = 2;
    const int count = 6;
    Image collective(width * count, height);
    for (int i = 0; i < count; i++)
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++) collective.Set(i * width + x, y, (y * width + x) < i ? 1u : 0u);
    std::string pd;
    pd += static_cast<char>(0);
    pd += static_cast<char>(width);
    pd += static_cast<char>(height);
    Put32(pd, count - 1);
    {
        MqEncoder e;
        std::vector<Context> cx(65536, 0);
        const int at[8] = {-width, 0, -3, -1, 2, -2, -2, -2};
        EncodeGeneric(e, cx, collective, 0, false, at);
        pd += e.Finish();
    }
    const uint32_t gw = 9;
    const uint32_t gh = 7;
    const int64_t hgx = -300;
    const int64_t hgy = 200;
    const int64_t hrx = 700;
    const int64_t hry = 150;
    const int rw = 30;
    const int rh = 26;
    Image values(static_cast<int>(gw), static_cast<int>(gh));
    Image skip(static_cast<int>(gw), static_cast<int>(gh));
    std::vector<std::pair<Image, std::pair<int64_t, int64_t>>> drawn;
    const auto floor8 = [](int64_t v) { return v >= 0 ? v / 256 : -((-v + 255) / 256); };
    for (uint32_t m = 0; m < gh; m++)
        for (uint32_t n = 0; n < gw; n++) {
            const int64_t x = floor8(hgx + int64_t(m) * hry + int64_t(n) * hrx);
            const int64_t y = floor8(hgy + int64_t(m) * hrx - int64_t(n) * hry);
            const uint32_t v = Random() % 8;  // 6 and 7 have no pattern: they take the last
            values.Set(int(n), int(m), v);
            if (x + width <= 0 || x >= rw || y + height <= 0 || y >= rh) {
                skip.Set(int(n), int(m), 1);
                continue;
            }
            const int shown = std::min(static_cast<int>(v), count - 1);
            Image pattern(width, height);
            for (int j = 0; j < height; j++)
                for (int i = 0; i < width; i++) pattern.Set(i, j, collective.Get(shown * width + i, j));
            drawn.push_back({pattern, {x, y}});
        }
    CHECK(skip.Get(8, 0) == 1);  // the grid leaves the region
    std::string hd = RegionInfo(rw, rh, 2, 1, 0);
    hd += static_cast<char>(2 << 1 | 8 | 2 << 4);  // template 2, skip, XOR, default 0
    Put32(hd, gw), Put32(hd, gh), Put32(hd, uint32_t(hgx)), Put32(hd, uint32_t(hgy));
    Put16(hd, uint32_t(hrx)), Put16(hd, uint32_t(hry));
    {
        // Gray-coded planes, most significant first, skipped cells 0.
        MqEncoder e;
        std::vector<Context> cx(65536, 0);
        const int at[8] = {2, -1, -3, -1, 2, -2, -2, -2};
        for (int j = 2; j >= 0; j--) {
            Image plane(static_cast<int>(gw), static_cast<int>(gh));
            for (uint32_t m = 0; m < gh; m++)
                for (uint32_t n = 0; n < gw; n++) {
                    const uint32_t v = values.Get(n, m);
                    plane.Set(int(n), int(m), skip.Get(n, m) ? 0u : (((v >> j) ^ (v >> (j + 1))) & 1u));
                }
            EncodeGeneric(e, cx, plane, 2, false, at, &skip);
        }
        hd += e.Finish();
    }
    // Every operator, on a region of either colour.
    for (uint32_t kind = 0; kind < 10; kind++) {
        const uint32_t op = kind % 5, ground = kind / 5;
        hd[17] = static_cast<char>(2 << 1 | 8 | op << 4 | ground << 7);
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(40, 30, 0));
        Segment(s, 1, 16, {}, pd);
        Segment(s, 2, 22, {1}, hd);
        Segment(s, 3, 49, {}, "");
        Image region(rw, rh, static_cast<uint8_t>(ground)), page(40, 30);
        for (const auto& [pattern, place] : drawn) Draw(region, pattern, place.first, place.second, op);
        Draw(page, region, 2, 1, 0);
        Info info;
        std::string rows;
        CHECK(Run(s, info, rows) == Result::Ok && !info.damaged);
        CHECK(SamePage(rows, info, page));
    }
}

RGUI_TEST("jbig2.limits") {
    Info info;
    std::string rows;
    const int at[8] = {3, -1, -3, -1, 2, -2, -2, -2};
    // No page information: corrupt; empty input too.
    CHECK(Run("", info, rows) == Result::Corrupt && rows.empty());
    {
        std::string s;
        Segment(s, 0, 49, {}, "");
        CHECK(Run(s, info, rows) == Result::Corrupt);
    }
    // A page above the pixel limit; a region above it after the page.
    {
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(100000, 100000, 0));
        CHECK(Run(s, info, rows) == Result::TooLarge && rows.empty());
        std::string t;
        Segment(t, 0, 48, {}, PageInfo(10, 10, 0));
        std::string d = RegionInfo(0xFFFFFFFFu, 0xFFFFFFFFu, 0, 0, 0);
        d += '\0';
        d.append(8, '\0');
        Segment(t, 1, 39, {}, d);
        CHECK(Run(t, info, rows) == Result::TooLarge);
        // A page of unknown height grown past the limit by an end of stripe row.
        std::string u;
        Segment(u, 0, 48, {}, PageInfo(4096, 0xFFFFFFFFu, 0, 0x8000 | 1));
        std::string row;
        Put32(row, 0x7FFFFFFF);
        Segment(u, 1, 50, {}, row);
        CHECK(Run(u, info, rows) == Result::TooLarge);
    }
    // Truncated data: the page as far as it was decoded, marked damaged; a header cut short ends
    // the stream with what came before.
    {
        const Image img = RandomImage(40, 30, 30);
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(40, 30, 0));
        Segment(s, 1, 39, {}, GenericData(img, 0, 0, 0, 0, false, at));
        CHECK(Run(s.substr(0, s.size() - 20), info, rows) == Result::Ok && info.damaged);
        CHECK(info.width == 40 && info.height == 30 && rows.size() == 5 * 30);
        std::string t = s;
        t += std::string("\0\0\0\2\x31", 5);
        CHECK(Run(t, info, rows) == Result::Ok);
    }
    // Reference and count limits: a segment referring to 2^17 segments; a missing segment; a
    // dictionary of 2^21 symbols; an unknown length on another type; a second page ends the first.
    {
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(8, 8, 0));
        Put32(s, 1);
        s += static_cast<char>(6);
        Put32(s, 0xE0000000u | (1u << 17));
        s.append(64, '\0');
        CHECK(Run(s, info, rows) == Result::TooLarge);
        std::string t;
        Segment(t, 0, 48, {}, PageInfo(8, 8, 0));
        std::string d = RegionInfo(8, 8, 0, 0, 0);
        d += std::string("\0\0\0\0\0\0\0\0\0", 9);
        Segment(t, 1, 6, {7}, d);
        CHECK(Run(t, info, rows) == Result::Ok && info.damaged);
        std::string u;
        std::string sd;
        Put16(sd, 0);
        sd.append(8, '\0');
        Put32(sd, 1u << 21), Put32(sd, 1u << 21);
        Segment(u, 0, 0, {}, sd);
        CHECK(Run(u, info, rows) == Result::TooLarge);
        std::string v;
        Segment(v, 0, 48, {}, PageInfo(8, 8, 0));
        Segment(v, 1, 0, {}, sd, 0xFFFFFFFFu);
        CHECK(Run(v, info, rows) == Result::Ok && info.damaged);
        std::string w;
        Segment(w, 0, 48, {}, PageInfo(8, 8, 0));
        Segment(w, 1, 48, {}, PageInfo(100000, 100000, 0));
        CHECK(Run(w, info, rows) == Result::Ok && info.width == 8);
    }
    // Budgets: a text region of 2^32 - 1 instances with no data, a halftone grid of 2^31 cells,
    // a generic region of maxPixels pixels: each ends quickly with TooLarge.
    {
        const auto start = std::chrono::steady_clock::now();
        std::string s;
        std::vector<Context> gb(65536, 0);
        Segment(s, 0, 0, {}, SymbolDictionary({RandomImage(1, 1, 50)}, 0, gb));
        Segment(s, 1, 48, {}, PageInfo(64, 64, 0));
        std::string d = RegionInfo(64, 64, 0, 0, 0);
        Put16(d, 0);
        Put32(d, 0xFFFFFFFFu);
        Segment(s, 2, 6, {0}, d);
        const Result many = Run(s, info, rows, "", uint64_t(1) << 22);
        CHECK(many == Result::TooLarge || (many == Result::Ok && info.damaged));
        std::string t;
        Segment(t, 0, 48, {}, PageInfo(64, 64, 0));
        std::string pd;
        pd += static_cast<char>(0);
        pd += static_cast<char>(1);
        pd += static_cast<char>(1);
        Put32(pd, 1);
        Segment(t, 1, 16, {}, pd);
        std::string hd = RegionInfo(64, 64, 0, 0, 0);
        hd += '\0';
        Put32(hd, 1u << 16), Put32(hd, 1u << 15), Put32(hd, 0), Put32(hd, 0), Put16(hd, 256), Put16(hd, 0);
        Segment(t, 2, 22, {1}, hd);
        CHECK(Run(t, info, rows, "", uint64_t(1) << 23) == Result::TooLarge);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        CHECK(seconds < 20.0);
    }
    // Empty bitmaps that claim 2^32 - 1 rows (fuzz finding: a symbol 0 wide copied row by row) and
    // an empty halftone grid 2^32 - 1 cells high: nothing to do, done at once.
    {
        const auto start = std::chrono::steady_clock::now();
        std::string d;
        Put16(d, 0);
        d.append(8, '\0');
        for (int i = 0; i < 8; i++) d[size_t(2 + i)] = static_cast<char>(at[i]);
        Put32(d, 1), Put32(d, 1);
        MqEncoder e;
        IntContexts iadh, iadw, iaex;
        iadh.Reset(), iadw.Reset(), iaex.Reset();
        EncodeInt(e, iadh, 0xFFFFFFFFll);
        EncodeInt(e, iadw, 0);
        EncodeInt(e, iadw, 0, true);
        EncodeInt(e, iaex, 0);
        EncodeInt(e, iaex, 1);
        std::string s;
        Segment(s, 0, 0, {}, d + e.Finish());
        Segment(s, 1, 48, {}, PageInfo(16, 16, 0));
        std::string pd;
        pd += static_cast<char>(0);
        pd += static_cast<char>(2);
        pd += static_cast<char>(2);
        Put32(pd, 0);
        Segment(s, 2, 16, {}, pd);
        std::string hd = RegionInfo(16, 16, 0, 0, 0);
        hd += '\0';
        Put32(hd, 0), Put32(hd, 0xFFFFFFFFu), Put32(hd, 0), Put32(hd, 0), Put16(hd, 512), Put16(hd, 0);
        Segment(s, 3, 22, {2}, hd);
        Segment(s, 4, 49, {}, "");
        CHECK(Run(s, info, rows) == Result::Ok && !info.damaged && info.width == 16);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        CHECK(seconds < 5.0);
    }
}

// Small files that ask for much: what they cost is paid, and what they hold is bounded.
RGUI_TEST("jbig2.hostile") {
    const auto paid = [](const std::string& segments, Status& status) {
        std::string s;
        Segment(s, 0, 48, {}, PageInfo(8, 8, 0));
        s += segments;
        rgui::pdf::PageWork work;
        work.decode = uint64_t(1) << 30;
        Bitmap page;
        bool damaged = false;
        status = DecodePage(reinterpret_cast<const uint8_t*>(s.data()), s.size(), nullptr, work, page, damaged);
        return (uint64_t(1) << 30) - work.decode;
    };
    Status status;
    // Runs of no symbol among the export flags, which go on behind the end of the data.
    std::string d;
    Put16(d, 1u << 10);
    d += std::string("\x03\xFF", 2);
    Put32(d, 1), Put32(d, 1);
    MqEncoder e;
    IntContexts height, width, exported;
    height.Reset(), width.Reset(), exported.Reset();
    EncodeInt(e, height, 1), EncodeInt(e, width, 0), EncodeInt(e, width, 0, true);
    for (int i = 0; i < 100000; i++) EncodeInt(e, exported, 0);
    std::string s;
    Segment(s, 1, 0, {}, d + e.Finish());
    const uint64_t cost = paid(s, status);
    CHECK(cost > 100000 * 50 && cost < uint64_t(1) << 27 && status == Status::Ok);
    // A code table of a line for two bits, for ever.
    std::string table(1, '\0');
    Put32(table, 0), Put32(table, 0x7FFFFFFF);
    table += '\x80';
    table.append(1u << 20, '\0');
    s.clear();
    Segment(s, 1, 53, {}, table);
    CHECK(paid(s, status) > kMaxTableLines && status == Status::TooLarge);
    // A bitmap one pixel wide has a byte a row.
    d = RegionInfo(1, 1u << 26, 0, 0, 0);
    Put16(d, 0), Put32(d, 0);
    s.clear();
    Segment(s, 1, 6, {}, d + std::string(8, '\0'));
    paid(s, status);
    CHECK(status == Status::TooLarge);
}

// Where rows above are blank or black the decoder takes pixels together: the page must be the one of the encoder, which
// goes pixel by pixel, wherever other pixels break the run.
RGUI_TEST("jbig2.runs") {
    const int nominal[4][8] = {{3, -1, -3, -1, 2, -2, -2, -2}, {3, -1}, {2, -1}, {2, -1}};
    for (int templ = 0; templ < 4; templ++) {
        for (const int width : {8, 61, 64, 200, 1000}) {
            for (const uint8_t ground : {uint8_t(0), uint8_t(1)}) {
                Image img(width, 60, ground);
                for (int y = 0; y < img.height; y++) {
                    // Rows of one other pixel, of a few, of a block, and many of none.
                    const uint32_t kind = Random() % 6;
                    const int count = kind == 0 ? 1 : kind == 1 ? 5 : 0;
                    for (int i = 0; i < count; i++) img.Set(static_cast<int>(Random()) % width, y, ground ^ 1u);
                    if (kind == 2) {
                        const int from = static_cast<int>(Random()) % width;
                        for (int x = from; x < std::min(width, from + 40); x++) img.Set(x, y, ground ^ 1u);
                    }
                }
                std::string s;
                Segment(s, 0, 48, {}, PageInfo(static_cast<uint32_t>(width), 60, 0));
                Segment(s, 1, 39, {}, GenericData(img, 0, 0, 0, templ, templ == 2, nominal[templ]));
                Info info;
                std::string rows;
                CHECK(Run(s, info, rows) == Result::Ok && !info.damaged);
                CHECK(SamePage(rows, info, img));
            }
        }
    }
}

RGUI_TEST("jbig2.images") {
    // Two images of a file that refer to one stream of globals, which is decoded once.
    const std::string file = Hex(kAnnexH);
    const std::string globals = file.substr(0x0D, 0x30 - 0x0D);
    const std::string dict =
        " /Subtype /Image /Width 64 /Height 56 /ColorSpace /DeviceGray /BitsPerComponent 1 /Filter /JBIG2Decode "
        "/DecodeParms << /JBIG2Globals 7 0 R >>";
    const auto pdf = rgui::pdf::PdfFile::Parse(
        rgui::pdftest::PagePdf("", "<< >>", 100, 100,
                               {rgui::pdftest::Stream(file.substr(0x30, 0x190 - 0x30), dict),
                                rgui::pdftest::Stream(file.substr(0x190, 0x2AA - 0x190), dict),
                                rgui::pdftest::Stream(rgui::pdftest::Compress(globals), " /Filter /FlateDecode")}),
        nullptr);
    const std::string expected = Hex(kAnnexHPage);
    rgui::pdf::ImageCache cache;
    uint64_t paid[2] = {};
    for (size_t i = 0; i < 2; i++) {
        rgui::pdf::PageWork work;
        std::string reason;
        const auto image = cache.Load(*pdf, {&pdf->Object(static_cast<int>(5 + i)), nullptr, {}, false}, &reason, 0,
                                      work);
        CHECK(image != nullptr && reason.empty());
        if (!image) return;
        bool same = true;
        for (size_t p = 0; p < image->pixels.size(); p++) {
            same = same && (image->pixels[p] == 0xFF000000u) ==
                               ((static_cast<uint8_t>(expected[p / 8]) >> (7 - p % 8) & 1) != 0);
        }
        CHECK(same);
        paid[i] = rgui::pdf::PageWork::kUnlimited - work.decode;
    }
    CHECK(paid[1] < paid[0]);
    // An image of more rows than the page lacks them.
    const auto taller = rgui::pdf::PdfFile::Parse(
        rgui::pdftest::PagePdf(
            "", "<< >>", 100, 100,
            {rgui::pdftest::Stream(file.substr(0x190, 0x2AA - 0x190),
                                   " /Subtype /Image /Width 64 /Height 60 /ColorSpace /DeviceGray /BitsPerComponent 1 "
                                   "/Filter /JBIG2Decode /DecodeParms << /JBIG2Globals 6 0 R >>"),
             rgui::pdftest::Stream(globals)}),
        nullptr);
    rgui::gfx::Image tall;
    std::string lacks;
    rgui::pdf::PageWork free;
    CHECK(rgui::pdf::DecodeImage(*taller, {&taller->Object(5), nullptr, {}, false}, tall, &lacks, 0, free));
    CHECK(lacks == "damaged" && tall.pixels.back() == 0xFFFFFFFFu);
    // A page of narrower rows than the image's: its bytes one behind another, blank where they end.
    std::string narrow;
    Segment(narrow, 0, 48, {}, PageInfo(40, 3, 4));
    const auto wider = rgui::pdf::PdfFile::Parse(
        rgui::pdftest::PagePdf("", "<< >>", 100, 100,
                               {rgui::pdftest::Stream(narrow, " /Subtype /Image /Width 64 /Height 2 /ColorSpace "
                                                              "/DeviceGray /BitsPerComponent 1 /Filter /JBIG2Decode")}),
        nullptr);
    rgui::gfx::Image wide;
    CHECK(rgui::pdf::DecodeImage(*wider, {&wider->Object(5), nullptr, {}, false}, wide, &lacks, 0, free));
    CHECK(lacks == "damaged" && wide.pixels.size() == 128 && wide.pixels[119] == 0xFF000000u &&
          wide.pixels[120] == 0xFFFFFFFFu && wide.pixels[127] == 0xFFFFFFFFu);
    // A page is none of what globals may have.
    CHECK(!rgui::pdf::ReadJbig2Globals(reinterpret_cast<const uint8_t*>(narrow.data()), narrow.size(), free));
    // What globals hold is counted, a region among them too.
    std::string held;
    const int nominal[8] = {3, -1, -3, -1, 2, -2, -2, -2};
    Segment(held, 0, 36, {}, GenericData(Image(2000, 1000), 0, 0, 0, 0, false, nominal));
    const auto kept = rgui::pdf::ReadJbig2Globals(reinterpret_cast<const uint8_t*>(held.data()), held.size(), free);
    CHECK(kept && BytesOf(*kept) > 2000 * 1000 / 8);
    // Without them the text of the page is missing.
    rgui::gfx::Image bare;
    std::string reason;
    rgui::pdf::PageWork work;
    const auto alone = rgui::pdf::PdfFile::Parse(
        rgui::pdftest::PagePdf(
            "", "<< >>", 100, 100,
            {rgui::pdftest::Stream(file.substr(0x30, 0x190 - 0x30), dict.substr(0, dict.find("/DecodeParms")))}),
        nullptr);
    CHECK(rgui::pdf::DecodeImage(*alone, {&alone->Object(5), nullptr, {}, false}, bare, &reason, 0, work));
    CHECK_EQ(reason, std::string("damaged"));
}
