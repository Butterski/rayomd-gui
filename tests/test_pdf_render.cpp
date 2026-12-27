// SPDX-License-Identifier: Apache-2.0
// The preview renderer on hand-written content streams and on the engine's PDFs.
#include "runner.h"

#include "font_testing.h"
#include "pdf_testing.h"

#include "common/file_io.h"
#include "pdf/fonts.h"
#include "pdf/images.h"
#include "pdf/jpeg.h"
#include "pdf/reader.h"
#include "pdf/renderer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {

using rgui::gfx::Image;
using rgui::pdf::PdfFile;
using rgui::pdf::RenderPage;
using rgui::pdf::RenderStats;
using rgui::pdftest::MakePdf;
using rgui::pdftest::Compress;
using rgui::pdftest::NoHelvetica;
using rgui::pdftest::PagePdf;
using rgui::pdftest::Stream;
using rgui::pdftest::TestEnvironment;
using rgui::pdf::PdfValue;

struct Rgb {
    int r, g, b;
};

Rgb At(const Image& image, int x, int y) {
    const uint32_t p = image.pixels[static_cast<size_t>(y) * image.width + x];
    return {static_cast<int>((p >> 16) & 255), static_cast<int>((p >> 8) & 255), static_cast<int>(p & 255)};
}

// Within `tolerance` per channel; prints both colours when not.
bool Near(Rgb a, Rgb b, int tolerance = 2) {
    const bool near =
        std::abs(a.r - b.r) <= tolerance && std::abs(a.g - b.g) <= tolerance && std::abs(a.b - b.b) <= tolerance;
    if (!near) std::printf("  colour %d %d %d, expected %d %d %d\n", a.r, a.g, a.b, b.r, b.g, b.b);
    return near;
}

bool Has(const RenderStats& stats, const std::string& what) {
    return std::find(stats.unknown.begin(), stats.unknown.end(), what) != stats.unknown.end();
}

// Renders page 0 of `pdf` at `width` px with the test environment.
Image Render(const std::string& pdf, int width, RenderStats* stats = nullptr) {
    Image image;
    const auto file = PdfFile::Parse(pdf, nullptr);
    CHECK(file != nullptr);
    if (file) CHECK(RenderPage(*file, 0, width, image, stats, TestEnvironment()));
    return image;
}

// Pixels darker than mid-grey.
size_t DarkPixels(const Image& image) {
    size_t n = 0;
    for (uint32_t p : image.pixels) n += ((p >> 8) & 255) < 128;
    return n;
}

const char kHelvetica[] = "<< /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica "
                          "/Encoding /WinAnsiEncoding >> >> >>";

} // namespace

RGUI_TEST("pdf.standard_fonts_without_scan") {
#ifdef _WIN32
    // Helvetica's substitute comes from arial.ttf by name, not from the index: an index of an
    // empty folder (no Arial in it) still draws it, so the first preview never waits for a scan.
    const std::filesystem::path empty = std::filesystem::u8path(rgui::test::BuildDir()) / "test-no-fonts";
    std::error_code error;
    std::filesystem::create_directories(empty, error);
    rgui::text::FontIndex index;
    index.SetDirectories({empty.u8string()});
    rgui::pdf::FontCache fonts;
    const rgui::pdf::RenderEnvironment environment{&index, nullptr, &fonts};
    const auto file = PdfFile::Parse(PagePdf("BT /F1 10 Tf (H) Tj ET", kHelvetica), nullptr);
    CHECK(file != nullptr);
    if (!file) return;
    Image image;
    RenderStats stats;
    CHECK(RenderPage(*file, 0, 20, image, &stats, environment));
    CHECK(!Has(stats, "font:no-substitute:Helvetica"));
    CHECK(index.Entries().empty());
#else
    std::printf("skip pdf.standard_fonts_without_scan: Windows only\n");
#endif
}

RGUI_TEST("pdf.render_page_size") {
    const auto file = PdfFile::Parse(PagePdf("", "<< >>", 200, 100), nullptr);
    CHECK(file != nullptr);
    if (!file) return;
    Image image;
    image.id = 7;
    CHECK(RenderPage(*file, 0, 300, image, nullptr, TestEnvironment()));
    CHECK_EQ(image.width, 300);
    CHECK_EQ(image.height, 150);
    CHECK(image.opaque);
    CHECK_EQ(image.id, uint64_t(7));
    CHECK(std::all_of(image.pixels.begin(), image.pixels.end(), [](uint32_t p) { return p == 0xFFFFFFFFu; }));
    // Pages that do not exist and sizes out of range leave the image alone.
    CHECK(!RenderPage(*file, 1, 300, image, nullptr, TestEnvironment()));
    CHECK(!RenderPage(*file, -1, 300, image, nullptr, TestEnvironment()));
    CHECK(!RenderPage(*file, 0, 0, image, nullptr, TestEnvironment()));
    CHECK(!RenderPage(*file, 0, rgui::pdf::kMaxRenderSide + 1, image, nullptr, TestEnvironment()));
    const auto tall = PdfFile::Parse(PagePdf("", "<< >>", 1, 1000), nullptr);
    CHECK(tall && !RenderPage(*tall, 0, 1000, image, nullptr, TestEnvironment()));
    CHECK_EQ(image.width, 300);
}

RGUI_TEST("pdf.render_fill_clip") {
    // y up in the PDF: (0,0)-(50,50) is the bottom-left quarter of the image.
    const Image image = Render(PagePdf("1 0 0 rg 0 0 100 100 re f\n"
                                       "q 0 0 50 50 re W n 0 0 1 rg 0 0 100 100 re f Q\n"
                                       "0 1 0 rg 60 60 10 10 re f\n"
                                       "q 0 50 50 50 re 10 60 30 30 re W* n 0 0 0 rg 0 0 100 100 re f Q\n"),
                               100);
    CHECK(Near(At(image, 25, 75), {0, 0, 255}));    // inside the clip
    CHECK(Near(At(image, 75, 75), {255, 0, 0}));    // outside it
    CHECK(Near(At(image, 65, 35), {0, 255, 0}));    // after Q: no clip
    CHECK(Near(At(image, 5, 5), {0, 0, 0}));        // even-odd ring
    CHECK(Near(At(image, 25, 25), {255, 0, 0}));    // its hole
    // A clip off the pixel grid is antialiased; one on it is sharp.
    const Image soft = Render(PagePdf("q 10.5 10 20 20 re W n 0 0 0 rg 0 0 100 100 re f Q"), 100);
    CHECK(Near(At(soft, 10, 80), {128, 128, 128}, 3));
    CHECK(Near(At(soft, 11, 80), {0, 0, 0}));
    CHECK(Near(At(soft, 9, 80), {255, 255, 255}));
    CHECK(Near(At(soft, 30, 80), {128, 128, 128}, 3));
}

RGUI_TEST("pdf.render_strokes") {
    // A line thinner than a pixel is a pixel wide, whatever the scale it is thin by.
    const Image hair = Render(PagePdf("0 0 0 RG 0.05 w 0 50.5 m 100 50.5 l S q 0.1 0 0 0.1 0 0 cm 2 w 0 205 m 1000 205 l S Q"), 100);
    CHECK(Near(At(hair, 50, 49), {0, 0, 0}, 3));
    CHECK(Near(At(hair, 50, 48), {255, 255, 255}));
    CHECK(Near(At(hair, 50, 79), {0, 0, 0}, 3));
    // A 4-unit line along y = 10 dashed 10 on, 10 off.
    const Image dashed = Render(PagePdf("0 0 0 RG 4 w [10 10] 0 d 0 10 m 100 10 l S", "<< >>", 100, 20), 100);
    CHECK(Near(At(dashed, 5, 10), {0, 0, 0}));
    CHECK(Near(At(dashed, 15, 10), {255, 255, 255}));
    CHECK(Near(At(dashed, 25, 10), {0, 0, 0}));
    CHECK(Near(At(dashed, 5, 5), {255, 255, 255}));  // beyond half the width
    // The phase shifts the pattern; an empty array is solid.
    const Image phased = Render(PagePdf("0 0 0 RG 4 w [10 10] 5 d 0 10 m 100 10 l S", "<< >>", 100, 20), 100);
    CHECK(Near(At(phased, 2, 10), {0, 0, 0}));
    CHECK(Near(At(phased, 7, 10), {255, 255, 255}));
    const Image solid = Render(PagePdf("0 0 0 RG 4 w [10 10] 0 d [] 0 d 0 10 m 100 10 l S", "<< >>", 100, 20), 100);
    CHECK(Near(At(solid, 15, 10), {0, 0, 0}));
    // ExtGState line width, cap and dash.
    const Image gs = Render(PagePdf("/G1 gs 0 0 1 RG 20 10 m 80 10 l S",
                                    "<< /ExtGState << /G1 << /LW 6 /LC 2 /D [[] 0] >> >> >>", 100, 20),
                            100);
    CHECK(Near(At(gs, 18, 10), {0, 0, 255}));   // the square cap reaches 3 units past the end
    CHECK(Near(At(gs, 50, 8), {0, 0, 255}));
    CHECK(Near(At(gs, 15, 10), {255, 255, 255}));
}

RGUI_TEST("pdf.render_colors_alpha") {
    // Regions that do not overlap: fill x < 50 above y 30, a stroke at x 75 above y 30, a band
    // along the top, CMYK squares at the bottom, a gray square and a green line at x 55..90.
    const Image image = Render(PagePdf("/GS1 gs 0 0 0 rg 0 30 50 70 re f 0 0 0 RG 10 w 75 30 m 75 100 l S\n"
                                       "q /GS2 gs Q 0 0 0 rg 0 90 100 10 re f\n"
                                       "1 0 0 0 k 0 0 20 20 re f 0 0 1 0 k 30 0 20 20 re f\n"
                                       "/DeviceGray cs 0.5 sc 55 40 10 10 re f /DeviceRGB CS 0 1 0 SC 4 w 60 40 m 90 40 l S\n",
                                       "<< /ExtGState << /GS1 << /ca 0.5 /CA 0.25 >> /GS2 << /ca 1 >> >> >>"),
                               100);
    CHECK(Near(At(image, 25, 50), {128, 128, 128}));   // fill at ca 0.5
    CHECK(Near(At(image, 75, 50), {191, 191, 191}));   // stroke at CA 0.25
    CHECK(Near(At(image, 60, 5), {128, 128, 128}));    // q gs Q: the alpha stays 0.5
    CHECK(Near(At(image, 5, 95), {127, 214, 247}));    // cyan at 0.5 over white
    CHECK(Near(At(image, 35, 95), {255, 248, 127}));   // yellow at 0.5
    CHECK(Near(At(image, 57, 55), {191, 191, 191}));   // 50 % gray at 0.5
    CHECK(Near(At(image, 85, 60), {191, 255, 191}));   // green stroke at 0.25
}

// A square in each space, filled or stroked, by the operators that name spaces and those that do not.
RGUI_TEST("pdf.render_color_spaces") {
    const std::string tint = "<< /FunctionType 2 /Domain [0 1] /C0 [0 0 0 0] /C1 [0 1 1 0] /N 1 >>";
    const std::string resources =
        "<< /ColorSpace << /Spot [/Separation /Red /DeviceCMYK " + tint + "] /None [/Separation /None /DeviceCMYK " + tint + "] "
        "/Two [/DeviceN [/None /Blue] /DeviceRGB 5 0 R] /Table [/Indexed /Spot 1 <00FF>] "
        "/Lab [/Lab << /WhitePoint [0.95 1 1.09] /Range [-128 127 -128 127] >>] /Icc [/ICCBased 6 0 R] >> >>";
    const std::string content =
        "0 0 0 1 k 0 0 10 10 re f  /Spot cs 1 sc 10 0 10 10 re f  /None cs 1 sc 20 0 10 10 re f  /Two cs 1 1 sc 30 0 10 10 re f  "
        "/Table cs 1 sc 40 0 10 10 re f  /Lab cs 53.24 80.09 67.2 sc 50 0 10 10 re f  /Icc cs 1 0 0 0 sc 60 0 10 10 re f  "
        "/Spot cs 70 0 10 10 re f  /Lab cs 80 0 10 10 re f  10 w /Two CS 0.5 0 SC 95 0 m 95 10 l S  /None CS 1 SC 105 0 m 105 10 l S";
    RenderStats stats;
    const Image image = Render(PagePdf(content, resources, 110, 10,
                                       {Stream("{ exch pop 1 exch sub dup 1 }",
                                               " /FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1]"),
                                        Stream("", " /N 4")}),
                               110, &stats);
    CHECK(stats.unknown.empty());
    const Rgb red{237, 28, 36}, white{255, 255, 255};
    const Rgb expect[] = {{35, 31, 32}, red, white, {0, 0, 255}, red, {255, 0, 0}, {0, 174, 239}, red, {0, 0, 0}, white, white};
    for (int i = 0; i < 11; i++) CHECK(Near(At(image, 10 * i + 5, 5), expect[i], 2));
}

RGUI_TEST("pdf.render_shading") {
    const std::string fn =
        "/Function << /FunctionType 3 /Domain [0 1] /Bounds [0.5] /Encode [0 1 0 1] /Functions ["
        "<< /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 1 0] /N 1 >> "
        "<< /FunctionType 2 /Domain [0 1] /C0 [0 1 0] /C1 [0 0 1] /N 1 >>] >>";
    const std::string resources = "<< /Shading << /S1 << /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 100 0] "
                                  "/Extend [true true] " + fn + " >> /S2 << /ShadingType 2 /ColorSpace /DeviceRGB "
                                  "/Coords [20 0 80 0] " + fn + " >> /S3 << /ShadingType 2 /ColorSpace /DeviceRGB "
                                  "/Coords [20 0 80 0] /Extend [true true] /Function << /FunctionType 2 /C0 [1 1 1] "
                                  "/C1 [0 0 0] /N 2 >> >> >> >>";
    RenderStats stats;
    const Image image = Render(PagePdf("q 0 20 100 10 re W n /S1 sh Q q 0 10 100 10 re W n /S2 sh Q "
                                       "q 0 0 100 10 re W n /S3 sh Q",
                                       resources, 100, 30),
                               100, &stats);
    CHECK(Near(At(image, 0, 5), {253, 3, 0}, 3));
    CHECK(Near(At(image, 50, 5), {0, 255, 0}, 3));
    CHECK(Near(At(image, 99, 5), {0, 3, 253}, 3));
    CHECK(Near(At(image, 25, 5), {128, 128, 0}, 4));
    // Without /Extend nothing is painted past the ends; with it, the end colours are.
    CHECK(Near(At(image, 10, 15), {255, 255, 255}));
    CHECK(Near(At(image, 90, 15), {255, 255, 255}));
    CHECK(Near(At(image, 50, 15), {0, 255, 0}, 6));
    CHECK(Near(At(image, 10, 25), {255, 255, 255}));
    CHECK(Near(At(image, 90, 25), {0, 0, 0}));
    CHECK(Near(At(image, 50, 25), {189, 189, 189}, 4));  // 1 - 0.508^2
    CHECK(stats.unknown.empty());
}

RGUI_TEST("pdf.render_images") {
    // 2x2 RGB, no filter: row 0 (red, green) is the top of the unit square.
    const std::string raw("\xFF\x00\x00\x00\xFF\x00\x00\x00\xFF\xFF\xFF\xFF", 12);
    // 4x4 gray, PNG-predicted (Sub and Up rows), with a soft mask that hides the left half.
    std::string rows, mask;
    for (int y = 0; y < 4; y++) {
        rows += y % 2 ? '\x02' : '\x01';
        for (int x = 0; x < 4; x++) rows += y % 2 ? '\x00' : (x == 0 ? '\x40' : '\x00');  // every pixel 64
        for (int x = 0; x < 4; x++) mask += x < 2 ? '\x00' : '\xFF';
    }
    // 8x1 gray at 1 bit: 10110000.
    const std::string bits("\xB0", 1);
    const std::string resources = "<< /XObject << /A 5 0 R /B 6 0 R /C 8 0 R >> >>";
    const std::vector<std::string> extra = {
        Stream(raw, " /Type /XObject /Subtype /Image /Width 2 /Height 2 /ColorSpace /DeviceRGB /BitsPerComponent 8"),
        Stream(Compress(rows), " /Type /XObject /Subtype /Image /Width 4 /Height 4 /ColorSpace /DeviceGray "
                               "/BitsPerComponent 8 /Filter /FlateDecode /DecodeParms << /Predictor 15 /Columns 4 >> "
                               "/SMask 7 0 R"),
        Stream(Compress(mask), " /Type /XObject /Subtype /Image /Width 4 /Height 4 /ColorSpace /DeviceGray "
                               "/BitsPerComponent 8 /Filter /FlateDecode"),
        Stream(Compress(bits), " /Type /XObject /Subtype /Image /Width 8 /Height 1 /ColorSpace /DeviceGray "
                               "/BitsPerComponent 1 /Filter [/FlateDecode]")};
    RenderStats stats;
    const Image image = Render(PagePdf("q 100 0 0 100 0 0 cm /A Do Q q 40 0 0 40 0 0 cm /B Do Q "
                                       "q 80 0 0 10 0 90 cm /C Do Q",
                                       resources, 100, 100, extra),
                               100, &stats);
    CHECK(stats.unknown.empty());
    CHECK_EQ(stats.images, uint32_t(3));
    CHECK(Near(At(image, 25, 25), {255, 0, 0}, 5));  // bilinear: 2/256 of the neighbours
    CHECK(Near(At(image, 75, 25), {0, 255, 0}));
    CHECK(Near(At(image, 75, 75), {255, 255, 255}));
    // The gray image: hidden on the left, 64 on the right (over the blue of A's bottom left).
    CHECK(Near(At(image, 5, 80), {0, 0, 255}));
    CHECK(Near(At(image, 35, 80), {64, 64, 64}));
    // The bit image: 1 = white, 0 = black, 10 units a pixel.
    CHECK(Near(At(image, 5, 5), {255, 255, 255}, 20));
    CHECK(Near(At(image, 15, 5), {0, 0, 0}, 20));
    CHECK(Near(At(image, 25, 5), {255, 255, 255}, 20));
    CHECK(Near(At(image, 45, 5), {0, 0, 0}, 20));

    // DCTDecode: the corpus photo against the JPEG decoder.
    std::string jpeg;
    CHECK(RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(std::string(rgui::test::SourceDir()) + "/tests/corpus/photo.jpg"), 1u << 22, jpeg));
    Image decoded;
    std::string reason;
    CHECK(rgui::pdf::DecodeJpeg(reinterpret_cast<const uint8_t*>(jpeg.data()), jpeg.size(), decoded, &reason));
    const std::string photoPdf =
        PagePdf("q 64 0 0 64 0 0 cm /P Do Q", "<< /XObject << /P 5 0 R >> >>", 64, 64,
                {Stream(jpeg, " /Type /XObject /Subtype /Image /Width " + std::to_string(decoded.width) + " /Height " +
                                  std::to_string(decoded.height) +
                                  " /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /DCTDecode")});
    const auto file = PdfFile::Parse(photoPdf, nullptr);
    CHECK(file != nullptr);
    if (!file) return;
    rgui::pdf::ImageCache cache;
    const PdfValue& entry = *file->Get(file->PageResources(0), "XObject").Find("P");
    const rgui::pdf::ImageSource source{&entry, nullptr, {}, false};
    rgui::pdf::PageWork work;
    const auto first = cache.Load(*file, source, &reason, 0, work);
    CHECK(first != nullptr);
    if (!first) return;
    CHECK(first->pixels == decoded.pixels);
    CHECK(cache.Load(*file, source, &reason, 0, work) == first);   // decoded once
    CHECK_EQ(cache.Count(), size_t(1));
    CHECK(cache.Bytes() >= first->pixels.size() * 4);
    // Rendered at the image's own size, each device pixel is one image pixel.
    const Image photo = Render(photoPdf, decoded.width);
    size_t equal = 0;
    for (size_t i = 0; i < photo.pixels.size(); i++) equal += photo.pixels[i] == decoded.pixels[i];
    CHECK(equal * 100 >= photo.pixels.size() * 99);
}

RGUI_TEST("pdf.render_text") {
    if (NoHelvetica("pdf.render_text")) return;
    auto text = [](const std::string& ops) {
        RenderStats stats;
        Image image = Render(PagePdf("BT /F1 40 Tf 10 30 Td " + ops + " ET", kHelvetica, 100, 100), 100, &stats);
        CHECK(stats.unknown.empty());
        return std::make_pair(image, stats);
    };
    const auto fill = text("(H) Tj");
    const size_t filled = DarkPixels(fill.first);
    CHECK(filled > 150);
    CHECK_EQ(fill.second.glyphs, uint32_t(1));
    CHECK_EQ(fill.second.glyphOutlines, uint32_t(0));  // from the glyph cache
    // Modes 4-7 draw as 0-3 (no clipping).
    CHECK(text("4 Tr (H) Tj").first.pixels == fill.first.pixels);
    CHECK_EQ(DarkPixels(text("3 Tr (H) Tj").first), size_t(0));
    CHECK_EQ(DarkPixels(text("7 Tr (H) Tj").first), size_t(0));
    const auto stroke = text("1 Tr 0 0 1 RG (H) Tj");
    CHECK_EQ(stroke.second.glyphOutlines, uint32_t(1));
    size_t blue = 0;
    for (uint32_t p : stroke.first.pixels) blue += (p & 255) > 200 && ((p >> 16) & 255) < 100;
    CHECK(blue > 50 && blue < filled);
    // A sheared or rotated text matrix draws the outline: the same area, within the edges.
    const auto rotated = text("0 1 -1 0 60 30 Tm (H) Tj");
    CHECK_EQ(rotated.second.glyphOutlines, uint32_t(1));
    const size_t turned = DarkPixels(rotated.first);
    CHECK(turned * 100 > filled * 85 && turned * 100 < filled * 115);
    // Scales a little apart, as a page placed by rounded numbers has them, stay in the glyph cache.
    const auto uneven = text("1.0002 0 0 0.9999 10 30 Tm (H) Tj");
    CHECK_EQ(uneven.second.glyphOutlines, uint32_t(0));
    CHECK_EQ(text("1.01 0 0 1 10 30 Tm (H) Tj").second.glyphOutlines, uint32_t(1));
    // Advances: Helvetica's H is 722/1000 em, plus Tc, plus Tw after a space only, times Tz.
    CHECK(text("(HH) Tj").first.pixels == text("(H) Tj 28.88 0 Td (H) Tj").first.pixels);
    CHECK(text("5 Tc (HH) Tj").first.pixels == text("(H) Tj 33.88 0 Td (H) Tj").first.pixels);
    CHECK(text("6 Tw (H H) Tj").first.pixels == text("(H) Tj 46.0 0 Td (H) Tj").first.pixels);  // 28.88 + 11.12 + 6
    CHECK(text("[(H) -500 (H)] TJ").first.pixels == text("(H) Tj 48.88 0 Td (H) Tj").first.pixels);
    CHECK(text("50 Tz (HH) Tj").first.pixels != fill.first.pixels);
}

RGUI_TEST("pdf.render_font_widths") {
    // A Type0 font over DejaVu Sans with a CIDToGIDMap stream, /W in both forms and /DW.
    std::string dejavu;
    const rgui::text::FontEntry* const face = rgui::pdftest::TestFontIndex().Find("DejaVu Sans", 400, false);
    if (!face || !RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(face->path), 1u << 24, dejavu)) {
        std::printf("skip pdf.render_font_widths: DejaVu Sans not found\n");
        return;
    }
    std::string map(8, '\0');
    map[3] = 36;  // CID 1 -> glyph 36 ('A' in DejaVu Sans)
    const std::string pdf = PagePdf(
        "BT /F1 50 Tf 10 30 Td <0001> Tj ET", "<< /Font << /F1 5 0 R >> >>", 100, 100,
        {"<< /Type /Font /Subtype /Type0 /BaseFont /X /Encoding /Identity-H /DescendantFonts [6 0 R] >>",
         "<< /Type /Font /Subtype /CIDFontType2 /BaseFont /X /FontDescriptor 7 0 R /CIDToGIDMap 9 0 R "
         "/DW 300 /W [1 [500 600] 10 20 700] >>",
         "<< /Type /FontDescriptor /FontName /X /FontFile2 8 0 R >>", Stream(dejavu), Stream(map)});
    const auto file = PdfFile::Parse(pdf, nullptr);
    CHECK(file != nullptr);
    if (!file) return;
    rgui::pdf::PageWork work;
    const auto font = rgui::pdf::LoadFont(*file, file->Object(5), nullptr, work);
    CHECK(font->Unsupported().empty());
    CHECK(font->Source() != nullptr);
    RenderStats stats;
    CHECK(DarkPixels(Render(pdf, 100, &stats)) > 300);  // the A
    CHECK(stats.unknown.empty());
    const std::string codes("\x00\x01\x00\x02\x00\x03\x00\x0F\x00\x15\x00", 11);
    std::vector<rgui::pdf::PdfGlyph> glyphs;
    size_t at = 0;
    rgui::pdf::PdfGlyph g;
    while (font->Next(codes, at, g)) glyphs.push_back(g);
    CHECK_EQ(glyphs.size(), size_t(5));  // the odd last byte is dropped
    if (glyphs.size() != 5) return;
    CHECK_EQ(glyphs[0].glyph, uint16_t(36));
    CHECK_EQ(glyphs[1].glyph, uint16_t(0));
    CHECK_EQ(glyphs[0].width, 500.0);
    CHECK_EQ(glyphs[1].width, 600.0);
    CHECK_EQ(glyphs[2].width, 300.0);
    CHECK_EQ(glyphs[3].width, 700.0);
    CHECK_EQ(glyphs[4].width, 300.0);
    CHECK(!glyphs[0].wordSpace);
    // Fonts the renderer does not read say what they are.
    const std::string others = PagePdf("", "<< >>", 100, 100,
                                       {"<< /Type /Font /Subtype /Type9 >>",
                                        "<< /Type /Font /Subtype /Type1 /BaseFont /Symbol >>",
                                        "<< /Type /Font /Subtype /Type0 /Encoding /Identity-H /DescendantFonts [] >>",
                                        "<< /Type /Font /Subtype /TrueType /BaseFont /Arial >>"});
    const auto other = PdfFile::Parse(others, nullptr);
    CHECK(other != nullptr);
    if (!other) return;
    CHECK(rgui::pdf::LoadFont(*other, other->Object(5), nullptr, work)->Unsupported() == "font:Type9");
    CHECK(rgui::pdf::LoadFont(*other, other->Object(6), nullptr, work)->Unsupported() == "font:no-substitute:Symbol");
    CHECK(rgui::pdf::LoadFont(*other, other->Object(7), nullptr, work)->Unsupported() == "font:Type0");
    CHECK(rgui::pdf::LoadFont(*other, other->Object(8), nullptr, work)->Unsupported() == "font:no-substitute:Arial");
}

// On the pages the engine writes letters stand on rows of pixels; in a form, which another program's page is,
// where they are, to the nearest quarter of one: also when the page is moved, and a superscript beside its line.
RGUI_TEST("pdf.render_text_between_rows") {
    if (NoHelvetica("pdf.render_text_between_rows")) return;
    const std::string font = "/Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >>";
    // How much of row `row` from below the darkest of the columns [from, to) covers, in 255ths.
    const auto cover = [](const Image& image, int row, int from, int to) {
        uint32_t least = 255;
        for (int x = from; x < to; x++) {
            least = std::min(least, image.pixels[static_cast<size_t>(99 - row) * 100 + static_cast<size_t>(x)] & 255);
        }
        return 255 - static_cast<int>(least);
    };
    const std::string text = "BT /F1 40 Tf 10 30.1 Td (H) Tj 14.5 Ts (H) Tj ET";
    for (int quarters = -4; quarters <= 4; quarters++) {
        const std::string moved = std::to_string(quarters / 4.0);
        const std::string form = Stream(text, " /Subtype /Form /BBox [-9 -9 109 109] /Matrix [1 0 0 1 0 " + moved +
                                                  "] /Resources << " + font + " >>");
        const Image placed = Render(PagePdf("/F Do", "<< /XObject << /F 5 0 R >> >>", 100, 100, {form}), 100);
        // The feet of the letter and of the one half a pixel and 14 rows above it.
        const auto stands = [&](int feet, int from) {  // `feet`: in quarters
            const int row = feet >> 2, part = feet & 3;
            return std::abs(cover(placed, row, from, from + 28) - 255 * (4 - part) / 4) <= 1 &&
                   cover(placed, row + 1, from, from + 28) == 255 && cover(placed, row - 1, from, from + 28) == 0;
        };
        const bool ok = stands(120 + quarters, 10) && stands(178 + quarters, 39);
        if (!ok) std::printf("  moved by %s\n", moved.c_str());
        CHECK(ok);
        // Written by the engine both stand on rows.
        const Image page = Render(PagePdf("1 0 0 1 0 " + moved + " cm " + text, "<< " + font + " >>"), 100);
        for (int row = 24; row < 34; row++) CHECK(cover(page, row, 10, 38) % 255 == 0);
    }
    // Just short of where the next quarter is nearer the pixel and the quarter are those of one number.
    const auto at = [&](const char* place) {
        const std::string form = Stream("BT /F1 40 Tf " + std::string(place) + " Td (H) Tj ET",
                                        " /Subtype /Form /BBox [0 0 100 100] /Resources << " + font + " >>");
        return Render(PagePdf("/F Do", "<< /XObject << /F 5 0 R >> >>", 100, 100, {form}), 100);
    };
    CHECK(at("19.8749999 30").pixels == at("19.8 30").pixels);
    CHECK(at("20 29.8749999").pixels == at("20 29.8").pixels);
    CHECK(at("19.9 29.9").pixels == at("20 30").pixels);  // the nearest, both ways
    const auto row = [&](const char* place) {
        return Render(PagePdf("BT /F1 40 Tf " + std::string(place) + " Td (H) Tj ET", "<< " + font + " >>", 100, 100), 100);
    };
    CHECK(row("19.9999999 30").pixels == row("19.9 30").pixels);
}

RGUI_TEST("pdf.render_text_downwards") {
    // Glyph 5 is a box 500 wide and 700 high, its origin 500 left of the pen and 880 below it; each glyph
    // goes an em down, and a number of TJ another half of one.
    const std::string fonts = "<< /Font << /F1 5 0 R >> >>";
    const std::vector<std::string> objects = {
        "<< /Type /Font /Subtype /Type0 /Encoding /Identity-V /DescendantFonts [6 0 R] >>",
        "<< /Type /Font /Subtype /CIDFontType2 /FontDescriptor << /FontFile2 7 0 R >> >>", Stream(rgui::fonttest::TrueType(8, {}))};
    const Image image = Render(PagePdf("BT /F1 20 Tf 50 90 Td [<0005> 500 <0005>] TJ ET", fonts, 100, 100, objects), 100);
    for (const int y : {15, 26, 45, 56}) CHECK(Near(At(image, 41, y), {0, 0, 0}) && Near(At(image, 48, y), {0, 0, 0}));
    for (const int y : {12, 29, 35, 42, 59}) CHECK(Near(At(image, 45, y), {255, 255, 255}));
    CHECK(Near(At(image, 38, 20), {255, 255, 255}) && Near(At(image, 52, 20), {255, 255, 255}));
}

RGUI_TEST("pdf.render_forms") {
    // Fm1 fills beyond its BBox (only the box shows) under a /Matrix; Fm2 restores more than it
    // saved; Fm3 draws itself without end.
    const std::string resources = "<< /XObject << /Fm1 5 0 R /Fm2 6 0 R /Fm3 7 0 R >> >>";
    const std::vector<std::string> extra = {
        Stream("0 0 1 rg 0 0 100 100 re f", " /Type /XObject /Subtype /Form /BBox [0 0 10 10] /Matrix [2 0 0 2 0 0]"),
        Stream("Q Q Q 0 1 0 rg", " /Type /XObject /Subtype /Form /BBox [0 0 100 100]"),
        Stream("0 0 0 rg 0 0 1 1 re f /Fm3 Do",
               " /Type /XObject /Subtype /Form /BBox [0 0 100 100] /Resources << /XObject << /Fm3 7 0 R >> >>")};
    RenderStats stats;
    const auto start = std::chrono::steady_clock::now();
    const Image image = Render(PagePdf("q 1 0 0 rg /Fm1 Do /Fm2 Do 50 50 10 10 re f Q 70 70 10 10 re f /Fm3 Do",
                                       resources, 100, 100, extra),
                               100, &stats);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
    CHECK(Near(At(image, 10, 90), {0, 0, 255}));       // in the BBox, scaled by 2
    CHECK(Near(At(image, 30, 70), {255, 255, 255}));   // outside it
    CHECK(Near(At(image, 55, 45), {255, 0, 0}));       // Fm2 could not undo the q nor set the colour
    CHECK(Near(At(image, 75, 25), {0, 0, 0}));         // after Q: black
    CHECK(Has(stats, "form-depth"));
    CHECK_EQ(stats.unknown.size(), size_t(1));
}

RGUI_TEST("pdf.render_malformed") {
    RenderStats stats;
    std::string content = "Q Q 1 0 0 rg 0 0 re f (abc) 0 0 1 1 re f /N cm [1 2] w 0 0 m 50 l S h h n W* ";
    for (int i = 0; i < 80; i++) content += "q 2 0 0 2 0 0 cm ";
    content += "0 1 0 rg Q ";
    for (int i = 0; i < 79; i++) content += "Q ";
    content += "BT /NoFont 12 Tf (x) Tj (y) ' 1 2 (z) \" [(a) 5 /n] TJ ET 12 xyz 10 10 20 20 re f "
               "0 0 1 rg 1 2 3 sc /Pattern cs /P1 scn 70 70 20 20 re f d0 d0 EMC BX EX";
    const Image image = Render(PagePdf(content), 100, &stats);
    // Everything before the valid fill came to nothing and the q/Q nesting (past the 64 kept
    // saves) balanced out: the square is at its place and size, in the red set before the nest.
    CHECK(Near(At(image, 20, 80), {255, 0, 0}));
    CHECK(Near(At(image, 5, 95), {255, 255, 255}));
    CHECK(Near(At(image, 35, 75), {255, 255, 255}));
    CHECK(Near(At(image, 80, 20), {255, 255, 255}));  // a pattern colour paints nothing
    CHECK(Has(stats, "font:missing"));
    CHECK(Has(stats, "op:xyz"));
    CHECK(Has(stats, "pattern:missing"));
    CHECK_EQ(std::count(stats.unknown.begin(), stats.unknown.end(), std::string("op:xyz")), 1);
    // Unreadable content is a white page with the reason.
    RenderStats filtered;
    const Image blank = Render(MakePdf({"<< /Type /Catalog /Pages 2 0 R >>",
                                        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                                        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] /Contents 4 0 R >>",
                                        Stream("x", " /Filter /LZWDecode")}),
                               10, &filtered);
    CHECK(Has(filtered, "filter:LZWDecode"));
    CHECK(std::all_of(blank.pixels.begin(), blank.pixels.end(), [](uint32_t p) { return p == 0xFFFFFFFFu; }));
    // Images that do not decode are left out and named.
    RenderStats images;
    Render(PagePdf("/A Do /B Do /C Do /A Do", "<< /XObject << /A 5 0 R /B 6 0 R /C 7 0 R >> >>", 100, 100,
                   {Stream("x", " /Subtype /Image /Width 1 /Height 1 /ColorSpace /DeviceRGB /BitsPerComponent 8 "
                                "/Filter /Nothing"),
                    Stream("xyz", " /Subtype /Image /Width 9 /Height 9 /ColorSpace /DeviceRGB /BitsPerComponent 8 "
                                  "/Filter /FlateDecode"),
                    Stream("xyz", " /Subtype /Image /Width 1 /Height 1 /ColorSpace /Indexed /BitsPerComponent 8")}),
           100, &images);
    CHECK(Has(images, "image:filter:Nothing"));
    CHECK(Has(images, "image:damaged"));
    CHECK(Has(images, "image:colorspace:Indexed"));
    CHECK_EQ(images.unknown.size(), size_t(3));
    CHECK_EQ(images.images, uint32_t(0));
}

namespace {

std::string TesterPdf(TinyPdf::PdfOptions options = {}) {
    const std::string path = std::string(rgui::test::SourceDir()) + "/external/rayomd/tester.md";
    std::string markdown;
    CHECK(RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(path), 1u << 24, markdown));
    options.sourcePath = path;
    const std::string pdf = rgui::pdftest::BuildPreview(markdown, options);
    CHECK(!pdf.empty());
    return pdf;
}

} // namespace

RGUI_TEST("pdf.render_tester") {
    if (NoHelvetica("pdf.render_tester")) return;
    const std::string pdf = TesterPdf();
    const auto file = PdfFile::Parse(pdf, nullptr);
    CHECK(file != nullptr);
    if (!file) return;
    std::vector<Image> pages(static_cast<size_t>(file->PageCount()));
    for (int page = 0; page < file->PageCount(); page++) {
        RenderStats stats;
        CHECK(RenderPage(*file, page, 300, pages[static_cast<size_t>(page)], &stats, TestEnvironment()));
        CHECK(stats.unknown.empty());
        for (const std::string& what : stats.unknown) std::printf("page %d: %s\n", page + 1, what.c_str());
        // Every page has text, and ink: pixels that are not white.
        const Image& image = pages[static_cast<size_t>(page)];
        const size_t ink = static_cast<size_t>(
            std::count_if(image.pixels.begin(), image.pixels.end(), [](uint32_t p) { return p != 0xFFFFFFFFu; }));
        CHECK(stats.glyphs > 50);
        CHECK(ink > 1000);
    }
    // Three threads at once, each rendering every page: the same pixels.
    std::vector<int> same(3, 0);
    std::vector<std::thread> threads;
    for (int t = 0; t < 3; t++) {
        threads.emplace_back([&, t] {
            for (int page = file->PageCount() - 1; page >= 0; page--) {
                Image image;
                RenderPage(*file, page, 300, image, nullptr, TestEnvironment());
                same[static_cast<size_t>(t)] += image.pixels == pages[static_cast<size_t>(page)].pixels;
            }
        });
    }
    for (std::thread& thread : threads) thread.join();
    for (int n : same) CHECK_EQ(n, file->PageCount());
}

namespace {

// How rows [top, top + band.height) of `whole` and `band` differ: the largest channel difference
// and the pixels that differ at all.
struct BandDiff {
    int largest = 0;
    size_t pixels = 0;
};

BandDiff CompareRows(const Image& whole, int top, const Image& band) {
    BandDiff diff;
    for (int y = 0; y < band.height; y++) {
        const uint32_t* a = whole.pixels.data() + static_cast<size_t>(top + y) * static_cast<size_t>(whole.width);
        const uint32_t* b = band.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(band.width);
        for (int x = 0; x < band.width; x++) {
            if (a[x] == b[x]) continue;
            diff.pixels++;
            for (int shift = 0; shift < 32; shift += 8) {
                diff.largest = std::max(diff.largest, std::abs(static_cast<int>((a[x] >> shift) & 255) -
                                                               static_cast<int>((b[x] >> shift) & 255)));
            }
        }
    }
    return diff;
}

bool HasInk(const Image& image) {
    return std::any_of(image.pixels.begin(), image.pixels.end(), [](uint32_t p) { return p != 0xFFFFFFFFu; });
}

} // namespace

// One long page (595 x 14,400 pt, the engine's tallest) drawn in bands of rows: the pixels of
// the whole page where it can be drawn whole, and bands that meet with no seam where it cannot.
RGUI_TEST("pdf.render_strips") {
    using rgui::pdf::RenderHeight;
    using rgui::pdf::RenderPageRows;
    if (NoHelvetica("pdf.render_strips")) return;
    TinyPdf::PdfOptions options;
    options.pageSize = {595.0, 14400.0};
    options.sourcePath = rgui::pdftest::TesterMarkdownPath();
    const auto file = PdfFile::Parse(rgui::pdftest::BuildPreview(rgui::pdftest::LongMarkdown(8), options), nullptr);
    CHECK(file != nullptr);
    if (!file) return;
    CHECK_EQ(file->PageMediaBox(0).Height(), 14400.0);
    const auto& env = TestEnvironment();

    // At the preview's 1,200 px the page is 29,042 rows: too tall to draw whole.
    CHECK_EQ(RenderHeight(595, 14400, 1200), 29042);
    Image image;
    CHECK(!RenderPage(*file, 0, 1200, image, nullptr, env));

    // At 600 px (14,521 rows) it can be: every band of 2,048 rows is the whole page's rows. The
    // bands share an index: the first reads every glyph, the others pass over the groups outside
    // them and get the pixels of a band that reads them all.
    Image whole;
    RenderStats wholeStats;
    CHECK(RenderPage(*file, 0, 600, whole, &wholeStats, env));
    CHECK(wholeStats.unknown.empty());
    CHECK_EQ(whole.height, RenderHeight(595, 14400, 600));
    rgui::pdf::BandIndex index;
    size_t differing = 0;
    int largest = 0;
    for (int top = 0; top < whole.height; top += 2048) {
        Image band, plain;
        RenderStats stats;
        const int rows = std::min(2048, whole.height - top);
        CHECK(RenderPageRows(*file, 0, 600, top, rows, band, &stats, env, &index));
        CHECK(stats.unknown.empty());
        CHECK_EQ(band.width, 600);
        CHECK_EQ(band.height, rows);
        CHECK(top == 0 ? stats.glyphs == wholeStats.glyphs : stats.glyphs * 2 < wholeStats.glyphs);
        CHECK(RenderPageRows(*file, 0, 600, top, rows, plain, nullptr, env));
        CHECK(band.pixels == plain.pixels);
        const BandDiff diff = CompareRows(whole, top, band);
        differing += diff.pixels;
        largest = std::max(largest, diff.largest);
    }
    std::printf("bands of a 600 x %d page: %zu of %zu pixels differ from the whole page's, by at most %d; "
                "index %zu bytes\n",
                whole.height, differing, whole.pixels.size(), largest, index.Bytes());
    CHECK(largest <= 2);
    CHECK(differing * 10000 <= whole.pixels.size());
    CHECK(index.Bytes() > 0);

    // At 1,200 px: every strip of 2,048 rows draws, with the index of 600 px as without one; one
    // across the boundary of two others gives their rows (no seam), and a band of the whole
    // page's height is refused.
    const int height = RenderHeight(595, 14400, 1200);
    std::vector<Image> strips;
    int inked = 0;
    double slowest = 0;
    for (int top = 0; top < height; top += 2048) {
        strips.emplace_back();
        const auto start = std::chrono::steady_clock::now();
        CHECK(RenderPageRows(*file, 0, 1200, top, std::min(2048, height - top), strips.back(), nullptr, env, &index));
        slowest = std::max(slowest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        inked += HasInk(strips.back());
        Image plain;
        CHECK(RenderPageRows(*file, 0, 1200, top, std::min(2048, height - top), plain, nullptr, env));
        CHECK(strips.back().pixels == plain.pixels);
    }
    std::printf("1200 x %d page: %zu strips, %d with ink, slowest %.1f ms\n", height, strips.size(), inked, slowest);
    CHECK_EQ(strips.size(), size_t(15));
    CHECK(inked >= 12);
    for (int boundary = 2048; boundary < height; boundary += 3 * 2048) {
        Image across;
        CHECK(RenderPageRows(*file, 0, 1200, boundary - 512, 1024, across, nullptr, env, &index));
        const size_t k = static_cast<size_t>(boundary / 2048);
        Image above, below;
        above.width = below.width = 1200;
        above.height = below.height = 512;
        above.pixels.assign(across.pixels.begin(), across.pixels.begin() + 512 * 1200);
        below.pixels.assign(across.pixels.begin() + 512 * 1200, across.pixels.end());
        const BandDiff top = CompareRows(strips[k - 1], 2048 - 512, above);
        const BandDiff bottom = CompareRows(strips[k], 0, below);
        CHECK(top.largest <= 2 && bottom.largest <= 2);
        CHECK(HasInk(across));
    }
    CHECK(!RenderPageRows(*file, 0, 1200, 0, height, image, nullptr, env));

    // A page under the threshold: its one band is RenderPage's image, byte for byte.
    const auto a4 = PdfFile::Parse(TesterPdf(), nullptr);
    CHECK(a4 != nullptr);
    if (!a4) return;
    Image page, band;
    CHECK(RenderPage(*a4, 0, 1200, page, nullptr, env));
    CHECK(RenderPageRows(*a4, 0, 1200, 0, page.height, band, nullptr, env));
    CHECK(band.pixels == page.pixels);
    // Bands outside the page are refused and leave the image alone.
    image.width = 7;
    CHECK(!RenderPageRows(*a4, 0, 1200, -1, 10, image, nullptr, env));
    CHECK(!RenderPageRows(*a4, 0, 1200, page.height, 1, image, nullptr, env));
    CHECK(!RenderPageRows(*a4, 0, 1200, page.height - 5, 6, image, nullptr, env));
    CHECK(!RenderPageRows(*a4, 0, 1200, 0, 0, image, nullptr, env));
    CHECK(!RenderPageRows(*a4, a4->PageCount(), 1200, 0, 1, image, nullptr, env));
    CHECK_EQ(image.width, 7);
    CHECK_EQ(RenderHeight(595, 1e9, 1200), 0);
    CHECK_EQ(RenderHeight(0, 842, 1200), 0);
    CHECK_EQ(RenderHeight(595, 842, rgui::pdf::kMaxRenderSide + 1), 0);
}

// An image wholly outside a band is not decoded for it.
RGUI_TEST("pdf.render_strips_images") {
    using rgui::pdf::RenderPageRows;
    const std::string gray(16 * 16, '\x40');
    const std::string pdf = PagePdf("q 100 0 0 100 0 0 cm /I Do Q", "<< /XObject << /I 5 0 R >> >>", 100, 4000,
                                    {Stream(gray, " /Type /XObject /Subtype /Image /Width 16 /Height 16 "
                                                  "/ColorSpace /DeviceGray /BitsPerComponent 8")});
    const auto file = PdfFile::Parse(pdf, nullptr);
    CHECK(file != nullptr);
    if (!file) return;
    rgui::pdf::ImageCache images;
    rgui::pdf::FontCache fonts;
    const rgui::pdf::RenderEnvironment env{&rgui::pdftest::TestFontIndex(), &images, &fonts};
    Image band;
    RenderStats stats;
    CHECK(RenderPageRows(*file, 0, 100, 0, 2048, band, &stats, env));
    CHECK_EQ(stats.images, uint32_t(0));
    CHECK_EQ(stats.decoded, uint64_t(0));
    CHECK_EQ(images.Count(), size_t(0));
    CHECK(!HasInk(band));
    CHECK(RenderPageRows(*file, 0, 100, 3900, 100, band, &stats, env));
    CHECK_EQ(stats.images, uint32_t(1));
    CHECK(Near(At(band, 50, 50), {64, 64, 64}));
}

// The groups a BandIndex passes over: a band with the index has the pixels of one without, for
// groups that draw past their points (a thick stroke, glyph boxes, an image), nest, leave a path
// or text matrices behind (never passed over), and a shading (anywhere).
RGUI_TEST("pdf.render_strips_index") {
    using rgui::pdf::RenderPageRows;
    if (NoHelvetica("pdf.render_strips_index")) return;
    const std::string content =
        "q 0 0 1 rg 10 3990 80 5 re f Q\n"
        "q 1 0 0 RG 40 w 10 3000 m 90 3000 l S Q\n"
        "q 0 g BT /F1 60 Tf 10 2600 Td (Hg) Tj ET Q\n"
        "q 10 2000 m 90 2000 l Q 0 0 1 RG 2 w S\n"
        "q 1 0 0 1 0 1500 cm q 0 1 0 rg 0 0 100 10 re f Q 0 0 1 rg 0 20 100 10 re f Q\n"
        "q BT /F1 30 Tf 10 1200 Td (A) Tj Q (B) Tj ET\n"
        "BT /F1 30 Tf 10 1000 Td (C) Tj ET q (D) Tj Q\n"
        "q 100 0 0 100 0 500 cm /I Do Q\n"
        "q 0 0 100 300 re W n /S sh Q\n"
        "q 0 0 1 rg 0 100 100 10 re f Q\n";
    // Rules down the page, 100 points apart.
    std::string rules;
    for (int y = 50; y < 4000; y += 100) rules += "q 0.5 g 10 " + std::to_string(y) + " 80 4 re f Q\n";
    const std::string gray(16 * 16, '\x40');
    const std::string pdf =
        PagePdf(content + rules,
                "<< /XObject << /I 5 0 R >> /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> "
                "/Shading << /S << /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 0 300] "
                "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >> >> >>",
                100, 4000,
                {Stream(gray, " /Type /XObject /Subtype /Image /Width 16 /Height 16 "
                              "/ColorSpace /DeviceGray /BitsPerComponent 8")});
    const auto file = PdfFile::Parse(pdf, nullptr);
    CHECK(file != nullptr);
    if (!file) return;
    const auto& env = TestEnvironment();
    for (const int width : {100, 250}) {
        rgui::pdf::BandIndex index;
        const int height = rgui::pdf::RenderHeight(100, 4000, width);
        uint32_t operators = 0, plainOperators = 0;
        for (const int rows : {37, 500}) {
            for (int top = 0; top < height; top += rows) {
                Image band, plain;
                RenderStats stats, plainStats;
                const int n = std::min(rows, height - top);
                CHECK(RenderPageRows(*file, 0, width, top, n, band, &stats, env, &index));
                CHECK(RenderPageRows(*file, 0, width, top, n, plain, &plainStats, env));
                CHECK(band.pixels == plain.pixels);
                operators += stats.operators;
                plainOperators += plainStats.operators;
            }
        }
        // The index passed over most groups.
        CHECK(operators * 3 < plainOperators);
    }
}

namespace {

struct Random {
    uint64_t state;
    uint64_t Next() {
        uint64_t z = (state += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    size_t Below(size_t n) { return n ? static_cast<size_t>(Next() % n) : 0; }
};

} // namespace

RGUI_TEST("pdf.render_hardening") {
    const std::string pdf = TesterPdf();
    const auto original = PdfFile::Parse(pdf, nullptr);
    CHECK(original != nullptr);
    if (!original) return;
    // The byte ranges of the page contents, to render the page a mutation hits.
    std::vector<std::pair<size_t, size_t>> contents;
    for (int page = 0; page < original->PageCount(); page++) {
        std::string_view content;
        CHECK(original->PageContent(page, content, nullptr));
        const size_t begin = static_cast<size_t>(content.data() - original->Bytes().data());
        contents.push_back({begin, begin + content.size()});
    }
    // Positions in content streams, in font programs and other streams, and anywhere.
    std::vector<size_t> streams;
    for (size_t at = pdf.find("stream\n"); at != std::string::npos; at = pdf.find("stream\n", at + 1)) {
        streams.push_back(at + 7);
    }
    static const char kBytes[] = "()<>[]{}/%\\ \n\r0123456789.-+qQcmreWnfSBTjJdDo#";
    Random random{0x7e57ab1eull};
    // Caches of their own: mutated fonts and images must not fill the shared ones.
    rgui::pdf::ImageCache images(16u << 20);
    rgui::pdf::FontCache fonts(8u << 20);
    const rgui::pdf::RenderEnvironment environment{&rgui::pdftest::TestFontIndex(), &images, &fonts};
    double slowest = 0;
    int rendered = 0;
    constexpr int kMutations = static_cast<int>(10000 / rgui::test::kSlow);
    for (int i = 0; i < kMutations; i++) {
        size_t at = 0;
        switch (i % 4) {
            case 0:
            case 1: {
                const auto& range = contents[random.Below(contents.size())];
                at = range.first + random.Below(range.second - range.first);
                break;
            }
            case 2: at = streams[random.Below(streams.size())] + random.Below(2000); break;
            default: at = random.Below(pdf.size()); break;
        }
        at = std::min(at, pdf.size() - 1);
        std::string mutated = pdf;
        for (int k = 0; k < 1 + static_cast<int>(random.Below(3)); k++) {
            const size_t where = std::min(pdf.size() - 1, at + random.Below(16));
            mutated[where] = random.Below(4) == 0 ? static_cast<char>(random.Below(256))
                                                  : kBytes[random.Below(sizeof kBytes - 1)];
        }
        const auto start = std::chrono::steady_clock::now();
        const auto file = PdfFile::Parse(std::move(mutated), nullptr);
        if (!file) continue;
        int page = 0;
        for (size_t p = 0; p < contents.size(); p++) {
            if (at >= contents[p].first && at < contents[p].second) page = static_cast<int>(p);
        }
        if (page >= file->PageCount()) page = 0;
        Image image;
        RenderStats stats;
        if (RenderPage(*file, page, 64, image, &stats, environment)) rendered++;
        slowest = std::max(slowest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    std::printf("render hardening: %d mutations, %d rendered; slowest %.2f ms\n", kMutations, rendered, slowest);
    CHECK(rendered > kMutations / 2);
    CHECK(slowest < 2000.0);
}
