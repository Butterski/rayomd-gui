// SPDX-License-Identifier: Apache-2.0
// Type 3 glyphs, tiling patterns and text as a clip against pixels worked out by hand, what they leave of the
// state around them, bands of a page with them, and what hostile ones may cost.
#include "runner.h"

#include "pdf_testing.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

namespace {

using rgui::gfx::Image;
using rgui::pdf::PdfFile;
using rgui::pdf::RenderStats;
using rgui::pdftest::NoHelvetica;
using rgui::pdftest::PagePdf;
using rgui::pdftest::Stream;
using rgui::pdftest::TestEnvironment;

// A page of 100 x 100 points at `width` pixels; objects from 5 on are `extra`.
Image Page(const std::string& content, const std::string& resources, const std::vector<std::string>& extra = {},
           const std::string& unknown = "", int width = 100) {
    Image image;
    RenderStats stats;
    const auto file = PdfFile::Parse(PagePdf(content, resources, 100, 100, extra), nullptr);
    CHECK(file != nullptr);
    if (file) CHECK(rgui::pdf::RenderPage(*file, 0, width, image, &stats, TestEnvironment()));
    std::string names;
    for (const std::string& what : stats.unknown) names += what + " ";
    CHECK_EQ(names, unknown);
    return image;
}

// The pixel whose centre is at (x + 0.5, y + 0.5) pixels from the page's lower left corner.
uint32_t At(const Image& image, int x, int y) {
    const size_t row = static_cast<size_t>(image.height - 1 - y);
    return image.pixels[row * static_cast<size_t>(image.width) + static_cast<size_t>(x)] & 0xFFFFFF;
}

bool Near(uint32_t a, uint32_t b, int most = 2) {
    for (int shift = 0; shift < 24; shift += 8) {
        if (std::abs(static_cast<int>(a >> shift & 255) - static_cast<int>(b >> shift & 255)) > most) {
            std::printf("  colour %06x, expected %06x\n", a, b);
            return false;
        }
    }
    return true;
}

// The largest difference of two pictures' channels.
int Apart(const Image& a, const Image& b) {
    if (a.pixels.size() != b.pixels.size()) return 256;
    int most = 0;
    for (size_t i = 0; i < a.pixels.size(); i++) {
        for (int shift = 0; shift < 24; shift += 8) {
            most = std::max(most, std::abs(static_cast<int>(a.pixels[i] >> shift & 255) -
                                           static_cast<int>(b.pixels[i] >> shift & 255)));
        }
    }
    return most;
}

// A font of 1,000 units whose codes a, b, ... are the objects from 6 on; itself object 5.
std::string Font(int glyphs, const std::string& entries = "/FontBBox [0 0 1000 1000]") {
    std::string procs, names, widths;
    for (int i = 0; i < glyphs; i++) {
        const std::string name(1, static_cast<char>('a' + i));
        procs += "/" + name + " " + std::to_string(6 + i) + " 0 R ";
        names += "/" + name + " ";
        widths += "1000 ";
    }
    return "<< /Type /Font /Subtype /Type3 /FontMatrix [0.001 0 0 0.001 0 0] /FirstChar 97 /Widths [" + widths +
           "] /Encoding << /Differences [97 " + names + "] >> /CharProcs << " + procs + ">> " + entries + " >>";
}
const char kFont[] = "<< /Font << /T 5 0 R >> /ExtGState << /H << /ca 0.5 >> /M << /BM /Multiply >> >> >>";

// The page's object 5 as a pattern: `cell` with `entries`.
std::string Cell(const std::string& cell, const std::string& entries) {
    return Stream(cell, " /PatternType 1 /TilingType 1 " + entries);
}
const char kTint[] = "<< /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >>";
const char kPattern[] = "<< /Pattern << /P 5 0 R >> /ColorSpace << /U [/Pattern /DeviceRGB] >> "
                        "/ExtGState << /H << /ca 0.5 >> >> >>";

} // namespace

RGUI_TEST("pdf.type3_glyphs") {
    const std::string square = Stream("1000 0 0 0 1000 1000 d1 1 0 0 rg 0 0 1000 1000 re f");
    const std::string lower = Stream("1000 0 d0 0 0 1000 500 re f 0 1 0 rg 0 500 1000 500 re f");
    // One takes the text's colour whatever it sets; the other's own colours stand beside it.
    Image image = Page("0 0 1 rg BT /T 20 Tf 10 10 Td (ab) Tj ET", kFont, {Font(2), square, lower});
    CHECK(At(image, 10, 10) == 0x0000FF && At(image, 29, 29) == 0x0000FF && At(image, 9, 20) == 0xFFFFFF);
    CHECK(At(image, 40, 15) == 0x0000FF && At(image, 40, 25) == 0x00FF00 && At(image, 50, 15) == 0xFFFFFF);
    // The same glyphs in another colour, from where they are kept: each asks for its own.
    image = Page("1 0 0 rg BT /T 20 Tf 10 10 Td (ab) Tj 0 40 Td 0 g (ab) Tj ET", kFont, {Font(2), square, lower});
    CHECK(At(image, 20, 20) == 0xFF0000 && At(image, 40, 15) == 0xFF0000 && At(image, 40, 25) == 0x00FF00);
    CHECK(At(image, 20, 60) == 0 && At(image, 40, 55) == 0 && At(image, 40, 65) == 0x00FF00);
    // Opacity, a mode, a pattern as the ink; of the rendering modes only the one for text that is not seen counts.
    image = Page("0 0 1 rg BT 3 Tr /T 20 Tf 10 10 Td (ab) Tj 0 Tr (a) Tj ET", kFont, {Font(2), square, lower});
    CHECK(At(image, 20, 20) == 0xFFFFFF && At(image, 40, 15) == 0xFFFFFF && At(image, 60, 20) == 0x0000FF);
    image = Page("/H gs 1 0 0 rg BT 1 Tr /T 20 Tf 10 10 Td (ab) Tj ET", kFont, {Font(2), square, lower});
    CHECK(Near(At(image, 20, 20), 0xFF8080) && Near(At(image, 40, 15), 0xFF8080) && Near(At(image, 40, 25), 0x80FF80));
    image = Page("1 1 0 rg 0 0 100 100 re f /M gs 0 1 1 rg BT /T 20 Tf 10 10 Td (ab) Tj ET", kFont, {Font(2), square, lower});
    CHECK(At(image, 20, 20) == 0x00FF00 && At(image, 40, 25) == 0x00FF00 && At(image, 60, 25) == 0xFFFF00);
    const std::string ramp = "/Pattern << /P << /PatternType 2 /Shading << /ShadingType 2 /ColorSpace /DeviceGray "
                             "/Coords [0 0 100 0] /Function << /FunctionType 2 /Domain [0 1] /N 1 >> >> >> >>";
    image = Page("/Pattern cs /P scn BT /T 20 Tf 10 10 Td (ab) Tj ET", "<< /Font << /T 5 0 R >> " + ramp + " >>",
                 {Font(2), square, lower});
    CHECK(Near(At(image, 20, 20), 0x343434) && Near(At(image, 40, 15), 0x676767) && At(image, 40, 25) == 0x00FF00);
    // Turned, and larger than is kept: run where they stand, with the same result.
    image = Page("0 0 1 rg BT /T 1 Tf 0 20 -20 0 40 10 Tm (ab) Tj ET", kFont, {Font(2), square, lower});
    CHECK(At(image, 25, 20) == 0x0000FF && At(image, 35, 40) == 0x0000FF && At(image, 25, 40) == 0x00FF00);
    image = Page("0 0 1 rg BT /T 20 Tf 10 10 Td (ab) Tj ET", kFont, {Font(2), square, lower}, "", 4000);
    CHECK(At(image, 600, 600) == 0x0000FF && At(image, 1400, 700) == 0x0000FF && At(image, 1400, 1000) == 0x00FF00);
    // What the text has as a whole is not on each of a glyph's parts as well; one that says nothing of its box
    // may be anywhere.
    const std::string layers = Stream("1000 0 d0 0.5 g 0 0 1000 1000 re f 0 0 1000 1000 re f 9000 0 1000 1000 re f");
    for (const char* const matrix : {"0 20 -20 0 40 10", "20 0 0 20 20 10"}) {
        for (const char* const box : {"/FontBBox [0 0 0 0]", "/FontBBox [0 0 10000 1000]"}) {
            image = Page("1 1 0 rg 0 0 100 100 re f /M gs BT /T 1 Tf " + std::string(matrix) + " Tm (a) Tj ET", kFont,
                         {Font(1, box), layers});
            CHECK(Near(At(image, 30, 20), 0x808000));
        }
    }
    image = Page("/M gs BT /T 1 Tf 9 0 0 9 1 10 Tm (a) Tj ET", kFont, {Font(1, "/FontBBox [0 0 0 0]"), layers});
    CHECK(Near(At(image, 88, 15), 0x808080));
    // Their advances: /Widths, spacings, TJ. Resources: the font's, else the page's.
    image = Page("BT /T 10 Tf 5 Tc 10 10 Td [(a) -1000 (a)] TJ ET", kFont, {Font(1), square});
    CHECK(At(image, 15, 15) == 0 && At(image, 30, 15) == 0xFFFFFF && At(image, 36, 15) == 0 && At(image, 46, 15) == 0xFFFFFF);
    const std::string half = Stream("1000 0 d0 /H gs 0 0 1000 1000 re f");
    CHECK(Near(At(Page("BT /T 20 Tf 10 10 Td (a) Tj ET", kFont, {Font(1), half}), 20, 20), 0x808080));
    const std::string own = "/FontBBox [0 0 1000 1000] /Resources << /ExtGState << /H << /ca 0.2 >> >> >>";
    CHECK(Near(At(Page("BT /T 20 Tf 10 10 Td (a) Tj ET", kFont, {Font(1, own), half}), 20, 20), 0xCCCCCC));
    // A box that is too small, empty or missing cuts nothing.
    for (const char* const box : {"100 100 300 300", "0 0 0 0", "900 900 100 100"}) {
        const std::string wrong = Stream("1000 0 " + std::string(box) + " d1 0 0 1000 1000 re f");
        for (const char* const fontBox : {"/FontBBox [0 0 0 0]", "", "/FontBBox [0 0 400 400]"}) {
            image = Page("BT /T 20 Tf 10 10 Td (a) Tj ET", kFont, {Font(1, fontBox), wrong});
            CHECK(At(image, 10, 10) == 0 && At(image, 29, 29) == 0);
        }
    }
    // One without colours strokes in the ink of letters too; a pattern of the font's lies in the glyph's space.
    const std::string bars = Stream("1000 0 0 0 1000 1000 d1 300 w 0 500 m 1000 500 l S");
    for (const char* const matrix : {"20 0 0 20 10 10", "0 20 -20 0 30 10"}) {
        image = Page("0 0 1 rg 1 0 0 RG BT /T 1 Tf " + std::string(matrix) + " Tm (a) Tj ET", kFont, {Font(1), bars});
        CHECK(At(image, 20, 20) == 0x0000FF);
        const std::string halves = "/FontBBox [0 0 1000 1000] /Resources << /Pattern << /P 7 0 R >> >>";
        image = Page("BT /T 1 Tf " + std::string(matrix) + " Tm (a) Tj ET", kFont,
                     {Font(1, halves), Stream("1000 0 d0 /Pattern cs /P scn 0 0 1000 1000 re f"),
                      Cell("1 0 0 rg 0 0 500 1000 re f 0 0 1 rg 500 0 500 1000 re f", "/PaintType 1 /BBox [0 0 1000 1000]")});
        const bool turned = matrix[0] == '0';
        CHECK(At(image, 13, turned ? 13 : 20) == 0xFF0000 && At(image, turned ? 13 : 27, 27) == 0x0000FF);
    }
    // One with colours that sets none for its strokes takes the text's, whichever it was kept with.
    const std::string line = Stream("1000 0 d0 300 w 0 500 m 1000 500 l S");
    image = Page("BT /T 20 Tf 10 10 Td 1 0 0 RG (a) Tj 40 0 Td 0 0 1 RG (a) Tj ET", kFont, {Font(1), line});
    CHECK(At(image, 20, 20) == 0xFF0000 && At(image, 60, 20) == 0x0000FF);
    // An ink that leaves no mark leaves none where a glyph sets no colour of its own.
    image = Page("/N cs 1 scn BT /T 20 Tf 10 10 Td (ab) Tj ET",
                 "<< /Font << /T 5 0 R >> /ColorSpace << /N [/Separation /None /DeviceGray " + std::string(kTint) + "] >> >>",
                 {Font(2), square, lower});
    CHECK(At(image, 20, 20) == 0xFFFFFF && At(image, 40, 15) == 0xFFFFFF && At(image, 40, 25) == 0x00FF00);
    image = Page("/N CS 1 SCN BT /T 20 Tf 10 10 Td (a) Tj ET",
                 "<< /Font << /T 5 0 R >> /ColorSpace << /N [/Separation /None /DeviceGray " + std::string(kTint) + "] >> >>",
                 {Font(1), line});
    CHECK(At(image, 20, 20) == 0xFFFFFF);
    // One that shows itself comes to an end; no glyph is none.
    const std::string itself = Stream("1000 0 d0 0 0 500 500 re f BT /T 500 Tf 500 500 Td (a) Tj ET");
    image = Page("BT /T 20 Tf 10 10 Td (az) Tj ET", kFont, {Font(1), itself}, "form-depth ");
    CHECK(At(image, 15, 15) == 0 && At(image, 28, 12) == 0xFFFFFF);
}

// Glyphs that are pictures: a bitmap font's stencils, and the images of a font of coloured emoji.
RGUI_TEST("pdf.type3_images") {
    const std::string resources = "/FontBBox [0 0 1000 1000] /Resources << /XObject << /E 9 0 R >> /ColorSpace << /P "
                                  "[/Indexed /DeviceRGB 1 <0000FFFF0000>] >> >>";
    const auto glyph = [](const std::string& start, const std::string& image) {
        return Stream(start + " q 1000 0 0 1000 0 0 cm " + image + " Q");
    };
    const std::vector<std::string> extra = {
        Font(3, resources),
        glyph("1000 0 0 0 1000 1000 d1", "BI /IM true /W 8 /H 1 ID \x0F EI"),     // the left half in the text's colour
        glyph("1000 0 d0", "BI /W 8 /H 1 /CS /P /BPC 1 ID \x0F EI"),             // blue, then red
        glyph("1000 0 d0", "/E Do"),                                             // the same, its lower half not there
        Stream("\x0F\x0F", " /Subtype /Image /Width 8 /Height 2 /BitsPerComponent 1 /ColorSpace [/Indexed /DeviceRGB 1 "
                           "<0000FFFF0000>] /SMask 10 0 R"),
        Stream(std::string("\xFF\0", 2), " /Subtype /Image /Width 1 /Height 2 /BitsPerComponent 8 /ColorSpace /DeviceGray")};
    // At once, from where they are kept in another colour, and too large to be kept.
    for (const int scale : {1, 40}) {
        const Image image = Page("0 1 0 rg BT /T 20 Tf 10 10 Td (abc) Tj 0 40 Td 0.5 g (abc) Tj ET", kFont, extra, "", 100 * scale);
        const auto at = [&](int x, int y) { return At(image, x * scale + scale / 2, y * scale + scale / 2); };
        CHECK(at(14, 20) == 0x00FF00 && at(26, 20) == 0xFFFFFF && at(14, 60) == 0x808080 && at(26, 60) == 0xFFFFFF);
        for (const int y : {0, 40}) {
            CHECK(at(34, y + 20) == 0x0000FF && at(46, y + 20) == 0xFF0000);
            CHECK(at(54, y + 26) == 0x0000FF && at(66, y + 26) == 0xFF0000 && at(54, y + 13) == 0xFFFFFF);
        }
    }
    // Through a mode as one picture.
    const Image image = Page("1 1 0 rg 0 0 100 100 re f /M gs 0 1 1 rg BT /T 20 Tf 10 10 Td (abc) Tj ET", kFont, extra);
    CHECK(At(image, 14, 20) == 0x00FF00 && At(image, 26, 20) == 0xFFFF00);
    CHECK(At(image, 34, 20) == 0 && At(image, 46, 20) == 0xFF0000 && At(image, 54, 26) == 0 && At(image, 54, 13) == 0xFFFF00);
}

// A glyph is kept for every page: not one that was drawn for the place it was first shown at.
RGUI_TEST("pdf.type3_kept") {
    const auto form = [](const std::string& content, const std::string& resources) {
        return Stream(content, " /Subtype /Form /BBox [0 0 1000 1000] /Resources << " + resources + " >>");
    };
    const std::string text = "BT /T 20 Tf 10 10 Td (a) Tj ET", font = "/Font << /T 5 0 R >> ";
    // A font without resources takes those of the content that shows it: here two forms', there another page's.
    const std::string names = Stream("1000 0 d0 /X Do"), red = form("1 0 0 rg 0 0 1000 1000 re f", ""),
                      blue = form("0 0 1 rg 0 0 1000 1000 re f", "");
    Image image = Page("/F Do 1 0 0 1 40 0 cm /G Do", "<< /XObject << /F 7 0 R /G 8 0 R >> >>",
                       {Font(1), names, form(text, font + "/XObject << /X 9 0 R >>"),
                        form(text, font + "/XObject << /X 10 0 R >>"), red, blue});
    CHECK(At(image, 20, 20) == 0xFF0000 && At(image, 60, 20) == 0x0000FF);
    image = Page(text, "<< " + font + "/XObject << /X 7 0 R >> >>", {Font(1), names, blue});
    CHECK(At(image, 20, 20) == 0x0000FF);
    // A glyph within it, made meanwhile, says nothing of what it took itself.
    const std::string holds = Stream("1000 0 d0 /X Do BT /T 100 Tf (b) Tj ET"), dot = Stream("1000 0 0 0 9 9 d1 0 0 9 9 re f");
    Page(text, "<< " + font + "/XObject << /X 8 0 R >> >>", {Font(2), holds, dot, red});
    image = Page(text, "<< " + font + "/XObject << /X 8 0 R >> >>", {Font(2), holds, dot, blue});
    CHECK(At(image, 20, 20) == 0x0000FF);
    // First in a pattern that takes the ink's colour, then in its own.
    const std::string colors = Stream("1000 0 d0 1 0 0 rg 0 0 1000 1000 re f");
    const std::string cell = Cell("BT /T 20 Tf (a) Tj ET", "/PaintType 2 /BBox [0 0 20 20] /Resources << " + font + " >>");
    image = Page("/U cs 0 0 0 /P scn 0 0 20 20 re f 0 g BT /T 20 Tf 40 40 Td (a) Tj ET",
                 "<< " + font + "/Pattern << /P 7 0 R >> /ColorSpace << /U [/Pattern /DeviceRGB] >> >>",
                 {Font(1), colors, cell});
    CHECK(At(image, 10, 10) == 0 && At(image, 50, 50) == 0xFF0000);
    // First as deep as content goes, where a form in it is one too deep; first where the page's operators end.
    const std::string own = "/FontBBox [0 0 1000 1000] /Resources << /XObject << /X 7 0 R >> >>";
    const std::string both = Stream("1000 0 d0 0 1 0 rg 0 0 1000 500 re f 1 0 0 1 0 500 cm /X Do");
    std::vector<std::string> chain = {Font(1, own), both, form("0 0 1 rg 0 0 1000 500 re f", "")};
    for (int next = 9; next <= 22; next++) {
        chain.push_back(form("/N Do", "/XObject << /N " + std::to_string(next) + " 0 R >>"));
    }
    chain.push_back(form(text, font));
    Page("/N Do", "<< /XObject << /N 8 0 R >> >>", chain, "form-depth ");
    image = Page("/N Do", "<< /XObject << /N 22 0 R >> >>", chain);
    CHECK(At(image, 20, 14) == 0x00FF00 && At(image, 20, 26) == 0x0000FF);
    std::string many = "1000 0 d0 0 0 1 rg ", ends;
    for (int i = 0; i < 200; i++) many += "0 0 1000 100 re f ";
    for (int i = 0; i < (1 << 21) - 90; i++) ends += "n ";
    const std::vector<std::string> long_ = {Font(1), Stream(many + "0 0 1000 1000 re f")};
    Page(ends + text, kFont, long_, "operators ");
    CHECK(At(Page(text, kFont, long_), 20, 26) == 0x0000FF);
}

// In a form at the nearest quarter of a pixel, on the engine's pages on rows, like other letters.
RGUI_TEST("pdf.type3_places") {
    const std::string square = Stream("1000 0 0 0 1000 1000 d1 0 0 1000 1000 re f");
    const std::string picture = Stream("1000 0 d0 0 0 1000 1000 re f");
    for (int quarters = 0; quarters < 4; quarters++) {
        const double by = quarters / 4.0;
        const std::string text = "BT /T 20 Tf " + std::to_string(20 + by) + " " + std::to_string(30 + by) +
                                 " Td (a) Tj 40 0 Td (b) Tj ET";
        const Image page = Page(text, kFont, {Font(2), square, picture});
        const std::string resources = "<< /XObject << /F 8 0 R >> >>";
        const std::string form = Stream(text, std::string(" /Subtype /Form /BBox [0 0 100 100] /Resources ") + kFont);
        const Image placed = Page("/F Do", resources, {Font(2), square, picture, form});
        const uint32_t part = static_cast<uint32_t>(255 * by + 0.5) * 0x010101u;  // left out of the first pixels
        for (const int x : {20, 60}) {
            CHECK(Near(At(page, x, 40), part) && Near(At(placed, x, 40), part) && Near(At(placed, x + 10, 30), part));
            const int row = quarters < 3 ? 30 : 31;
            CHECK(At(page, x + 10, row) == 0 && At(page, x + 10, row - 1) == 0xFFFFFF);
            CHECK(At(page, x + 10, row + 20) == 0xFFFFFF);
        }
    }
}

RGUI_TEST("pdf.tiling_steps") {
    const std::string fill = "/Pattern cs /P scn 0 0 100 100 re f";
    const std::string dot = "1 0 0 rg 0 0 5 5 re f";
    // Steps larger than the cell, as large, negative; the page between them.
    for (const char* const steps : {"/XStep 10 /YStep 20", "/XStep -10 /YStep 20", "/XStep 10 /YStep -20"}) {
        const Image image = Page(fill, kPattern, {Cell(dot, std::string("/PaintType 1 /BBox [0 0 5 5] ") + steps)});
        bool ok = true;
        for (int y = 0; y < 100; y++) {
            for (int x = 0; x < 100; x++) ok = ok && At(image, x, y) == (x % 10 < 5 && y % 20 < 5 ? 0xFF0000u : 0xFFFFFFu);
        }
        CHECK(ok);
    }
    // Smaller than the cell: each reaches into the next ones.
    Image image = Page(fill, kPattern, {Cell("0 0 1 rg 0 0 3 2 re f 0 1 0 rg 12 5 2 2 re f",
                                             "/PaintType 1 /BBox [0 0 20 20] /XStep 10 /YStep 10")});
    for (const int at : {0, 10, 50, 90}) {
        CHECK(At(image, at + 1, at + 1) == 0x0000FF && At(image, at + 3, at + 6) == 0x00FF00);
        CHECK(At(image, at + 5, at + 1) == 0xFFFFFF);
    }
    // What lies outside its box is not drawn.
    image = Page(fill, kPattern, {Cell("0 0 1 rg -9 -9 90 90 re f", "/PaintType 1 /BBox [2 2 6 6] /XStep 10 /YStep 10")});
    CHECK(At(image, 13, 15) == 0x0000FF && At(image, 11, 15) == 0xFFFFFF);
    CHECK(At(image, 17, 15) == 0xFFFFFF && At(image, 13, 1) == 0xFFFFFF);
    // Used again under another clip, whether it is kept as a tile or as a picture of the first.
    for (const char* const matrix : {"1 0 0 1 0 0", "30 0 0 30 0 0"}) {
        const std::string mesh = std::string("/PaintType 1 /BBox [0 0 10 10] /Matrix [") + matrix + "]";
        const std::string paint = "/Pattern cs /P scn 0 0 100 100 re f ";
        image = Page("q 10 10 20 20 re W n " + paint + "Q q 40 40 50 50 re W n " + paint + "Q", kPattern,
                     {Cell("0 0 1 rg 0 0 10 10 re f", mesh)});
        CHECK(At(image, 15, 15) == 0x0000FF && At(image, 65, 65) == 0x0000FF && At(image, 35, 35) == 0xFFFFFF);
    }
    // No steps: the cell's size. The matrix is of the page, not of the CTM.
    image = Page("0.5 0 0 0.5 0 0 cm /Pattern cs /P scn 0 0 200 200 re f", kPattern,
                 {Cell(dot, "/PaintType 1 /BBox [0 0 10 10] /Matrix [2 0 0 2 10 0]")});
    CHECK(At(image, 11, 1) == 0xFF0000 && At(image, 19, 9) == 0xFF0000);
    CHECK(At(image, 21, 1) == 0xFFFFFF && At(image, 31, 21) == 0xFF0000);
    // Without colours of its own it takes the ink's, each use its own; what it sets is not heard.
    const std::string plain = Cell("1 0 0 rg 0 0 5 5 re f 0 1 0 RG 2 w 0 7.5 m 10 7.5 l S",
                                   "/PaintType 2 /BBox [0 0 10 10] /XStep 10 /YStep 10");
    image = Page("/U cs 0 0 1 /P scn 0 0 100 50 re f 1 0 1 /P scn 0 50 100 50 re f", kPattern, {plain});
    CHECK(At(image, 2, 2) == 0x0000FF && At(image, 7, 7) == 0x0000FF && At(image, 7, 2) == 0xFFFFFF);
    CHECK(At(image, 2, 52) == 0xFF00FF && At(image, 7, 57) == 0xFF00FF);
    // Nor what a form in it sets.
    image = Page("/U cs 0 0 1 /P scn 0 0 100 50 re f", kPattern,
                 {Cell("/F Do", "/PaintType 2 /BBox [0 0 10 10] /Resources << /XObject << /F 6 0 R >> >>"),
                  Stream("1 0 0 rg 0 0 5 5 re f", " /Subtype /Form /BBox [0 0 10 10]")});
    CHECK(At(image, 2, 2) == 0x0000FF && At(image, 7, 2) == 0xFFFFFF);
    // Opacity is the whole cell's, strokes and stencils take it as well.
    image = Page("/H gs " + fill, kPattern, {Cell(dot + " 0 0 5 5 re f", "/PaintType 1 /BBox [0 0 10 10]")});
    CHECK(Near(At(image, 2, 2), 0xFF8080));
    image = Page("/Pattern CS /P SCN 10 w 0 25 m 100 25 l S", kPattern, {Cell(dot, "/PaintType 1 /BBox [0 0 5 10]")});
    CHECK(At(image, 50, 22) == 0xFF0000 && At(image, 50, 27) == 0xFFFFFF && At(image, 50, 35) == 0xFFFFFF);
}

// Cells that reach into those above them, and cells too narrow to see one by one.
RGUI_TEST("pdf.tiling_over") {
    const std::string all = "/Pattern cs /P scn 0 0 100 100 re f";
    Image image = Page(all, kPattern, {Cell("0 1 0 rg 0 20 10 5 re f", "/PaintType 1 /BBox [0 0 10 25] /YStep 10")});
    CHECK(At(image, 5, 2) == 0x00FF00 && At(image, 5, 7) == 0xFFFFFF && At(image, 5, 92) == 0x00FF00);
    image = Page(all, kPattern, {Cell("0 0 5 20 re f", "/PaintType 1 /BBox [0 0 10 20] /Matrix [0.03 0 0 1 0 0]")});
    CHECK(Near(At(image, 5, 5), 0x808080) && Near(At(image, 50, 50), 0x808080));
}

// What patterns keep: a tile is made once for all of a page, and what is painted within a glyph counts as well.
RGUI_TEST("pdf.tiling_kept") {
    const auto operators = [](const std::string& content, const std::string& resources, const std::vector<std::string>& extra,
                              int width) {
        Image image;
        RenderStats stats;
        const auto file = PdfFile::Parse(PagePdf(content, resources, 100, 100, extra), nullptr);
        CHECK(file && rgui::pdf::RenderPage(*file, 0, width, image, &stats, TestEnvironment()) && stats.unknown.empty());
        return stats.operators;
    };
    const std::string ink = "/Pattern cs /P scn ", one = "q 0 0 40 40 re W n 0 0 99 99 re f Q ";
    const std::string other = "q 50 50 40 40 re W n 0 0 99 99 re f Q ";
    const std::vector<std::string> small = {Cell("1 0 0 rg 0 0 5 5 re f", "/PaintType 1 /BBox [0 0 40 40]")};
    CHECK_EQ(operators(ink + one + other, kPattern, small, 100) - operators(ink + one, kPattern, small, 100), 7u);
    // 16 patterns of 5 MB are more than are kept: the first is made again.
    std::string names, shown;
    std::vector<std::string> many = {Font(1), Stream("1000 0 0 0 1000 1000 d1 0 0 1000 1000 re f")};
    for (int i = 0; i < 16; i++) {
        names += "/P" + std::to_string(i) + " " + std::to_string(7 + i) + " 0 R ";
        shown += "/P" + std::to_string(i) + " scn BT 0 100 -100 0 100 0 Tm /T 1 Tf (a) Tj ET ";
        many.push_back(Cell("0 0 100 100 re f", "/PaintType 1 /BBox [0 0 100 100]"));
    }
    const std::string resources = "<< /Font << /T 5 0 R >> /Pattern << " + names + ">> >>";
    const std::string again = "/P0 scn 0 0 9 9 re f ";
    CHECK_EQ(operators("/Pattern cs " + shown + again, resources, many, 1100) -
                 operators("/Pattern cs " + shown, resources, many, 1100), 5u);
}

// Cells of every size and turn against the same squares drawn one by one.
RGUI_TEST("pdf.tiling_turned") {
    struct Case {
        const char* matrix;
        double step, mark;
        int most;
    };
    const Case cases[] = {{"1 0 0 1 0 0", 12.5, 6, 135}, {"0 1 -1 0 3 4", 12, 5, 2},   {"0 -1 1 0 0 0", 10, 5, 2},
                          {"-1 0 0 1 0 0", 10, 5, 2},    {"0.8 0.6 -0.6 0.8 5 5", 20, 10, 140}, {"1 0.3 0 1 0 0", 20, 10, 140},
                          {"1 0 0 1 0.3 0.6", 300, 70, 2}, {"0.8 0.6 -0.6 0.8 5 5", 300, 120, 2}};
    for (const Case& c : cases) {
        const std::string mark = std::to_string(c.mark);
        const std::string drawn = "0 0 " + mark + " " + mark + " re f ";
        std::string squares = std::string(c.matrix) + " cm ";
        for (int i = -40; i <= 40; i++) {
            for (int k = -40; k <= 40; k++) {
                if (std::abs(i * c.step) < 400 && std::abs(k * c.step) < 400) {
                    squares += std::to_string(i * c.step) + " " + std::to_string(k * c.step) + " " + mark + " " +
                               mark + " re ";
                }
            }
        }
        const std::string step = std::to_string(c.step);
        const Image expected = Page(squares + "f", "<< >>");
        const Image image = Page("/Pattern cs /P scn 0 0 100 100 re f", kPattern,
                                 {Cell(drawn, "/PaintType 1 /BBox [-1 -1 " + std::to_string(c.mark + 1) + " " +
                                                  std::to_string(c.mark + 1) + "] /XStep " + step + " /YStep " +
                                                  step + " /Matrix [" + c.matrix + "]")});
        // Edges are mixed, or moved by at most half a pixel; what is inside is right.
        double off = 0;
        for (size_t i = 0; i < image.pixels.size(); i++) {
            off += std::abs(static_cast<int>(image.pixels[i] & 255) - static_cast<int>(expected.pixels[i] & 255));
        }
        off /= static_cast<double>(image.pixels.size());
        const int apart = Apart(image, expected);
        if (apart > c.most || off > (c.most > 2 ? 10 : 0.2)) {
            std::printf("  matrix %s step %g: %d apart, %.2f in the mean\n", c.matrix, c.step, apart, off);
        }
        CHECK(apart <= c.most && off <= (c.most > 2 ? 10 : 0.2));
    }
    // Cells that touch leave nothing of the page between them.
    for (const char* const matrix : {"1.03 0 0 1.27 0.3 0.4", "0 1.03 -1.27 0 0.3 0.4", "0.8 0.6 -0.6 0.8 5 5",
                                     "25.7 0 0 31.3 0.4 0", "0.07 0 0 0.31 0 0"}) {
        const std::string entries = "/PaintType 1 /BBox [2 1 12 11] /XStep 10 /YStep 10 /Matrix [";
        const Image image = Page("/Pattern cs /P scn 0 0 100 100 re f", kPattern,
                                 {Cell("0 0 1 rg 2 1 10 10 re f", entries + matrix + "]")});
        CHECK_EQ(std::count(image.pixels.begin(), image.pixels.end(), 0xFF0000FFu), 10000);
    }
    // Cells smaller than a pixel are their mean, in every place.
    for (const char* const matrix : {"0.01 0 0 0.01 0 0", "0.3 0 0 0.02 0.1 0.2", "0.008 0.006 -0.006 0.008 0 0"}) {
        const std::string entries = "/PaintType 1 /BBox [0 0 10 10] /Matrix [";
        const Image image = Page("/Pattern cs /P scn 0 0 100 100 re f", kPattern,
                                 {Cell("0 g 0 0 5 10 re f", entries + matrix + "]")});
        const bool columns = matrix[2] == '3';  // cells of three pixels across: only their height is a mean
        for (const int x : {3, 50, 96}) CHECK(columns || Near(At(image, x, x), 0x808080, 6));
        long sum = 0;
        for (const uint32_t pixel : image.pixels) sum += pixel & 255;
        if (std::abs(sum / 10000 - 128) > 6) std::printf("  matrix %s: a mean of %ld\n", matrix, sum / 10000);
        CHECK(std::abs(sum / 10000 - 128) <= 6);
    }
}

// What runs apart leaves nothing behind: clips, clip rules, paths, text and colours around it are as they were.
RGUI_TEST("pdf.tiles_leave_nothing") {
    const std::string mess = "q 0 0 10 10 re W* n q 3 w 0.5 0.5 0.5 RG 1 0 0 rg BT /T 9 Tf 7 Tr 5 Tc 30 Ts "
                             "1 0 0 1 3 3 Tm (z) Tj 9 9 m 4 4 l W q ";
    const std::string plain = Stream("1000 0 0 0 1000 1000 d1 0 0 500 1000 re f");
    const std::string glyph = Stream("1000 0 0 0 1000 1000 d1 0 0 500 1000 re f " + mess);
    const std::string cell = "0 0 1 rg 0 0 5 5 re f ", entries = "/PaintType 1 /BBox [0 0 10 10] ";
    const std::string resources = "<< /Font << /T 5 0 R >> /Pattern << /P 8 0 R >> /XObject << /F 9 0 R >> >>";
    const std::string boxed = " /Subtype /Form /BBox [0 0 100 100]";
    const std::string content =
        "0 0 90 90 re W n BT /T 20 Tf 2 Tc 5 60 Td (ab) Tj 4 Tr (a) Tj /F Do ET Q Q 0 0 95 95 re 20 20 50 50 re W* n "
        "0 1 0 RG 4 w 10 10 m 80 10 l /F Do /Pattern cs /P scn 80 80 l B 0 g 90 0 9 99 re f";
    for (const char* const turn : {"", "0.8 0.6 -0.6 0.8 30 -20 cm "}) {
        const std::vector<std::string> clean = {Font(2), plain, plain, Cell(cell, entries), Stream("0 0 1 1 re f", boxed)};
        const std::vector<std::string> messy = {Font(2), glyph, glyph, Cell(cell + mess, entries),
                                                Stream("0 0 1 1 re f " + mess, boxed)};
        const Image expected = Page(turn + content, resources, clean), image = Page(turn + content, resources, messy);
        CHECK(expected.pixels == image.pixels);
        CHECK(std::count(expected.pixels.begin(), expected.pixels.end(), 0xFFFFFFFFu) < 9000);
    }
}

// Nor do the saves past those that are kept.
RGUI_TEST("pdf.saves_leave_nothing") {
    std::string saves;
    for (int i = 0; i < 100; i++) saves += "q ";
    const Image image = Page("q 1 0 0 rg /F Do Q 0 0 100 100 re f", "<< /XObject << /F 5 0 R >> >>",
                             {Stream(saves, " /Subtype /Form /BBox [0 0 100 100]")});
    CHECK_EQ(At(image, 50, 50), 0u);
}

RGUI_TEST("pdf.text_clip") {
    if (NoHelvetica("pdf.text_clip")) return;
    const std::string font = "<< /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >>";
    const std::string text = "BT /F1 40 Tf 10 30 Td (HI) Tj 0 -28 Td (H) Tj ET ";
    // All of a text object together; nothing is painted in mode 7, and the clip ends with its state.
    const Image filled = Page("1 0 0 rg " + text, font);
    const Image clipped = Page("q 7 Tr " + text + "1 0 0 rg 0 0 100 100 re f Q", font);
    CHECK(std::count(filled.pixels.begin(), filled.pixels.end(), 0xFFFF0000u) > 400);
    int most = 0;  // letters on rows, outlines where they are
    for (int y = 0; y < 100; y++) {
        for (int x = 1; x < 99; x++) {
            const uint32_t here = At(filled, x, y);
            if (At(filled, x - 1, y) != here || At(filled, x + 1, y) != here) continue;
            most = std::max(most, std::abs(static_cast<int>(here & 255) - static_cast<int>(At(clipped, x, y) & 255)));
        }
    }
    CHECK(most <= 2);
    CHECK_EQ(At(Page("q 7 Tr " + text + "Q 0 0 100 100 re f", font), 1, 1), 0u);
    // Filled, stroked, both, and then the clip.
    for (int mode = 4; mode < 7; mode++) {
        const std::string drawn = "0 0 1 RG 1 0 0 rg 1 w " + std::to_string(mode - 4) + " Tr " + text;
        const std::string both = "0 0 1 RG 1 0 0 rg 1 w " + std::to_string(mode) + " Tr " + text;
        CHECK(Page(drawn, font).pixels == Page(both, font).pixels);
        const Image after = Page(both + "0 1 0 rg 0 0 100 100 re f", font);
        CHECK(At(after, 15, 40) == 0x00FF00 && At(after, 1, 1) == 0xFFFFFF);
    }
    // What a form's text leaves is not of the text around it.
    const std::string form = Stream("7 Tr BT /F1 40 Tf 60 60 Td (HI) Tj ET BT 60 60 Td (HI) Tj",
                                    " /Subtype /Form /BBox [0 0 100 100]");
    const std::string before = "7 Tr BT /F1 40 Tf 10 30 Td (H) Tj ", after = "(I) Tj ET 0 0 100 100 re f";
    const std::string with = font.substr(0, font.size() - 2) + "/XObject << /F 5 0 R >> >>";
    CHECK(Page(before + "/F Do " + after, with, {form}).pixels == Page(before + after, with, {form}).pixels);
    // Each text object is a clip of its own within the one before.
    const Image apart = Page("7 Tr BT /F1 40 Tf 10 30 Td (H) Tj ET BT /F1 40 Tf 60 30 Td (H) Tj ET 0 0 100 100 re f", font);
    CHECK(std::count(apart.pixels.begin(), apart.pixels.end(), 0xFFFFFFFFu) == 10000);
    // Nothing shown is no clip; one within another cuts it.
    CHECK_EQ(At(Page("BT 7 Tr /F1 40 Tf (   ) Tj ET 0 0 100 100 re f", font), 1, 1), 0u);
    const Image cut = Page("0 0 100 40 re W n 7 Tr " + text + "0 0 100 100 re f", font);
    CHECK(At(cut, 15, 38) == 0 && At(cut, 15, 45) == 0xFFFFFF);
}

// A cell with text of its own, first drawn for text: both use the same room for outlines.
RGUI_TEST("pdf.tiling_text") {
    if (NoHelvetica("pdf.tiling_text")) return;
    const std::string font = "/Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >>";
    const std::string cell = "BT 1 0 0 rg 0.7 0.7 -0.7 0.7 9 0 Tm /F1 12 Tf (W) Tj ET";
    const std::vector<std::string> extra = {
        Cell(cell, "/PaintType 1 /BBox [0 0 18 14] /Resources << " + font + " >>"),
        Cell(cell + " 0 0 1 rg 0 0 5 5 re f", "/PaintType 1 /BBox [0 0 12 14] /Resources << " + font + " >>")};
    const std::string resources = "<< /Pattern << /P 5 0 R /S 6 0 R >> " + font + " >>";
    const std::string inks = "/Pattern cs /P scn /Pattern CS /S SCN ";
    for (const char* const text : {"/F1 80 Tf (HI) Tj", "2 Tr 6 w /F1 80 Tf (HI) Tj", "/F1 30 Tf (HI) Tj",
                                   "1 Tr 3 w /F1 30 Tf (HI) Tj"}) {
        const std::string show = std::string("BT 0.9 0.3 -0.3 0.9 20 10 Tm ") + text + " ET";
        const Image known = Page(inks + "200 200 9 9 re B " + show, resources, extra);
        const Image image = Page(inks + show, resources, extra);
        CHECK(known.pixels == image.pixels);
        CHECK(std::count(image.pixels.begin(), image.pixels.end(), 0xFFFFFFFFu) < 9980);
    }
    // Both inks of a text stay while the second is made, though the page has more pictures than it may keep.
    std::string names, used;
    std::vector<std::string> many;
    for (int i = 0; i < 16; i++) {
        names += "/P" + std::to_string(i) + " " + std::to_string(5 + i) + " 0 R ";
        used += "/Pattern cs /P" + std::to_string(i) + " scn 0 0 100 100 re f ";
        many.push_back(Cell(std::string("BT /F1 99 Tf (W) Tj ET ") + (i % 2 ? "1 0 0 rg" : "0 0 1 rg") + " 0 0 100 100 re f",
                            "/PaintType 1 /BBox [0 0 100 100]"));
    }
    for (int i = 8; i < 16; i++) {  // wherever the last one that finds room is
        const std::string ink = std::to_string(i - 1), edge = std::to_string(i);
        const Image image = Page(used.substr(0, used.find("/Pattern cs /P" + ink + " ")) + "/Pattern cs /P" + ink +
                                     " scn /Pattern CS /P" + edge + " SCN BT 2 Tr 3 w /F1 80 Tf 20 10 Td (H) Tj ET",
                                 "<< /Pattern << " + names + ">> " + font + " >>", many, "", 1100);
        CHECK_EQ(At(image, 330, 400), i % 2 ? 0x0000FFu : 0xFF0000u);
        CHECK_EQ(At(image, 292, 400), i % 2 ? 0xFF0000u : 0x0000FFu);
    }
}

// Bands of a page with tiles are its rows, whichever is drawn first.
RGUI_TEST("pdf.tile_bands") {
    const std::string square = Stream("1000 0 0 0 1000 1000 d1 0 0 700 900 re f");
    const std::string picture = Stream("1000 0 d0 0 1 1 rg 0 0 700 900 re f 1 0 0 rg 0 0 300 300 re f");
    const std::string cell = "0 0 1 rg 1 1 5 5 re f 1 0 0 rg 4 4 5 3 re f";
    const std::string resources = "<< /Font << /T 5 0 R >> /Pattern << /P 8 0 R /L 9 0 R /S 10 0 R >> >>";
    const std::vector<std::string> extra = {
        Font(2), square, picture, Cell(cell, "/PaintType 1 /BBox [0 0 10 10] /XStep 9.7 /YStep 11.3"),
        Cell("0 1 0 rg 0 0 60 70 re f", "/PaintType 1 /BBox [0 0 80 90] /XStep 90 /YStep 95 /Matrix [1 0 0 1 3 4]"),
        Cell(cell, "/PaintType 1 /BBox [0 0 10 10] /Matrix [0.8 0.6 -0.6 0.8 0 0]")};
    const std::string content = "q /Pattern cs /L scn 0 0 100 100 re f Q q /Pattern cs /P scn 10 5 60 90 re f Q "
                                "q /Pattern cs /S scn 60 10 35 80 re f Q "
                                "q BT /T 17.3 Tf 5 77 Td (abab) Tj -3 -40 Td (ba) Tj ET Q "
                                "q BT 0.9 0.4 -0.4 0.9 20 20 Tm /T 20 Tf (ab) Tj ET Q";
    const auto file = PdfFile::Parse(PagePdf(content, resources, 100, 100, extra), nullptr);
    CHECK(file != nullptr);
    if (!file) return;
    Image whole;
    CHECK(rgui::pdf::RenderPage(*file, 0, 300, whole, nullptr, TestEnvironment()));
    for (const int height : {50, 23}) {
        rgui::pdf::BandIndex index;
        for (int top = 0; top < 300; top += height) {
            Image band;
            const int rows = std::min(height, 300 - top);
            CHECK(rgui::pdf::RenderPageRows(*file, 0, 300, top, rows, band, nullptr, TestEnvironment(), &index));
            // But for the rounding of slanted edges, which are cut at a band's.
            bool same = band.pixels.size() == static_cast<size_t>(rows) * 300;
            for (size_t i = 0; same && i < band.pixels.size(); i++) {
                same = Near(band.pixels[i], whole.pixels[static_cast<size_t>(top) * 300 + i], 3);
            }
            if (!same) std::printf("  the band at %d differs\n", top);
            CHECK(same);
        }
    }
}

// Pages made to cost: each ends within about a second, by itself or at a limit.
RGUI_TEST("pdf.limits_tiles") {
    const auto times = [](int count, const std::string& what) {
        std::string out;
        for (int i = 0; i < count; i++) out += what;
        return out;
    };
    const auto draw = [](const char* what, const std::string& content, const std::string& resources, const char* stop,
                         const std::vector<std::string>& extra = {}) {
        Image image;
        RenderStats stats;
        const auto file = PdfFile::Parse(PagePdf(content, resources, 100, 100, extra), nullptr);
        const std::clock_t start = std::clock();
        CHECK(file && rgui::pdf::RenderPage(*file, 0, 1200, image, &stats, TestEnvironment()));
        const double ms = 1000.0 * static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC;
        std::string names;
        for (const std::string& name : stats.unknown) names += name + " ";
        std::printf("  %s: %.0f ms, %.0f M pixels, %.0f M units, %u operators, %s\n", what, ms,
                    static_cast<double>(stats.pixels) / 1e6, static_cast<double>(stats.decoded) / 1e6,
                    stats.operators, names.c_str());
        CHECK(stop ? names.find(stop) != std::string::npos : names.empty());
#ifdef NDEBUG
        CHECK(ms < 2500);
#endif
        return stats.operators;
    };
    const std::string all = "/Pattern cs /P scn 0 0 100 100 re f ";
    const std::string dot = "0 0 1 1 re f";
    const auto cell = [&](const std::string& entries, const std::string& content) {
        return std::vector<std::string>{Cell(content, "/PaintType 1 " + entries)};
    };
    const std::string turned = "/Matrix [0.8 0.6 -0.6 0.8 0 0]";
    draw("steps of a thousandth", all, kPattern, "", cell("/BBox [0 0 1 1] /XStep 0.001 /YStep 0.001", dot));
    // PDF has no exponents.
    const std::string huge = "1" + std::string(30, '0'), tiny = "0." + std::string(29, '0') + "1";
    draw("steps of nothing", all, kPattern, "pattern:tiling ",
         cell("/BBox [0 0 1 1] /XStep " + tiny + " /YStep " + tiny, dot));
    draw("a box of a million steps", all, kPattern, "pattern:tiling ", cell("/BBox [0 0 9999 9999] /XStep 1 /YStep 1", dot));
    draw("a cell longer than numbers", all, kPattern, nullptr,
         cell("/BBox [0 0 1 1] /XStep 1000000000000 /YStep 0.0000000001", dot));
    draw("numbers beyond all", all, kPattern, "",
         cell("/BBox [-" + huge + " -" + huge + " " + huge + " " + huge + "] /XStep " + huge + " /YStep " + tiny +
                  " /Matrix [" + huge + " 9 -9 " + tiny + " " + huge + " -" + huge + "]", dot));
    draw("turned over all the page, again and again", times(2000, all), kPattern, "budget ",
         cell("/BBox [0 0 9 9] " + turned, dot));
    CHECK(draw("a cell within itself", all, kPattern, "form-depth ",
               cell("/BBox [0 0 40 40] /Resources << /Pattern << /P 5 0 R >> >>", all)) < 100);
    std::vector<std::string> chain;
    for (int i = 0; i < 20; i++) {
        chain.push_back(Cell(all, "/PaintType 1 /BBox [0 0 9 9] /XStep 3 /YStep 3 /Resources << /Pattern << /P " +
                                      std::to_string(5 + (i + 1) % 20) + " 0 R >> >>"));
    }
    draw("cells within cells", all, kPattern, "", chain);
    std::string places;
    for (int i = 0; i < 20000; i++) {
        places += "/U cs " + std::to_string(i % 1000 / 1000.0) + " " + std::to_string(i / 1000 / 20.0) +
                  " 0 /P scn 0 0 9 9 re f ";
    }
    draw("thousands of colours", places, kPattern, "", {Cell(times(50, dot + " "), "/PaintType 2 /BBox [0 0 1 1]")});
    draw("thousands of cells without content", places, kPattern, "budget ",
         {Cell("n", "/PaintType 2 /BBox [0 0 6 6] /XStep 0.1 /YStep 0.1")});
    draw("a large glyph, again and again", "BT /T 40 Tf " + times(8000, "1 0 0 1 9 9 Tm (aaa) Tj ") + "ET", kFont, "budget ",
         {Font(1), Stream("1000 0 d0 0 0 900 900 re f")});
    const std::string heavy = Stream("1000 0 d0 " + times(2000, "0 0 900 900 re f "));
    std::string sizes;
    for (int i = 0; i < 4000; i++) sizes += "/T " + std::to_string(5 + i * 0.001) + " Tf (aaaaaaaa) Tj ";
    draw("a heavy glyph at every size", "BT " + sizes + "ET", kFont, "", {Font(1), heavy});
    draw("a turned glyph, again and again", "BT /T 20 Tf 1 1 -1 1 0 0 Tm " + times(4000, "(aaaaaaaa) Tj ") + "ET", kFont, "",
         {Font(1), heavy});
    // What no operator takes: read at every use, and once more for whether the glyph has colours.
    const std::string shown = "BT /T 20 Tf " + times(300, "(aaaaaaaa) Tj ") + "ET";
    draw("a glyph of a million numbers", shown, kFont, "budget ", {Font(1, ""), Stream(times(1000000, "1 "))});
    draw("a glyph of a million strings", shown, kFont, "budget ", {Font(1, ""), Stream("[" + times(1000000, "()") + "] n")});
    draw("a glyph of many long operators", shown, kFont, "budget ",
         {Font(1, ""), Stream(times(2000, "[" + times(500, "()") + "] n "))});
    {  // on a page, too, the operands of an operator are paid by their length
        Image image;
        RenderStats stats;
        const auto file = PdfFile::Parse(PagePdf("[" + times(1000, "()") + "] n", kFont, 100, 100, {Font(1)}), nullptr);
        CHECK(file && rgui::pdf::RenderPage(*file, 0, 100, image, &stats, TestEnvironment()));
        CHECK(stats.decoded > 30 * 2000 && stats.decoded < 40 * 2000);
    }
    std::vector<std::string> doubling = {Font(16)};  // each glyph shows the next twice
    for (int i = 1; i <= 16; i++) {
        const std::string next(2, static_cast<char>('a' + i % 16));
        doubling.push_back(Stream("1000 0 d0 BT 0.7 0.1 -0.1 0.7 0 0 Tm /T 1000 Tf (" + next + ") Tj ET"));
    }
    draw("glyphs within glyphs", "BT /T 20 Tf 0.7 0.7 -0.7 0.7 0 0 Tm " + times(1000, "(a) Tj ") + "ET", kFont, "budget ",
         doubling);
    if (NoHelvetica("text clips of pdf.limits_tiles")) return;
    const std::string font = "<< /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >>";
    const std::string words = "(" + times(2000, "Wg@&") + ") Tj ";
    draw("a clip of a million letters", "BT 7 Tr /F1 9 Tf " + times(200, words) + "ET 0 0 100 100 re f", font, "geometry ");
}
