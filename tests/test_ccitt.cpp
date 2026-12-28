// SPDX-License-Identifier: Apache-2.0
// The CCITT decoder: bit strings by hand, then pictures coded by an encoder of the tests' own in every mode the
// filter's parameters choose, every run length of both colours, damaged rows, stops, and images of a PDF.
#include "runner.h"

#include "ccitt_encoder.h"
#include "pdf_testing.h"

#include "pdf/ccitt.h"
#include "pdf/images.h"

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace rgui::ccitttest;
using rgui::pdf::CcittParams;

enum class Result : uint8_t { Ok, Corrupt };
struct Info {
    uint32_t rows = 0;
    size_t bytesUsed = 0;
};

// All rows, one after the other.
Result Run(const std::string& data, const CcittParams& params, std::string& out, Info& info,
           int maxRows = std::numeric_limits<int>::max()) {
    rgui::pdf::PageWork work;
    rgui::pdf::CcittReader reader(reinterpret_cast<const uint8_t*>(data.data()), data.size(), params, maxRows, work);
    out.clear();
    info = Info();
    std::vector<uint8_t> row(static_cast<size_t>(params.columns + 7) / 8);
    while (reader.Next()) {
        reader.Write(row.data());
        out.append(row.begin(), row.end());
        info.rows++;
    }
    info.bytesUsed = reader.BytesUsed();
    return reader.Damaged() ? Result::Corrupt : Result::Ok;
}

// The filter's output of `image`: packed rows, 0 black (or 1 with blackIs1), the bits after
// the last column white.
std::string Pack(const Image& image, bool blackIs1) {
    std::string out;
    for (const Row& row : image) {
        const size_t stride = (row.size() + 7) / 8;
        std::string bytes(stride, '\0');
        for (size_t x = 0; x < stride * 8; x++) {
            const bool black = x < row.size() && row[x] != 0;
            if (black == blackIs1) bytes[x / 8] = static_cast<char>(bytes[x / 8] | (0x80 >> (x % 8)));
        }
        out += bytes;
    }
    return out;
}

std::string Bits(const char* bits) {
    BitWriter out;
    out.Put(bits);
    return out.Bytes();
}

void CheckRoundTrip(const Image& image, const Mode& mode, bool blackIs1) {
    const std::string data = Encode(image, mode);
    CcittParams params;
    params.k = mode.k;
    params.endOfLine = mode.eol;
    params.byteAlign = mode.align != Align::None;
    params.columns = static_cast<int>(image[0].size());
    params.rows = static_cast<int>(image.size());
    params.endOfBlock = mode.terminator;
    params.blackIs1 = blackIs1;
    std::string out;
    Info info;
    const Result result = Run(data, params, out, info);
    CHECK(result == Result::Ok);
    CHECK(info.rows == image.size() && out == Pack(image, blackIs1));
    CHECK(info.bytesUsed <= data.size() && (!mode.terminator || info.bytesUsed == data.size()));
}

} // namespace

RGUI_TEST("ccitt.codes") {
    CcittParams params;
    std::string out;
    Info info;

    // One-dimensional, 8 columns: white 3 (1000), black 2 (11), white 3 (1000).
    params.k = 0;
    params.columns = 8;
    CHECK(Run(Bits("1000" "11" "1000"), params, out, info) == Result::Ok);
    CHECK(info.rows == 1 && out == std::string(1, '\xE7'));

    // Group 4, 10 columns, two rows: H with white 2 (0111) and black 3 (10), then V0 (b1 is the
    // white row's end, 10); then V0 three times (copying the changes at 2 and 5, then the end),
    // then EOFB.
    params.k = -1;
    params.columns = 10;
    CHECK(Run(Bits("001" "0111" "10" "1" "1" "1" "1" "000000000001" "000000000001"), params, out, info) ==
                      Result::Ok);
    CHECK(info.rows == 2 && out == std::string("\xC7\xFF\xC7\xFF", 4));

    // Long codes: black run 1728 + 63 (0000001100101 000001100111) after white 0, 1791 columns,
    // with /BlackIs1: all ones.
    params.k = 0;
    params.columns = 1791;
    params.blackIs1 = true;
    CHECK(Run(Bits("00110101" "0000001100101" "000001100111"), params, out, info) == Result::Ok);
    std::string expected(224, '\xFF');
    expected.back() = '\xFE';  // 1791 = 223 * 8 + 7: the last bit is white
    CHECK(info.rows == 1 && out == expected);
}

// Every run length 0-5200 of both colours, one-dimensional (each code of the tables, the extended
// make-up codes and repeated 2560 make-up codes).
RGUI_TEST("ccitt.runs") {
    constexpr uint32_t columns = 5300;
    Image image;
    for (uint32_t run = 0; run <= 5200; run += run < 200 ? 1 : 37) {
        Row row(columns, 0);
        for (uint32_t x = 0; x < run; x++) row[x] = 0;         // white run `run`
        for (uint32_t x = run; x < columns; x++) row[x] = 1;   // then black to the end
        image.push_back(row);
        Row other(columns, 1);
        for (uint32_t x = 0; x < 1; x++) other[x] = 0;         // white 1, black `run`, white rest
        for (uint32_t x = 1 + run; x < columns; x++) other[x] = 0;
        image.push_back(other);
    }
    Mode mode;
    mode.k = 0;
    const std::string data = Encode(image, mode);
    CcittParams params;
    params.columns = static_cast<int>(columns);
    std::string out;
    Info info;
    CHECK(Run(data, params, out, info) == Result::Ok);
    CHECK(info.rows == image.size() && out == Pack(image, false));
    // The longest there is.
    const Image widest = {Row(65535, 1)};
    params.columns = 65535;
    CHECK(Run(Encode(widest, mode), params, out, info) == Result::Ok && out == Pack(widest, false));
}

RGUI_TEST("ccitt.modes") {
    const uint32_t widths[] = {1, 7, 8, 13, 64, 200, 1728, 2600};
    for (uint32_t columns : widths) {
        const Image image = MakeImage(columns, columns < 64 ? 40 : 90);
        Mode mode;
        mode.k = -1;  // Group 4
        CheckRoundTrip(image, mode, false);
        mode.align = Align::Rows;
        CheckRoundTrip(image, mode, true);
        mode.align = Align::None;
        mode.terminator = false;
        CheckRoundTrip(image, mode, false);

        for (int32_t k : {0, 1, 2, 4}) {  // Group 3: one-dimensional and mixed
            Mode g3;
            g3.k = k;
            g3.eol = true;
            CheckRoundTrip(image, g3, false);
            g3.align = Align::FillThenEol;
            CheckRoundTrip(image, g3, true);
            g3.align = Align::EolAtByte;
            CheckRoundTrip(image, g3, false);
            g3.eol = false;
            g3.align = Align::None;
            g3.terminator = false;
            CheckRoundTrip(image, g3, false);
            g3.align = Align::Rows;
            CheckRoundTrip(image, g3, true);
        }
    }
}

RGUI_TEST("ccitt.stops") {
    const Image image = MakeImage(100, 30);
    Mode mode;
    mode.k = -1;
    const std::string data = Encode(image, mode);
    CcittParams params;
    params.k = -1;
    params.columns = 100;
    std::string out;
    Info info;

    // /Rows stops only without /EndOfBlock; maxRows always.
    params.rows = 10;
    params.endOfBlock = false;
    CHECK(Run(data, params, out, info) == Result::Ok && info.rows == 10);
    CHECK(out == Pack(Image(image.begin(), image.begin() + 10), false));
    params.endOfBlock = true;
    CHECK(Run(data, params, out, info) == Result::Ok && info.rows == 30);
    CHECK(Run(data, params, out, info, 12) == Result::Ok && info.rows == 12 &&
                      out == Pack(Image(image.begin(), image.begin() + 12), false) && info.bytesUsed < data.size());

    // EOFB before /Rows: the rows before it.
    params.rows = 50;
    CHECK(Run(data, params, out, info) == Result::Ok && info.rows == 30);

    // No terminator, data ending at a row boundary (zero fill after the last row): all rows, Ok.
    mode.terminator = false;
    std::string bare = Encode(image, mode);
    bare.push_back('\0');
    CHECK(Run(bare, params, out, info) == Result::Ok && info.rows == 30);

    // Data cut inside a row: Corrupt, the complete rows before it kept.
    // (Half of the data ends inside a row of this image.)
    const std::string cut = data.substr(0, data.size() / 2);
    CHECK(Run(cut, params, out, info) == Result::Corrupt);
    CHECK(info.rows > 0 && info.rows < 30 &&
                      out == Pack(Image(image.begin(), image.begin() + info.rows), false));
}

RGUI_TEST("ccitt.damaged") {
    // A row whose last code lacks its two last bits, which are 0 like what is read behind the data: damaged.
    {
        CcittParams params;
        params.columns = 15;
        params.rows = 1;
        params.endOfBlock = false;
        std::string out;
        Info info;
        const std::string whole = Bits("011101001110000100");
        CHECK(Run(whole, params, out, info) == Result::Ok && out == "\xD8\x01");
        CHECK(Run(whole.substr(0, 2), params, out, info) == Result::Corrupt);
    }
    // Group 3 one-dimensional with end-of-line patterns; row 3 gets a code that is no code
    // (0000000 followed by more zeros within the row is invalid until the next pattern).
    const uint32_t columns = 40;
    const Image image = MakeImage(columns, 8);
    BitWriter out;
    for (size_t y = 0; y < image.size(); y++) {
        out.Put(kEol);
        if (y == 3 || y == 4) {
            out.Put("1011" "000000001");  // white 4, then 8 zeros and a 1: not a black code
            continue;
        }
        Encode1D(out, image[y]);
    }
    for (int i = 0; i < 6; i++) out.Put(kEol);
    CcittParams params;
    params.k = 0;
    params.endOfLine = true;
    params.columns = static_cast<int>(columns);
    std::string decoded;
    Info info;

    // Not tolerated: the three rows before.
    CHECK(Run(out.Bytes(), params, decoded, info) == Result::Corrupt && info.rows == 3);
    CHECK(decoded == Pack(Image(image.begin(), image.begin() + 3), false));

    // Two tolerated: row 3 repeats row 2, row 4 (after a damaged row) is white.
    params.damagedRowsBeforeError = 2;
    CHECK(Run(out.Bytes(), params, decoded, info) == Result::Ok && info.rows == 8);
    Image expected = image;
    expected[3] = image[2];
    expected[4] = Row(columns, 0);
    CHECK(decoded == Pack(expected, false));

    // One tolerated: the second is the error.
    params.damagedRowsBeforeError = 1;
    CHECK(Run(out.Bytes(), params, decoded, info) == Result::Corrupt && info.rows == 4);

    // Without /EndOfLine the entry does not apply.
    params.damagedRowsBeforeError = 5;
    params.endOfLine = false;
    CHECK(Run(out.Bytes(), params, decoded, info) == Result::Corrupt && info.rows == 3);
}

RGUI_TEST("ccitt.limits") {
    const Image image = MakeImage(300, 20);
    Mode mode;
    mode.k = -1;
    const std::string data = Encode(image, mode);
    CcittParams params;
    params.k = -1;
    params.columns = 300;
    std::string out;
    Info info;

    // Uncompressed mode, two-dimensional (0000001 111) and one-dimensional (000000001111).
    params.columns = 16;
    CHECK(Run(Bits("1" "0000001111" "1"), params, out, info) == Result::Corrupt);
    params.k = 0;
    CHECK(Run(Bits("000000001111" "1"), params, out, info) == Result::Corrupt);

    // A run of more than any row is none, however many codes it has.
    BitWriter endless;
    for (int i = 0; i < 420; i++) endless.Put(kExtendedMakeup[12]);
    endless.Put(kWhiteTerminating[0]);
    CHECK(Run(endless.Bytes(), params, out, info) == Result::Corrupt);
    // Rows pay for their changes, and codes that give nothing for themselves.
    const auto cost = [](const std::string& bytes, int columns) {
        CcittParams sized;
        sized.k = -1;
        sized.columns = columns;
        rgui::pdf::PageWork work;
        rgui::pdf::CcittReader reader(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), sized, 10, work);
        while (reader.Next()) {}
        return rgui::pdf::PageWork::kUnlimited - work.decode;
    };
    Row stripes(1000, 0);
    for (size_t x = 0; x < stripes.size(); x += 2) stripes[x] = 1;
    CHECK(cost(Encode(Image(10, stripes), mode), 1000) > 10 * 1000 * 8);
    BitWriter nothing;
    for (int i = 0; i < 100000; i++) {
        nothing.Put("001");
        nothing.Put(kWhiteTerminating[0]);
        nothing.Put(kBlackTerminating[0]);
    }
    CHECK(cost(nothing.Bytes(), 1000) > 90000 * 8);

    // Garbage: every result is a status, the output whole rows.
    uint32_t seed = 7;
    for (int round = 0; round < 3000; round++) {
        std::string junk(1 + round % 61, '\0');
        for (char& c : junk) {
            seed = seed * 1664525u + 1013904223u;
            c = static_cast<char>(seed >> 24);
        }
        params.k = round % 3 - 1;
        params.columns = 1 + static_cast<int>(seed % 77);
        params.endOfLine = (round & 4) != 0;
        params.byteAlign = (round & 8) != 0;
        params.damagedRowsBeforeError = (round & 16) != 0 ? 3 : 0;
        Run(junk, params, out, info, 500);
        CHECK(info.rows <= 500);
        CHECK(info.bytesUsed <= junk.size());
    }
}

// Mixed /K > 0: a one-dimensional row may follow two-dimensional ones in any order the tag bits
// say; RTC is "EOL 1" six times.
RGUI_TEST("ccitt.tags") {
    const Image image = MakeImage(77, 12);
    BitWriter out;
    const bool oneD[12] = {true, false, false, true, true, false, true, false, false, false, true, false};
    for (size_t y = 0; y < image.size(); y++) {
        out.Put(kEol);
        out.PutBit(oneD[y]);
        if (oneD[y]) {
            Encode1D(out, image[y]);
        } else {
            Encode2D(out, image[y - 1], image[y]);
        }
    }
    for (int i = 0; i < 6; i++) {
        out.Put(kEol);
        out.PutBit(true);
    }
    out.Put("10110110");  // after RTC: not read
    CcittParams params;
    params.k = 3;
    params.endOfLine = true;
    params.columns = 77;
    std::string decoded;
    Info info;
    CHECK(Run(out.Bytes(), params, decoded, info) == Result::Ok && info.rows == 12);
    CHECK(decoded == Pack(image, false) && info.bytesUsed == out.Bytes().size() - 1);
}

// Images that follow each other (JBIG2 halftone planes: Group 4 rows and EOFB each): stopped by
// the row limit, the decoder reads the EOFB after the last row as well, so that bytesUsed is
// where the next image starts.
RGUI_TEST("ccitt.consecutive") {
    const Image first = MakeImage(37, 9);
    const Image second = MakeImage(37, 5);
    Mode mode;
    mode.k = -1;
    const std::string a = Encode(first, mode);
    const std::string data = a + Encode(second, mode);
    CcittParams params;
    params.k = -1;
    params.columns = 37;
    params.blackIs1 = true;
    std::string decoded;
    Info info;
    CHECK(Run(data, params, decoded, info, 9) == Result::Ok && info.rows == 9 &&
                      info.bytesUsed == a.size() && decoded == Pack(first, true));
    CHECK(Run(data.substr(info.bytesUsed), params, decoded, info, 5) == Result::Ok && info.rows == 5 &&
          decoded == Pack(second, true));
    // T.88 H.1 15(i): the first plane of the halftone example, 8 bytes with its EOFB (8 x 9 with
    // these rows: V0 and VL1 codes).
    const std::string plane("\xAA\xAA\xAA\xAA\x80\x08\x00\x80", 8);
    params.columns = 8;
    CHECK(Run(plane + "\xFF", params, decoded, info, 9) == Result::Ok && info.rows == 9 && info.bytesUsed == 8);
}

// Required end-of-line patterns (/EndOfLine, or a pattern before the first row): the bits
// between a row's end and the next pattern are skipped, a row without a pattern is lost.
RGUI_TEST("ccitt.patterns") {
    const Image image = MakeImage(30, 6);
    CcittParams params;
    params.k = 0;
    params.columns = 30;
    std::string decoded;
    Info info;

    // A pattern before the first row; junk ("1011", "1") after rows, before the next pattern.
    BitWriter junk;
    for (size_t y = 0; y < image.size(); y++) {
        junk.Put(kEol);
        Encode1D(junk, image[y]);
        junk.Put(y % 2 ? "1" : "1011");
    }
    CHECK(Run(junk.Bytes(), params, decoded, info) == Result::Ok && info.rows == 6 &&
                      decoded == Pack(image, false));

    // Ten zeros and a one are no pattern.
    BitWriter nearly;
    for (size_t y = 0; y < image.size(); y++) {
        nearly.Put(kEol);
        Encode1D(nearly, image[y]);
        if (y == 2) nearly.Put("100000000001");
    }
    CHECK(Run(nearly.Bytes(), params, decoded, info) == Result::Ok && info.rows == 6 &&
          decoded == Pack(image, false));

    // Row 1 without its pattern: its bits are skipped up to row 2's pattern.
    BitWriter missing;
    for (size_t y = 0; y < image.size(); y++) {
        if (y != 1) missing.Put(kEol);
        Encode1D(missing, y == 1 ? Row(30, 0) : image[y]);  // white 30: 00000011, no pattern
    }
    Image expected = image;
    expected.erase(expected.begin() + 1);
    CHECK(Run(missing.Bytes(), params, decoded, info) == Result::Ok && info.rows == 5 &&
                      decoded == Pack(expected, false));

    // No pattern before the first row: patterns are optional unless /EndOfLine says otherwise.
    BitWriter optional;
    for (size_t y = 0; y < image.size(); y++) {
        if (y == 2 || y == 4) optional.Put(kEol);
        Encode1D(optional, image[y]);
    }
    CHECK(Run(optional.Bytes(), params, decoded, info) == Result::Ok && info.rows == 6 &&
                      decoded == Pack(image, false));
    params.endOfLine = true;
    // Patterns that end at a byte, behind fill bits, and none before the first row: a row ends where its codes do.
    BitWriter filled;
    for (size_t y = 0; y < image.size(); y++) {
        if (y > 0) PutEol(filled, Align::FillThenEol);
        Encode1D(filled, image[y]);
    }
    params.byteAlign = true;
    CHECK(Run(filled.Bytes(), params, decoded, info) == Result::Ok && info.rows == 6 &&
          decoded == Pack(image, false));
    params.byteAlign = false;
    expected = Image{image[0], image[2], image[4]};
    CHECK(Run(optional.Bytes(), params, decoded, info) == Result::Ok && info.rows == 3 &&
                      decoded == Pack(expected, false));
}

RGUI_TEST("ccitt.images") {
    // As a PDF's image: at its size, a quarter as large, cut, and with rows of another size than the filter's.
    const Image picture = MakeImage(200, 90);
    const std::string data = Encode(picture, Mode());
    const auto decode = [](const std::string& bytes, const std::string& size, const std::string& parms, int level,
                           rgui::gfx::Image& image) {
        const std::string dict =
            " /Subtype /Image " + size +
            " /ColorSpace /DeviceGray /BitsPerComponent 1 /Filter /CCITTFaxDecode /DecodeParms << " + parms + " >>";
        const auto file = rgui::pdf::PdfFile::Parse(
            rgui::pdftest::PagePdf("", "<< >>", 100, 100, {rgui::pdftest::Stream(bytes, dict)}), nullptr);
        std::string reason;
        rgui::pdf::PageWork work;
        CHECK(rgui::pdf::DecodeImage(*file, {&file->Object(5), nullptr, {}, false}, image, &reason, level, work));
        return reason;
    };
    rgui::gfx::Image image;
    CHECK_EQ(decode(data, "/Width 200 /Height 90", "/K -1 /Columns 200", 0, image), std::string());
    bool same = true;
    for (size_t i = 0; i < image.pixels.size(); i++) {
        same = same && (image.pixels[i] == 0xFF000000u) == (picture[i / 200][i % 200] != 0);
    }
    CHECK(same);
    rgui::gfx::Image quarter;
    CHECK_EQ(decode(data, "/Width 200 /Height 90", "/K -1 /Columns 200", 2, quarter), std::string());
    CHECK(quarter.pixels == rgui::pdf::ReduceImage(image, 2).pixels);
    // The bytes of rows of 200 columns taken as rows of 400: every other row beside the one before.
    rgui::gfx::Image wide;
    CHECK_EQ(decode(data, "/Width 400 /Height 45", "/K -1 /Columns 200", 0, wide), std::string());
    CHECK(wide.pixels == image.pixels);
    CHECK_EQ(decode(data, "/Width 400 /Height 46", "/K -1 /Columns 200", 0, wide), std::string("damaged"));
    rgui::gfx::Image cut;
    CHECK_EQ(decode(data.substr(0, data.size() / 2), "/Width 200 /Height 90", "/K -1 /Columns 200", 0, cut),
             std::string("damaged"));
    CHECK(cut.pixels[0] == image.pixels[0] && cut.pixels.back() == 0xFFFFFFFFu);
}
