// SPDX-License-Identifier: Apache-2.0
// The images of other programs' PDFs: samples of every depth and space, filters, masks, inline images
// and damage, each a few pixels worked out by hand; the reducers against each other.
#include "runner.h"

#include "jpx_encoder.h"
#include "pdf_testing.h"

#include "common/file_io.h"
#include "gfx/reduce.h"
#include "pdf/images.h"
#include "pdf/pixel_rows.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

using rgui::gfx::Image;
using rgui::pdf::ColorSpace;
using rgui::pdf::PageWork;
using rgui::pdf::PdfFile;
using rgui::pdf::PixelRows;
using rgui::pdftest::Compress;
using rgui::pdftest::PagePdf;
using rgui::pdftest::Stream;

constexpr uint32_t kRed = 0xFFFF0000u, kGreen = 0xFF00FF00u, kBlue = 0xFF0000FFu, kWhite = 0xFFFFFFFFu,
                   kBlack = 0xFF000000u;

std::string Hex(const std::string& digits) {
    std::string bytes;
    for (size_t i = 0; i + 1 < digits.size(); i += 2) {
        bytes += static_cast<char>(std::stoi(digits.substr(i, 2), nullptr, 16));
    }
    return bytes;
}

std::string ImageStream(const std::string& data, int width, int height, const std::string& rest) {
    return Stream(
        data, " /Subtype /Image /Width " + std::to_string(width) + " /Height " + std::to_string(height) + " " + rest);
}

struct Decoded {
    bool ok = false;
    Image image;
    std::string reason;

    // The pixels in rows, for a comparison that tells what is wrong.
    bool Is(const std::vector<uint32_t>& pixels) const {
        const bool same = ok && std::equal(pixels.begin(), pixels.end(), image.pixels.begin(), image.pixels.end());
        if (!same) {
            std::printf("  %dx%d %s:", image.width, image.height, reason.c_str());
            for (size_t i = 0; i < std::min<size_t>(image.pixels.size(), 16); i++) {
                std::printf(" %08x", image.pixels[i]);
            }
            std::printf("\n");
        }
        return same;
    }
};

// The image in object 5 of these objects.
Decoded Decode(const std::vector<std::string>& bodies, int level = 0) {
    const auto file = PdfFile::Parse(PagePdf("", "<< >>", 100, 100, bodies), nullptr);
    Decoded out;
    PageWork work;
    out.ok = rgui::pdf::DecodeImage(*file, {&file->Object(5), nullptr, {}, false}, out.image, &out.reason, level, work);
    return out;
}

int Distance(uint32_t a, uint32_t b) {
    int most = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        most = std::max(most, std::abs(static_cast<int>(a >> shift & 255) - static_cast<int>(b >> shift & 255)));
    }
    return most;
}

std::shared_ptr<const ColorSpace> Space(const std::vector<std::string>& bodies) {
    const auto file = PdfFile::Parse(PagePdf("", "<< >>", 100, 100, bodies), nullptr);
    PageWork work;
    return ColorSpace::Read(*file, file->Object(5), file->Object(1), work, nullptr);
}

std::string Jpeg(const char* name) {
    std::string bytes;
    CHECK(RayoMd::File::ReadAll(
        RayoMd::File::PathFromUtf8(std::string(rgui::test::SourceDir()) + "/tests/data/jpeg/" + name), 1u << 20,
        bytes));
    return bytes;
}

// Pseudo-random bytes, the same on every run.
std::string Noise(size_t size, uint32_t seed) {
    std::string bytes(size, '\0');
    for (char& byte : bytes) byte = static_cast<char>((seed = seed * 1103515245 + 12345) >> 16);
    return bytes;
}

} // namespace

// Every way PixelRows has against the space's own colours, at every depth, with and without a /Decode.
RGUI_TEST("pdf.pixel_rows") {
    const std::vector<std::vector<std::string>> spaces = {
        {"/DeviceGray"},
        {"/DeviceRGB"},
        {"/DeviceCMYK"},
        {"[/Indexed /DeviceRGB 255 6 0 R]", Stream([] {
             std::string table;
             for (int i = 0; i < 768; i++) table += static_cast<char>(i * 7);
             return table;
         }())},
        {"[/Lab << /WhitePoint [1 1 1] >>]"},
        {"[/DeviceN [/A /B] /DeviceRGB 6 0 R]",
         Stream("{ 2 copy mul }", " /FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1]")}};
    uint32_t state = 12345;
    PageWork work;
    for (const auto& bodies : spaces) {
        const auto space = Space(bodies);
        const size_t components = static_cast<size_t>(space->Components());
        for (const int bits : {1, 2, 4, 8, 16}) {
            for (const bool inverted : {false, true}) {
                std::vector<double> decode(2 * components);
                space->DefaultDecode(bits, decode.data());
                for (size_t i = 0; inverted && i < components; i++) std::swap(decode[2 * i], decode[2 * i + 1]);
                constexpr size_t kPixels = 53;
                std::vector<uint8_t> packed((kPixels * components * static_cast<size_t>(bits) + 7) / 8 + 1);
                for (uint8_t& byte : packed) byte = static_cast<uint8_t>((state = state * 1103515245 + 12345) >> 16);
                std::vector<uint32_t> got(kPixels);
                PixelRows rows(space, bits, inverted ? decode.data() : nullptr, nullptr, work);
                CHECK(rows.Row(packed.data(), kPixels, got.data(), work));
                int most = 0;
                for (size_t i = 0; i < kPixels; i++) {
                    double c[4];
                    for (size_t j = 0; j < components; j++) {
                        uint32_t code = 0;
                        for (size_t bit = 0; bit < static_cast<size_t>(bits); bit++) {
                            const size_t at = (i * components + j) * static_cast<size_t>(bits) + bit;
                            code = code << 1 | (packed[at >> 3] >> (7 - (at & 7)) & 1u);
                        }
                        c[j] = decode[2 * j] + code * (decode[2 * j + 1] - decode[2 * j]) / ((1u << bits) - 1);
                    }
                    if (bits == 16 && space->Kind() == ColorSpace::Family::Indexed) continue;  // no such image
                    most = std::max(most, Distance(space->Rgb(c), got[i]));
                }
                CHECK(most <= (bits == 16 ? 3 : 1));
            }
        }
    }
}

// A range of codes that is transparent, in each way PixelRows has.
RGUI_TEST("pdf.pixel_rows_key") {
    const std::string samples = Noise(4 * 64, 5);
    const uint8_t* const packed = reinterpret_cast<const uint8_t*>(samples.data());
    PageWork work;
    for (const char* name : {"/DeviceGray", "/DeviceRGB", "/DeviceCMYK", "[/Lab << /WhitePoint [1 1 1] >>]"}) {
        const auto space = Space({name});
        const size_t components = static_cast<size_t>(space->Components());
        const std::vector<double> inverted = {1, 0, 1, 0, 1, 0, 1, 0};
        for (const double* decode : {static_cast<const double*>(nullptr), inverted.data()}) {
            const std::vector<int> key = {20, 220, 10, 240, 0, 230, 30, 300};
            std::vector<uint32_t> plain(64), keyed(64);
            CHECK(PixelRows(space, 8, decode, nullptr, work).Row(packed, 64, plain.data(), work));
            CHECK(PixelRows(space, 8, decode, key.data(), work).Row(packed, 64, keyed.data(), work));
            size_t clear = 0;
            for (size_t i = 0; i < 64; i++) {
                bool inside = true;
                for (size_t c = 0; c < components; c++) {
                    const int code = packed[i * components + c];
                    inside = inside && code >= key[2 * c] && code <= key[2 * c + 1];
                }
                clear += inside;
                CHECK_EQ(keyed[i], inside ? 0u : plain[i]);
            }
            CHECK(clear > 5 && clear < 64);
        }
    }
}

// Reducing by rows: each pixel the rounded mean of its square, for bits as for their pixels.
RGUI_TEST("gfx.reduce") {
    for (const auto& [width, height] : {std::pair{1, 1}, {7, 3}, {64, 64}, {129, 65}, {300, 131}}) {
        const std::string noise = Noise(static_cast<size_t>(width * height) * 4, 9);
        const size_t rowBytes = static_cast<size_t>(width + 7) / 8;
        const uint32_t colors[2] = {0x80402010u, 0xFFFEDCBAu};
        for (int shift = 0; shift <= rgui::gfx::kMaxReduceShift; shift++) {
            Image source, bitSource;
            for (Image* image : {&source, &bitSource}) {
                image->width = width;
                image->height = height;
                image->pixels.resize(static_cast<size_t>(width * height));
            }
            std::memcpy(source.pixels.data(), noise.data(), noise.size());
            const uint8_t* const bits = reinterpret_cast<const uint8_t*>(noise.data());
            for (int y = 0; y < height; y++) {
                for (int x = 0; x < width; x++) {
                    bitSource.pixels[static_cast<size_t>(y * width + x)] =
                        colors[bits[static_cast<size_t>(y) * rowBytes + static_cast<size_t>(x) / 8] >> (7 - x % 8) & 1];
                }
            }
            const Image reduced = rgui::pdf::ReduceImage(source, shift),
                        whole = rgui::pdf::ReduceImage(bitSource, shift);
            CHECK(reduced.width == rgui::gfx::ReducedSize(width, shift) &&
                  reduced.height == rgui::gfx::ReducedSize(height, shift));
            bool right = true;
            for (int cy = 0; cy < reduced.height; cy++) {
                for (int cx = 0; cx < reduced.width; cx++) {
                    uint32_t sums[4] = {}, count = 0, mean = 0;
                    for (int y = cy << shift; y < std::min(height, (cy + 1) << shift); y++) {
                        for (int x = cx << shift; x < std::min(width, (cx + 1) << shift); x++, count++) {
                            for (int c = 0; c < 4; c++) {
                                sums[c] += source.pixels[static_cast<size_t>(y * width + x)] >> 8 * c & 255;
                            }
                        }
                    }
                    for (int c = 0; c < 4; c++) mean |= (sums[c] + count / 2) / count << 8 * c;
                    right = right && mean == reduced.pixels[static_cast<size_t>(cy * reduced.width + cx)];
                }
            }
            CHECK(right);
            if (shift == 0) continue;
            Image counted;
            rgui::gfx::BitReducer reducer(width, height, shift, colors, counted);
            for (int y = 0; y < height; y++) reducer.Add(bits + static_cast<size_t>(y) * rowBytes);
            CHECK(counted.width == whole.width && counted.pixels == whole.pixels);
        }
    }
}

RGUI_TEST("pdf.image_samples") {
    // Indexed at 2 bits, over the CMYK of the renderer's inks; an index past the table is its last colour.
    const std::string palette = "[/Indexed /DeviceRGB 2 <FF0000 00FF00 0000FF>]";
    CHECK(Decode({ImageStream(Hex("1B"), 4, 1, "/ColorSpace " + palette + " /BitsPerComponent 2")})
              .Is({kRed, kGreen, kBlue, kBlue}));
    // /Decode turns gray around, picks another part of a table, and maps a range.
    CHECK(Decode({ImageStream(Hex("00FF"), 2, 1, "/ColorSpace /DeviceGray /BitsPerComponent 8 /Decode [1 0]")})
              .Is({kWhite, kBlack}));
    CHECK(Decode({ImageStream(Hex("40"), 2, 1, "/ColorSpace " + palette + " /BitsPerComponent 1 /Decode [2 0]")})
              .Is({kBlue, kRed}));
    CHECK(Decode({ImageStream(Hex("00FF80"), 1, 1,
                              "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Decode [0 0.5 0 0.5 1 0]")})
              .Is({0xFF00807Fu}));
    // Inks as they are stored, and turned around: paper, then full yellow.
    const auto inks = Decode(
        {ImageStream(Hex("000000000000FF00"), 2, 1, "/ColorSpace /DeviceCMYK /BitsPerComponent 8")});
    CHECK(inks.Is({kWhite, 0xFFFFF200u}));
    CHECK(Decode({ImageStream(Hex("FFFFFFFFFFFF00FF"), 2, 1,
                              "/ColorSpace /DeviceCMYK /BitsPerComponent 8 /Decode [1 0 1 0 1 0 1 0]")})
              .Is({kWhite, 0xFFFFF200u}));
    // 16 bits by their upper byte; a space of the resources is not looked for without any.
    CHECK(Decode({ImageStream(Hex("80FF0001"), 2, 1, "/ColorSpace /DeviceGray /BitsPerComponent 16")})
              .Is({0xFF808080u, kBlack}));
    const auto unnamed = Decode({ImageStream(Hex("00"), 1, 1, "/ColorSpace /CS0 /BitsPerComponent 8")});
    CHECK(!unnamed.ok && unnamed.reason == "colorspace:CS0");
    const auto odd = Decode({ImageStream(Hex("00"), 1, 1, "/ColorSpace /DeviceGray /BitsPerComponent 3")});
    CHECK(!odd.ok && odd.reason == "bpc");
}

RGUI_TEST("pdf.image_filters") {
    const std::string gray = "/ColorSpace /DeviceGray /BitsPerComponent 8 ";
    const std::vector<uint32_t> steps = {0xFF010101u, 0xFF030303u, 0xFF060606u, 0xFF070707u, 0xFF090909u, 0xFF0C0C0Cu};
    // A chain that ends in Flate, TIFF's predictor in rows, the PNG predictors by pairs of rows and alone.
    CHECK(Decode({ImageStream("010306 07090C>", 3, 2, gray + "/Filter /ASCIIHexDecode")}).Is(steps));
    CHECK(Decode({ImageStream(Compress(Hex("010203070203")), 3, 2,
                              gray + "/Filter [/FlateDecode] /DecodeParms [<< /Predictor 2 /Columns 3 >>]")})
              .Is(steps));
    CHECK(Decode({ImageStream(Compress(Hex("0101020302060606")), 3, 2,
                              gray + "/Filter /FlateDecode /DecodeParms << /Predictor 15 /Columns 3 >>")})
              .Is(steps));
    std::string rows, plain;
    for (int y = 0; y < 5; y++) {
        rows += '\x02';
        for (int x = 0; x < 3; x++) {
            rows += static_cast<char>(x + 1);
            plain += static_cast<char>((x + 1) * (y + 1));
        }
    }
    CHECK(Decode({ImageStream(Compress(rows), 3, 5,
                              gray + "/Filter /FlateDecode /DecodeParms << /Predictor 12 /Columns 3 >>")})
              .image.pixels == Decode({ImageStream(plain, 3, 5, gray)}).image.pixels);
    // A pixel of three colours of four bits takes two bytes in PNG's.
    const std::string four = "/ColorSpace /DeviceRGB /BitsPerComponent 4 ";
    CHECK(Decode({ImageStream(Compress(Hex("01123405")), 2, 1,
                              four + "/Filter /FlateDecode /DecodeParms << /Predictor 11 /Columns 2 /Colors 3 "
                                     "/BitsPerComponent 4 >>")})
              .image.pixels == Decode({ImageStream(Hex("123417"), 2, 1, four)}).image.pixels);
    // TIFF's of 16 bits carries from the lower byte to the upper.
    CHECK(Decode({ImageStream(Compress(Hex("00FF0002")), 2, 1,
                              "/ColorSpace /DeviceGray /BitsPerComponent 16 /Filter /FlateDecode /DecodeParms << "
                              "/Predictor 2 /Columns 2 /BitsPerComponent 16 >>")})
              .Is({kBlack, 0xFF010101u}));
    // A predictor of another shape than the image: decoded whole, its sums in rows of seven.
    CHECK(Decode({ImageStream(Compress(Hex("0101020306010C01") + Hex("0105")), 4, 2,
                              gray + "/Filter /FlateDecode /DecodeParms << /Predictor 15 /Columns 7 >>")})
              .Is({0xFF010101u, 0xFF030303u, 0xFF060606u, 0xFF0C0C0Cu, 0xFF0D0D0Du, 0xFF191919u, 0xFF1A1A1Au,
                   0xFF050505u}));
    CHECK(Decode({ImageStream("x", 1, 1, gray + "/Filter /Brotli")}).reason == "filter:Brotli");
}

RGUI_TEST("pdf.image_damage") {
    // Rows the data lacks are white, a part of a row goes on with zeros; Flate data cut anywhere gives
    // the rows that lie before the cut.
    const std::string gray = "/ColorSpace /DeviceGray /BitsPerComponent 8 ";
    const auto brief = Decode({ImageStream(Hex("112233"), 2, 3, gray)});
    CHECK(brief.Is({0xFF111111u, 0xFF222222u, 0xFF333333u, kBlack, kWhite, kWhite}));
    CHECK_EQ(brief.reason, std::string("damaged"));
    CHECK(!Decode({ImageStream("", 2, 3, gray)}).ok);
    // The same of Flate, whose last row is taken from what is left: as it is, by TIFF's predictor and by PNG's.
    const auto flate = [&](const std::string& data, const std::string& predictor) {
        return Decode({ImageStream(Compress(data), 3, 3,
                                   gray + "/Filter /FlateDecode /DecodeParms << /Columns 3 " + predictor + " >>")});
    };
    const auto stored = Decode({ImageStream(Hex("1122334455"), 3, 3, gray)});
    for (const auto& part : {flate(Hex("1122334455"), ""), flate(Hex("1111114411"), "/Predictor 2"),
                             flate(Hex("01111111023333"), "/Predictor 15")}) {
        CHECK(part.image.pixels == stored.image.pixels && part.reason == "damaged");
    }
    // Rows by a filter that PNG does not have are as they stand, and none of them is taken for what is left.
    CHECK(flate(Hex("09112233004455660077"), "/Predictor 15").image.pixels ==
          Decode({ImageStream(Hex("11223344556677"), 3, 3, gray)}).image.pixels);
    // Drawn at a half, a square that has one of its rows is the mean of that.
    CHECK(Decode({ImageStream(Hex("102030406080"), 2, 4, gray)}, 1).Is({0xFF282828u, 0xFF707070u}));
    const int size = 700;
    const std::string samples = Noise(static_cast<size_t>(size) * size, 3), packed = Compress(samples);
    const auto whole = Decode({ImageStream(packed, size, size, gray + "/Filter /FlateDecode")});
    CHECK(whole.ok && whole.reason.empty());
    for (const size_t cut : {packed.size() - 2, packed.size() * 9 / 10, packed.size() / 3}) {
        const auto part = Decode({ImageStream(packed.substr(0, cut), size, size, gray + "/Filter /FlateDecode")});
        CHECK(part.ok);
        if (!part.ok) continue;
        size_t same = 0;
        while (same < part.image.pixels.size() && part.image.pixels[same] == whole.image.pixels[same]) same++;
        CHECK(same + 2000 > part.image.pixels.size() * cut / packed.size());
        CHECK(cut + 2 == packed.size() ? part.reason.empty()
                                       : part.reason == "damaged" && part.image.pixels.back() == kWhite);
    }
}

RGUI_TEST("pdf.image_masks") {
    const std::string rgb = "/ColorSpace /DeviceRGB /BitsPerComponent 8 ",
                      gray = "/ColorSpace /DeviceGray /BitsPerComponent 8";
    const std::string two = Hex("FF000000FF00");  // red, green
    // A soft mask of the image's size, turned around, with a /Matte, and of twice the size.
    CHECK(Decode({ImageStream(two, 2, 1, rgb + "/SMask 6 0 R"), ImageStream(Hex("80FF"), 2, 1, gray)})
              .Is({0x80800000u, kGreen}));
    CHECK(
        Decode({ImageStream(two, 2, 1, rgb + "/SMask 6 0 R"), ImageStream(Hex("FF00"), 2, 1, gray + " /Decode [1 0]")})
            .Is({0u, kGreen}));
    // Red blended with white under 0x80 beforehand is what it was: 255 * 128 / 255 of red.
    CHECK(Decode({ImageStream(Hex("FF7F7F"), 1, 1, rgb + "/SMask 6 0 R"),
                  ImageStream(Hex("80"), 1, 1, gray + " /Matte [1 1 1]")})
              .Is({0x80800000u}));
    const auto finer = Decode(
        {ImageStream(Hex("FF0000"), 1, 1, rgb + "/SMask 6 0 R"), ImageStream(Hex("00FF80FF"), 4, 1, gray)});
    CHECK(finer.Is({0u, kRed, 0x80800000u, kRed}));
    const auto coarser = Decode(
        {ImageStream(two + two, 2, 2, rgb + "/SMask 6 0 R"), ImageStream(Hex("40"), 1, 1, gray)});
    CHECK(coarser.Is({0x40400000u, 0x40004000u, 0x40400000u, 0x40004000u}));
    // A stencil hides where it is 1, a key where every sample lies in its range.
    CHECK(Decode({ImageStream(two, 2, 1, rgb + "/Mask 6 0 R"), ImageStream(Hex("40"), 2, 1, "/ImageMask true")})
              .Is({kRed, 0u}));
    CHECK(Decode({ImageStream(two, 2, 1, rgb + "/Mask 6 0 R"),
                  ImageStream(Hex("40"), 2, 1, "/ImageMask true /Decode [1 0]")})
              .Is({0u, kGreen}));
    const auto keyed = Decode({ImageStream(two, 2, 1, rgb + "/Mask [250 255 0 0 0 5]")});
    CHECK(keyed.Is({0u, kGreen}) && !keyed.image.opaque);
    // Of 16 bits a key counts by its upper bytes, as the samples do.
    CHECK(Decode({ImageStream(Hex("80127FFF8100"), 3, 1,
                              "/ColorSpace /DeviceGray /BitsPerComponent 16 /Mask [32768 33023]")})
              .Is({0u, 0xFF7F7F7Fu, 0xFF818181u}));
    // A /Matte counts under a mask of another size as well.
    CHECK(Decode({ImageStream(Hex("FF7F7F"), 1, 1, rgb + "/SMask 6 0 R"),
                  ImageStream(Hex("8080"), 2, 1, gray + " /Matte [1 1 1]")})
              .Is({0x80800000u, 0x80800000u}));
    // Rows that a mask lacks hide the image, those the image lacks are white; both are told.
    const auto hidden = Decode({ImageStream(two, 1, 2, rgb + "/SMask 6 0 R"), ImageStream(Hex("FF"), 1, 2, gray)});
    CHECK(hidden.Is({kRed, 0u}) && hidden.reason == "damaged");
    const auto below = Decode(
        {ImageStream(Hex("FF0000"), 1, 1, rgb + "/SMask 6 0 R"), ImageStream(Hex("FFFF"), 1, 4, gray)});
    CHECK(below.Is({kRed, kRed, 0u, 0u}) && below.reason == "damaged");
    const auto white = Decode(
        {ImageStream(Hex("FF0000"), 1, 2, rgb + "/SMask 6 0 R"), ImageStream(Hex("FFFF"), 1, 2, gray)});
    CHECK(white.Is({kRed, kWhite}) && white.reason == "damaged");
    // One that cannot be read leaves the image.
    const auto alone = Decode(
        {ImageStream(two, 2, 1, rgb + "/SMask 6 0 R"), ImageStream("x", 2, 1, gray + " /Filter /Nothing")});
    CHECK(alone.Is({kRed, kGreen}) && alone.reason == "smask");
    // Reduced after the colours are premultiplied: the hidden green leaves no trace.
    CHECK(Decode({ImageStream(two, 2, 1, rgb + "/SMask 6 0 R"), ImageStream(Hex("FF00"), 2, 1, gray)}, 1)
              .Is({0x80800000u}));
}

// A mask of fewer pixels than its image lies over all of it: each pixel's alpha between those of the two around it.
RGUI_TEST("pdf.image_masks_enlarged") {
    const std::string white(3 * 16 * 9, '\xFF');
    for (int from = 2; from <= 5; from++) {
        const std::string grays = Hex("08F0209060C0").substr(0, static_cast<size_t>(from));
        for (const bool across : {true, false}) {
            const int width = across ? 16 : 9, height = across ? 9 : 16;
            const auto drawn = Decode(
                {ImageStream(white, width, height, "/ColorSpace /DeviceRGB /BitsPerComponent 8 /SMask 6 0 R"),
                 ImageStream(grays, across ? from : 1, across ? 1 : from,
                             "/ColorSpace /DeviceGray /BitsPerComponent 8")});
            CHECK(drawn.ok && drawn.image.width == width && drawn.image.height == height);
            double most = 0;
            for (size_t i = 0; i < drawn.image.pixels.size(); i++) {
                const size_t along = across ? i % 16 : i / 9;
                const double place = std::clamp((static_cast<double>(along) + 0.5) * from / 16 - 0.5, 0.0, from - 1.0);
                const size_t at = std::min(static_cast<size_t>(place), static_cast<size_t>(from - 2));
                const double a = static_cast<uint8_t>(grays[at]), b = static_cast<uint8_t>(grays[at + 1]);
                most = std::max(most, std::abs(a + (b - a) * (place - static_cast<double>(at)) -
                                               static_cast<double>(drawn.image.pixels[i] >> 24)));
            }
            CHECK(most < 1.6);
        }
    }
}

// A JPEG in the space, through the /Decode and under the key that its dictionary gives.
RGUI_TEST("pdf.image_jpeg") {
    const std::string size = "/Filter /DCTDecode ", file = Jpeg("444.jpg");
    const auto draw = [&](const std::string& data, const std::string& rest) {
        return Decode({ImageStream(data, 157, 113, size + rest)});
    };
    const auto plain = draw(file, "/ColorSpace /DeviceRGB");
    CHECK(plain.ok && plain.reason.empty() && plain.image.width == 157 && plain.image.height == 113);
    // Its data has eight bits, whatever is said of it, and is a picture without a space too.
    CHECK(draw(file, "/ColorSpace /DeviceRGB /BitsPerComponent 3").image.pixels == plain.image.pixels);
    CHECK(draw(file, "").image.pixels == plain.image.pixels);
    const auto each = [&](const Decoded& drawn, auto expected) {
        size_t same = 0;
        for (size_t i = 0; drawn.ok && i < drawn.image.pixels.size(); i++) {
            same += Distance(drawn.image.pixels[i], expected(plain.image.pixels[i])) < 2;
        }
        return drawn.ok && same == plain.image.pixels.size();
    };
    CHECK(each(draw(file, "/ColorSpace /DeviceRGB /Decode [1 0 1 0 1 0]"), [](uint32_t p) { return p ^ 0xFFFFFFu; }));
    const auto keyed = draw(file, "/ColorSpace /DeviceRGB /Mask [0 100 0 255 0 255]");
    CHECK(each(keyed, [](uint32_t p) { return (p >> 16 & 255) <= 100 ? 0u : p; }));
    CHECK(std::count(keyed.image.pixels.begin(), keyed.image.pixels.end(), 0u) > 100 && !keyed.image.opaque);
    const auto lab = Space({"[/Lab << /WhitePoint [0.95 1 1.09] /Range [-100 100 -100 100] >>]"});
    CHECK(each(draw(file, "/ColorSpace [/Lab << /WhitePoint [0.95 1 1.09] /Range [-100 100 -100 100] >>]"),
               [&](uint32_t p) {
                   const double c[3] = {(p >> 16 & 255) / 2.55, (p >> 8 & 255) / 1.275 - 100, (p & 255) / 1.275 - 100};
                   return lab->Rgb(c);
               }));
    // Without the file's transform the colours are its Y, Cb and Cr.
    const auto raw = draw(file, "/ColorSpace /DeviceRGB /DecodeParms << /ColorTransform 0 >>");
    double most = 0;
    for (size_t i = 0; raw.ok && i < raw.image.pixels.size(); i++) {
        const double y = raw.image.pixels[i] >> 16 & 255,
                     cb = static_cast<double>(raw.image.pixels[i] >> 8 & 255) - 128,
                     cr = static_cast<double>(raw.image.pixels[i] & 255) - 128;
        const double c[3] = {y + 1.772 * cb, y - 0.344136 * cb - 0.714136 * cr, y + 1.402 * cr};
        for (int k = 0; k < 3; k++) {
            most = std::max(most, std::abs(std::clamp(c[k], 0.0, 255.0) -
                                           static_cast<double>(plain.image.pixels[i] >> 8 * k & 255)));
        }
    }
    CHECK(raw.ok && raw.image.pixels != plain.image.pixels && most < 2);
    // Of other components than its space has, it is what it says, and the space's /Decode is not its.
    CHECK(draw(Jpeg("gray.jpg"), "/ColorSpace /DeviceRGB /Decode [1 0 1 0 1 0]").image.pixels ==
          draw(Jpeg("gray.jpg"), "/ColorSpace /DeviceGray").image.pixels);
    // Of another size than its dictionary and its mask have: still reduced by means.
    const auto smaller = Decode(
        {ImageStream(file, 158, 114, size + "/ColorSpace /DeviceRGB /SMask 6 0 R"),
         ImageStream(std::string(158 * 114, '\xFF'), 158, 114, "/ColorSpace /DeviceGray /BitsPerComponent 8")},
        1);
    CHECK(smaller.ok && smaller.image.width == 79 &&
          smaller.image.pixels == rgui::pdf::ReduceImage(plain.image, 1).pixels);
}

// What an image, a row and a colour of a table cost is paid beside the pixels, whatever their number.
RGUI_TEST("pdf.image_costs") {
    const auto cost = [](const std::vector<std::string>& bodies, int level = 0) {
        const auto file = PdfFile::Parse(PagePdf("", "<< >>", 100, 100, bodies), nullptr);
        PageWork work;
        const uint64_t before = work.decode = uint64_t(1) << 40;
        Image image;
        CHECK(rgui::pdf::DecodeImage(*file, {&file->Object(5), nullptr, {}, false}, image, nullptr, level, work));
        return before - work.decode;
    };
    const std::string gray = "/ColorSpace /DeviceGray /BitsPerComponent ";
    const uint64_t one = cost({ImageStream("x", 1, 1, gray + "8")});
    CHECK(one >= 10000 && one < 12000);
    for (const char* bits : {"1", "2", "8"}) {
        for (const int level : {0, 6}) {
            CHECK(cost({ImageStream(std::string(1000, 'x'), 1, 1000, gray + bits)}, level) > one + 99000);
        }
    }
    // A JPEG its blocks, 20 x 15, besides its rows.
    CHECK(cost({ImageStream(Jpeg("gray.jpg"), 157, 113, "/Filter /DCTDecode")}) > one + 113 * 100 + 20 * 15 * 300);
    // Predictors their bytes: in rows of another shape than the image's, and in its own.
    const auto predicted = [&](const char* parms, const char* bits) {
        return cost({ImageStream(Compress(std::string(20000, '\0')), 100, 100,
                                 gray + bits + " /Filter /FlateDecode /DecodeParms << " + parms + " >>")});
    };
    CHECK(predicted("/Predictor 2 /BitsPerComponent 1 /Columns 9", "8") > one + 32 * 20000);
    CHECK(predicted("/Predictor 2 /BitsPerComponent 1 /Columns 100", "1") >=
          predicted("/BitsPerComponent 1 /Columns 100", "1") + 32 * 1300);
    CHECK(predicted("/Predictor 15 /Columns 9", "8") > one + 4 * 18000);
    CHECK(!Decode({ImageStream(Compress(std::string(20000, '\0')), 100, 100,
                               gray + "8 /Filter /FlateDecode /DecodeParms << /Predictor 2 /Columns 65536 >>")})
               .ok);
    std::string steps = "{";
    for (int i = 0; i < 1000; i++) steps += " dup pop";
    const std::string tint = "/ColorSpace [/Separation /A /DeviceGray 6 0 R] /BitsPerComponent 8";
    CHECK(cost({ImageStream("x", 1, 1, tint), Stream(steps + " }", " /FunctionType 4 /Domain [0 1] /Range [0 1]")}) >
          one + 256 * 1000);
    // Out of work in the table: no picture.
    const auto file = PdfFile::Parse(
        PagePdf("", "<< >>", 100, 100,
                {ImageStream("x", 1, 1, tint), Stream(steps + " }", " /FunctionType 4 /Domain [0 1] /Range [0 1]")}),
        nullptr);
    PageWork work;
    work.decode = 100000;
    Image image;
    std::string reason;
    CHECK(!rgui::pdf::DecodeImage(*file, {&file->Object(5), nullptr, {}, false}, image, &reason, 0, work) &&
          reason == "budget");
}

// What a picture lacks is told by every page that draws it, not only by the first; at a level made of a finer one too.
RGUI_TEST("pdf.image_cache_reasons") {
    const auto file = PdfFile::Parse(
        PagePdf("", "<< >>", 100, 100,
                {ImageStream(Noise(96, 5), 16, 16, "/ColorSpace /DeviceGray /BitsPerComponent 8")}),
        nullptr);
    rgui::pdf::ImageCache cache;
    PageWork work;
    for (const int level : {0, 0, 1}) {
        std::string reason;
        CHECK(cache.Load(*file, {&file->Object(5), nullptr, {}, false}, &reason, level, work) != nullptr);
        CHECK_EQ(reason, std::string("damaged"));
    }
    CHECK_EQ(cache.Count(), size_t(2));
    // The one reduced is the one that would have been decoded.
    Image decoded;
    CHECK(rgui::pdf::DecodeImage(*file, {&file->Object(5), nullptr, {}, false}, decoded, nullptr, 1, work));
    const auto reduced = cache.Load(*file, {&file->Object(5), nullptr, {}, false}, nullptr, 1, work);
    CHECK(reduced && reduced->width == 8 && reduced->pixels == decoded.pixels);
}

RGUI_TEST("pdf.image_stencils") {
    const auto draw = [](const std::string& content, const std::vector<std::string>& extra,
                         rgui::pdf::RenderStats* stats) {
        const auto file = PdfFile::Parse(
            PagePdf(content,
                    "<< /XObject << /I 5 0 R >> /ColorSpace << /P [/Indexed /DeviceRGB 1 <0000FFFFFF00>] >> >>", 40, 40,
                    extra),
            nullptr);
        Image image;
        CHECK(rgui::pdf::RenderPage(*file, 0, 40, image, stats, rgui::pdftest::TestEnvironment()));
        return image;
    };
    const auto at = [](const Image& image, int x, int y) {
        return image.pixels[static_cast<size_t>(y * image.width + x)];
    };
    // A stencil paints its zeros in the current colour, through /Decode its ones.
    rgui::pdf::RenderStats stats;
    Image image = draw("1 0 0 rg q 40 0 0 40 0 0 cm /I Do Q", {ImageStream(Hex("40"), 2, 1, "/ImageMask true")},
                       &stats);
    CHECK(stats.unknown.empty());
    CHECK(at(image, 5, 20) == kRed && at(image, 35, 20) == kWhite);
    image = draw("0 0 1 rg q 40 0 0 40 0 0 cm /I Do Q", {ImageStream(Hex("40"), 2, 1, "/ImageMask true /Decode [1 0]")},
                 &stats);
    CHECK(at(image, 5, 20) == kWhite && at(image, 35, 20) == kBlue);
    // Inline images: abbreviated keys, names and filters; a space of the page's; a stencil. Text goes on after.
    image = draw(
        "q 40 0 0 40 0 0 cm BI /W 2 /H 1 /CS /RGB /BPC 8 /F /AHx ID FF0000 00FF00> EI Q 0 0 1 rg 18 18 4 4 re f",
        {"null"}, &stats);
    CHECK(stats.unknown.empty() && stats.images == 1);
    CHECK(at(image, 5, 5) == kRed && at(image, 35, 5) == kGreen && at(image, 20, 20) == kBlue);
    image = draw("q 40 0 0 40 0 0 cm BI /W 8 /H 1 /CS /P /BPC 1 ID \x0F EI Q", {"null"}, &stats);
    CHECK(at(image, 2, 5) == kBlue && at(image, 37, 5) == 0xFFFFFF00u);
    image = draw("0 1 0 rg q 40 0 0 40 0 0 cm BI /W 8 /H 1 /IM true ID \x0F EI Q", {"null"}, &stats);
    CHECK(at(image, 2, 5) == kGreen && at(image, 37, 5) == kWhite);
}

// A picture holds what is drawn, not what is in the file: a scan of 65,000 x 4,000 pixels at 1/64.
RGUI_TEST("pdf.image_large") {
    const std::string packed = Compress(std::string(size_t(65000 / 8) * 4000, '\x55'));
    const auto scan = Decode(
        {ImageStream(packed, 65000, 4000, "/ColorSpace /DeviceGray /BitsPerComponent 1 /Filter /FlateDecode")}, 6);
    CHECK(scan.ok && scan.reason.empty());
    CHECK(scan.image.width == 1016 && scan.image.height == 63);
    CHECK(std::all_of(scan.image.pixels.begin(), scan.image.pixels.end(), [](uint32_t p) { return p == 0xFF808080u; }));
    // Drawn whole it would be larger than a picture may be.
    const auto whole = Decode(
        {ImageStream(packed, 65000, 4000, "/ColorSpace /DeviceGray /BitsPerComponent 1 /Filter /FlateDecode")});
    CHECK(!whole.ok && whole.reason == "size");
    // On a page that asks for more pixels than that it is drawn enlarged from the finest level there may be, and from
    // the next one where only the decoder finds that it cannot: three inks of 5,000 x 5,000 in one tile.
    using rgui::jpxtest::Marked;
    using rgui::jpxtest::Number;
    std::string inks = Number(0xFF4F, 2) +
                       Marked(0xFF51, Number(0, 2) + Number(5000, 4) + Number(5000, 4) + Number(0, 8) +
                                          Number(5000, 4) + Number(5000, 4) + Number(0, 8) + Number(3, 2) +
                                          std::string("\7\1\1\7\1\1\7\1\1", 9)) +
                       Marked(0xFF52, std::string("\0\0\0\1\0\1\4\4\0\1", 10)) +
                       Marked(0xFF5C, "\x40\x40\x40\x40\x40") +
                       Marked(0xFF90, Number(0, 2) + Number(0, 4) + Number(1, 2)) + Number(0xFF93, 2) + Number(0, 1);
    for (const std::string& large :
         {ImageStream(packed, 65000, 4000, "/ColorSpace /DeviceGray /BitsPerComponent 1 /Filter /FlateDecode"),
          ImageStream(inks, 5000, 5000, "/Filter /JPXDecode")}) {
        rgui::pdf::RenderStats stats;
        const auto file = rgui::pdf::PdfFile::Parse(
            rgui::pdftest::PagePdf("q 70000 0 0 5000 -10 -10 cm /I Do Q", "<< /XObject << /I 5 0 R >> >>", 40, 40,
                                   {large}),
            nullptr);
        rgui::gfx::Image image;
        CHECK(rgui::pdf::RenderPage(*file, 0, 40, image, &stats, rgui::pdftest::TestEnvironment()));
        CHECK(stats.images == 1 && stats.unknown.empty());
        CHECK(image.pixels[820] == image.pixels[825] && image.pixels[820] != 0xFFFFFFFFu);
    }
    // The bounds: of an image, at any level, of a picture under a mask of its size, and of one as large as its mask.
    const std::string bit = "/ColorSpace /DeviceGray /BitsPerComponent 1 ";
    CHECK(Decode({ImageStream(std::string(8192, 'x'), 65535, 4096, bit)}, 6).ok);
    CHECK(Decode({ImageStream(std::string(8192, 'x'), 65535, 4097, bit)}, 6).reason == "too-large");
    CHECK(Decode({ImageStream("x", 0, 1, bit)}).reason == "dimensions");
    CHECK(Decode({ImageStream("x", 8, 1, bit + "/Filter /CCITTFaxDecode /DecodeParms << /Columns 65536 >>")}).reason ==
          "dimensions");
    // What no level mends is read once: a JBIG2 page of 100,000 x 100,000.
    rgui::pdf::RenderStats stats;
    const auto huge = rgui::pdf::PdfFile::Parse(
        rgui::pdftest::PagePdf("q 40 0 0 40 0 0 cm /I Do Q", "<< /XObject << /I 5 0 R >> >>", 40, 40,
                               {ImageStream(Hex("0000000030000100000013000186A0000186A00000000000000000000000"), 8, 8,
                                            bit + "/Filter /JBIG2Decode")}),
        nullptr);
    rgui::gfx::Image image;
    CHECK(rgui::pdf::RenderPage(*huge, 0, 40, image, &stats, rgui::pdftest::TestEnvironment()));
    CHECK(stats.unknown == std::vector<std::string>{"image:too-large"} && stats.decoded < 40000);
    const std::vector<std::string> masked = {ImageStream(std::string(1024, 'x'), 8192, 4097, bit + "/SMask 6 0 R"),
                                             ImageStream(std::string(1024, 'x'), 8192, 4097, bit)};
    CHECK(Decode(masked).reason == "size" && Decode(masked, 1).ok);
    CHECK(Decode({ImageStream("x", 1, 1, bit + "/SMask 6 0 R"), ImageStream(std::string(1024, 'x'), 8192, 4097, bit)})
              .reason == "size");
    // ... which is large only as both together make it.
    CHECK(Decode({ImageStream(std::string(1024, 'x'), 8192, 1, bit + "/SMask 6 0 R"),
                  ImageStream(std::string(4097, 'x'), 1, 4097, bit)})
              .reason == "size");
}
