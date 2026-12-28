// SPDX-License-Identifier: Apache-2.0
// Blend modes, soft masks and transparency groups against colours worked out by hand, everything that can
// be drawn with them, bands of a page with them, and what hostile ones may cost.
#include "runner.h"

#include "pdf_testing.h"

#include <algorithm>
#include <cmath>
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

// A page of 100 x 100 points, a pixel each; objects from 5 on are `extra`.
Image Page(const std::string& content, const std::string& resources, const std::vector<std::string>& extra = {},
           const std::string& unknown = "") {
    Image image;
    RenderStats stats;
    const auto file = PdfFile::Parse(PagePdf(content, resources, 100, 100, extra), nullptr);
    CHECK(file != nullptr);
    if (file) CHECK(rgui::pdf::RenderPage(*file, 0, 100, image, &stats, TestEnvironment()));
    std::string names;
    for (const std::string& what : stats.unknown) names += what + " ";
    CHECK_EQ(names, unknown);
    return image;
}

// The pixel whose centre is at (x + 0.5, y + 0.5) points from the page's lower left corner.
uint32_t At(const Image& image, int x, int y) {
    return image.pixels[static_cast<size_t>(99 - y) * 100 + static_cast<size_t>(x)] & 0xFFFFFF;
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

uint32_t Rgb(double r, double g, double b) {
    const auto byte = [](double v) { return static_cast<uint32_t>(std::clamp(v, 0.0, 1.0) * 255 + 0.5); };
    return byte(r) << 16 | byte(g) << 8 | byte(b);
}

// A form over the whole page; `group`: the entries of its group beside /S.
std::string Form(const std::string& content, const std::string& entries = "", const char* group = "") {
    return Stream(content, " /Subtype /Form /BBox [0 0 100 100] " + entries +
                               (group ? " /Group << /S /Transparency " + std::string(group) + " >>" : ""));
}

double Blend(const std::string& mode, double b, double s) {
    const auto light = [](double under, double over) {
        return over <= 0.5 ? 2 * under * over : 1 - 2 * (1 - under) * (1 - over);
    };
    if (mode == "Multiply") return b * s;
    if (mode == "Screen") return b + s - b * s;
    if (mode == "Overlay") return light(s, b);
    if (mode == "Darken") return std::min(b, s);
    if (mode == "Lighten") return std::max(b, s);
    if (mode == "ColorDodge") return std::min(1.0, b / (1 - s));
    if (mode == "ColorBurn") return 1 - std::min(1.0, (1 - b) / s);
    if (mode == "HardLight") return light(b, s);
    if (mode == "SoftLight") {
        const double d = b <= 0.25 ? ((16 * b - 12) * b + 4) * b : std::sqrt(b);
        return s <= 0.5 ? b - (1 - 2 * s) * b * (1 - b) : b + (2 * s - 1) * (d - b);
    }
    if (mode == "Difference") return std::abs(b - s);
    if (mode == "Exclusion") return b + s - 2 * b * s;
    return s;  // Normal, Compatible
}

double Lum(uint32_t c) {
    return 0.3 * (c >> 16 & 255) + 0.59 * (c >> 8 & 255) + 0.11 * (c & 255);
}

} // namespace

RGUI_TEST("pdf.blend_modes") {
    const double b[3] = {0.2, 0.5, 0.75}, s[3] = {0.8, 0.4, 0.3};
    const uint32_t under = Rgb(b[0], b[1], b[2]), over = Rgb(s[0], s[1], s[2]);
    const std::string content = "0.2 0.5 0.75 rg 0 0 50 100 re f /G gs 0.8 0.4 0.3 rg 10 10 80 80 re f";
    for (const std::string mode :
         {"Normal", "Compatible", "Multiply", "Screen", "Overlay", "Darken", "Lighten", "ColorDodge", "ColorBurn",
          "HardLight", "SoftLight", "Difference", "Exclusion", "Hue", "Saturation", "Color", "Luminosity"}) {
        const Image image = Page(content, "<< /ExtGState << /G << /BM /" + mode + " >> >> >>");
        const Image half = Page(content, "<< /ExtGState << /G << /BM [/Later /" + mode + "] /ca 0.5 >> >> >>");
        const uint32_t both = At(image, 30, 50);
        // Beside what was drawn, on the paper, and where nothing was drawn before.
        bool ok = At(image, 5, 5) == under && At(image, 95, 5) == 0xFFFFFF && Near(At(image, 70, 50), over);
        if (mode == "Hue" || mode == "Saturation" || mode == "Color") {
            ok = ok && std::abs(Lum(both) - Lum(under)) < 2;
        } else if (mode == "Luminosity") {
            ok = ok && std::abs(Lum(both) - Lum(over)) < 2;
        } else {
            double c[3], mean[3];
            for (int i = 0; i < 3; i++) {
                c[i] = Blend(mode, b[i], s[i]);
                mean[i] = (c[i] + b[i]) / 2;
            }
            ok = ok && Near(both, Rgb(c[0], c[1], c[2])) && Near(At(half, 30, 50), Rgb(mean[0], mean[1], mean[2]));
        }
        ok = ok && Near(At(half, 70, 50), Rgb(0.9, 0.7, 0.65));
        if (!ok) std::printf("  mode %s\n", mode.c_str());
        CHECK(ok);
    }
    // The mode ends with the state that has it; an unknown one is named.
    const Image after = Page("0 0 1 rg 0 0 100 100 re f q /G gs Q 1 0 0 rg 0 0 100 100 re f",
                             "<< /ExtGState << /G << /BM /Screen >> >> >>");
    CHECK_EQ(At(after, 50, 50), 0xFF0000u);
    const Image later =
        Page("/G gs 1 0 0 rg 0 0 100 100 re f", "<< /ExtGState << /G << /BM /Later >> >> >>", {}, "gs:BM ");
    CHECK_EQ(At(later, 50, 50), 0xFF0000u);
}

// Everything that draws, in Multiply on white paper: the picture drawn without it. So each layer is as large
// as what is drawn, and clips are applied once.
RGUI_TEST("pdf.blend_operators") {
    const std::string image = Stream(std::string("\xFF\x20\x20\x20\xFF\x20\x20\x20\xFF\xC0\xC0\x20", 12),
                                     " /Subtype /Image /Width 2 /Height 2 /BitsPerComponent 8 /ColorSpace /DeviceRGB");
    const std::string resources =
        " /XObject << /I 5 0 R /F 6 0 R >> /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> "
        "/Shading << /S << /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 100 0] /Extend [true true] "
        "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >> >> ";
    const std::vector<std::string> extra = {
        image, Form("0 0.6 0 rg 5 5 20 20 re f 0 0 1 RG 3 w 30 8 m 60 30 l S", "", nullptr)};
    const char* const contents[] = {
        "0.3 0.6 0.9 rg 20 20 m 80 30 l 50 85 l h f",
        "0.3 0.6 0.9 rg 1 0 0 RG 9 w 0 J 0 j 20 20 m 24 80 l 28 20 l B",
        "0 0 1 RG 0 w 10 10 m 90 85 l S",
        "2 J 12 w 0.8 0.2 0.8 RG 1 0 0.4 1 0 0 cm 30 30 m 50 60 l s",
        "0.9 0.5 0 rg 50 50 40 0 360 re 10 10 50 30 re 20 15 20 10 re f*",
        "q 60 20 -20 60 30 10 cm /I Do Q",
        "q 60 20 -20 60 30 10 cm BI /W 2 /H 2 /CS /RGB /BPC 8 /F /AHx ID FF2020 20FF20 2020FF C0C020> EI Q",
        "0.3 0.6 0.9 rg q 60 0 0 60 20 20 cm BI /IM true /W 8 /H 2 /F /AHx ID 0FF0> EI Q",
        "/F Do",
        "10 10 m 90 20 l 50 90 l h W n /S sh",
        "1 g 10 10 50 50 re W f 1 0 0 rg 40 40 50 50 re f",
        "0 0 70 70 re W n q 1 g 10 10 50 50 re W f Q 1 0 0 rg 40 40 50 50 re f",
        "30 30 40 40 re W n 0 0 1 rg 50 50 30 0 360 re 20 20 60 25 re f",
        "BT /F1 24 Tf 5 40 Td (Aggregate) Tj ET",
        "BT /F1 20 Tf 0.8 0.3 -0.3 0.8 10 20 Tm 3 Tc 5 Tw 14 TL [(Wj) -500 (g y)] TJ (Qf) ' 2 1 (jj) \" ET",
        "BT /F1 40 Tf 1 Tr 4 w 60 Tz 8 Ts 10 30 Td (fjM) Tj ET",
        "BT /F1 10 Tf 1 Tr 34 w 50 40 Td (I) Tj ET",
        "BT /F1 20 Tf 5 40 Td [(A) -3000 (B)] TJ ET",
    };
    const bool noText = NoHelvetica("the text of pdf.blend_operators");
    for (const char* const content : contents) {
        const std::string text = content;
        if (noText && text.compare(0, 2, "BT") == 0) continue;
        const Image plain = Page(text, "<<" + resources + ">>", extra);
        const Image blended = Page("/G gs " + text, "<< /ExtGState << /G << /BM /Multiply >> >> " + resources + ">>", extra);
        size_t drawn = 0;
        int worst = 0;
        for (size_t i = 0; i < plain.pixels.size() && i < blended.pixels.size(); i++) {
            drawn += plain.pixels[i] != 0xFFFFFFFFu;
            for (int shift = 0; shift < 32; shift += 8) {
                worst = std::max(worst, std::abs(static_cast<int>(plain.pixels[i] >> shift & 255) -
                                                 static_cast<int>(blended.pixels[i] >> shift & 255)));
            }
        }
        // Where two shapes of one operator overlap they do not multiply; those of the form do not overlap.
        const bool ok = drawn > 60 && worst <= 3;
        if (!ok) std::printf("  %s: %zu pixels, %d off\n", content, drawn, worst);
        CHECK(ok);
    }
}

RGUI_TEST("pdf.groups") {
    const std::string half = "<< /ExtGState << /H << /ca 0.5 >> /M << /BM /Multiply >> /S << /BM /Screen >> /C << /CA 0.5 >> >> "
                             "/XObject << /F 5 0 R /G 6 0 R >> >>";
    const std::string own = "/Resources << /ExtGState << /M << /BM /Multiply >> /H << /ca 0.5 >> >> "
                            "/XObject << /G 6 0 R >> >>";
    const std::string shapes = "1 0 0 rg 10 10 50 50 re f 0 0 1 rg 40 40 50 50 re f";
    // Opacity is the group's: where its shapes overlap the upper one alone shows.
    Image image = Page("/H gs /F Do", half, {Form(shapes)});
    CHECK(Near(At(image, 20, 20), 0xFF8080) && Near(At(image, 50, 50), 0x8080FF) && Near(At(image, 80, 80), 0x8080FF));
    // Without a group it is each shape's.
    image = Page("/H gs /F Do", half, {Form(shapes, "", nullptr)});
    CHECK(Near(At(image, 50, 50), Rgb(0.5, 0.25, 0.75)));
    // So with a blend mode, and what follows is as before.
    const std::string green = "0 1 0 rg 0 0 100 100 re f ";
    image = Page(green + "/S gs /F Do 0 0 1 rg 0 90 9 9 re f", half, {Form(shapes)});
    CHECK_EQ(At(image, 20, 20), 0xFFFF00u);
    CHECK_EQ(At(image, 50, 50), 0x00FFFFu);
    CHECK_EQ(At(image, 5, 95), 0x00FFFFu);
    CHECK_EQ(At(image, 95, 50), 0x00FF00u);
    // A mode within: an isolated group does not see the page, another does.
    const std::string yellow = "1 1 0 rg 0 0 100 100 re f ";
    const std::string multiplied = "/M gs 0 1 1 rg 10 10 50 50 re f";
    CHECK_EQ(At(Page(yellow + "/F Do", half, {Form(multiplied, own, "/I true")}), 30, 30), 0x00FFFFu);
    CHECK_EQ(At(Page(yellow + "/F Do", half, {Form(multiplied, own)}), 30, 30), 0x00FF00u);
    CHECK(Near(At(Page(yellow + "/H gs /F Do", half, {Form(multiplied, own)}), 30, 30), 0x80FF00));
    CHECK(Near(At(Page(yellow + "/H gs /F Do", half, {Form(multiplied, own, "/I true")}), 30, 30), 0x80FF80));
    // Also where a form within it sets the mode; and what follows an isolated group is on the page again.
    const std::string within = "/Resources << /XObject << /G 6 0 R >> >>";
    CHECK_EQ(At(Page(yellow + "/F Do", half, {Form("/G Do", within, "/I true"), Form(multiplied, own)}), 30, 30), 0x00FFFFu);
    image = Page("/F Do /S gs 0 0 1 rg 0 0 20 20 re f", half, {Form("1 0 0 rg 50 50 9 9 re f", "", "/I true")});
    CHECK(At(image, 10, 10) == 0x0000FF && At(image, 55, 55) == 0xFF0000);
    // The opacity of strokes is not a group's, and does not go on in it.
    CHECK_EQ(At(Page("/C gs /F Do", half, {Form("0 0 1 RG 20 w 0 50 m 100 50 l S")}), 50, 50), 0x0000FFu);
    // A group in a group: half of half.
    image = Page("/H gs /F Do", half, {Form("/H gs /G Do 0 0 1 rg 60 60 20 20 re f", own), Form("1 0 0 rg 10 10 80 80 re f")});
    CHECK(Near(At(image, 20, 20), Rgb(1, 0.75, 0.75)) && Near(At(image, 70, 70), Rgb(0.75, 0.625, 0.875)));
    // Its box and the clip around it cut it once, soft edges too.
    const std::string boxed =
        Stream("0 g 0 0 100 100 re f", " /Subtype /Form /BBox [10.5 10 60 60] /Group << /S /Transparency >>");
    image = Page("0 0 80 39.5 re W n /H gs /F Do", half, {boxed});
    CHECK(Near(At(image, 30, 20), 0x808080) && Near(At(image, 10, 20), 0xBFBFBF) && Near(At(image, 30, 39), 0xBFBFBF));
    CHECK(At(image, 9, 20) == 0xFFFFFF && At(image, 30, 41) == 0xFFFFFF && At(image, 60, 20) == 0xFFFFFF);
    Page("/F Do", half, {Form(shapes, "", "/K true")}, "group:knockout ");
    // What one leaves open, saves and clips, ends with it: the clip around it stays.
    for (const char* const open : {"q 10 10 60 60 re W n 0 0 1 rg 0 0 100 100 re f",
                                   "0 0 90 90 re W n q 5 5 60 60 re W n q 20 20 60 60 re W n"}) {
        image = Page(std::string("0 0 50 100 re W n /H gs /F Do /M gs 1 0 0 rg 0 0 100 100 re f"), half, {Form(open)});
        CHECK(At(image, 5, 95) != 0xFFFFFF && At(image, 70, 50) == 0xFFFFFF && At(image, 70, 95) == 0xFFFFFF);
    }
    // A mode deeper than the page's resources are searched for one is met while drawing: it starts again, as a group.
    std::vector<std::string> chain = {Form("1 g 0 0 1 1 re f", "", "/I true")};
    for (int next = 7; next <= 12; next++) {
        const std::string inner = "/Resources << /XObject << /F " + std::to_string(next) + " 0 R >> >>";
        chain.push_back(Form("/F Do", inner, nullptr));
    }
    chain.push_back(Form("/S gs 0 0 1 rg 0 0 100 100 re f", "/Resources << /ExtGState << /S << /BM /Screen >> >> >>",
                         nullptr));
    image = Page("/I Do 1 0 0 rg 0 0 50 100 re f /F Do", "<< /XObject << /I 5 0 R /F 6 0 R >> >>", chain);
    CHECK(At(image, 20, 50) == 0xFF00FF && At(image, 80, 50) == 0x0000FF);
    // The mode and the mask it is drawn with are its own, not of what it draws under other states.
    const std::string states = "<< /ExtGState << /M << /BM /Multiply >> /A << /SMask << /S /Alpha /G 6 0 R >> >> >> "
                               "/XObject << /F 5 0 R >> >>";
    const std::string mist = Form("/H gs 0 0 100 100 re f", "/Resources << /ExtGState << /H << /ca 0.5 >> >> >>");
    image = Page(yellow + "/M gs /F Do", states,
                 {Form("/A gs 1 0 0 rg 0 0 100 100 re f 0 1 0 rg 0 0 100 100 re f", "", "/I true"),
                  Form("0 0 100 100 re f")});
    CHECK(Near(At(image, 50, 50), 0x00FF00));
    image = Page("/A gs /F Do", states, {Form("/M gs 0 g 0 0 100 100 re f", "", "/I true"), mist});
    CHECK(Near(At(image, 50, 50), 0x7F7F7F));
    // A path that is under way when a form is drawn goes on after it.
    const std::string bow = "10 10 m 50 10 l ", rest = "90 10 90 90 v h W* f 1 0 0 rg 0 0 100 100 re f";
    const Image path = Page(bow + rest, half), across = Page(bow + "/F Do " + rest, half, {Form("0 0 m 5 90 l W n")});
    CHECK(path.pixels == across.pixels && At(path, 80, 40) == 0xFF0000);
    // Another kind of /Group says nothing.
    const std::string other = Stream(shapes, " /Subtype /Form /BBox [0 0 100 100] /Group << /S /Other >>");
    CHECK(Near(At(Page("/H gs /F Do", half, {other}), 50, 50), Rgb(0.5, 0.25, 0.75)));
    // One with a mode of its own that is not isolated, with a mode within, is drawn as if it were, and named.
    Page(yellow + "/M gs /F Do", half, {Form(multiplied, own)}, "group:modes ");
    Page(yellow + "/M gs /F Do", half, {Form(multiplied, own, "/I true")});
    Page(yellow + "/M gs /F Do", half, {Form(shapes)});
}

// The page is an isolated group on white paper: a mode sees the colours below as they are, not the paper that
// shows through them.
RGUI_TEST("pdf.blend_on_paper") {
    const double b[3] = {0.2, 0.9, 0.4}, s[3] = {0.6, 0.5, 0.7};
    for (const std::string mode : {"Multiply", "Darken", "Lighten", "Screen", "ColorBurn", "Exclusion"}) {
        const std::string states = "<< /ExtGState << /H << /ca 0.5 >> /G << /ca 1 /BM /" + mode + " >> >> >>";
        const Image image = Page("/H gs 0.2 0.9 0.4 rg 0 0 100 100 re f /G gs 0.6 0.5 0.7 rg 0 0 50 100 re f", states);
        double c[3];
        for (int i = 0; i < 3; i++) c[i] = 0.5 * s[i] + 0.5 * Blend(mode, b[i], s[i]);  // over nothing, and over b
        const bool ok = Near(At(image, 20, 50), Rgb(c[0], c[1], c[2])) && Near(At(image, 80, 50), Rgb(0.6, 0.95, 0.7));
        if (!ok) std::printf("  mode %s\n", mode.c_str());
        CHECK(ok);
    }
}

RGUI_TEST("pdf.soft_masks") {
    const auto masked = [](const std::string& mask, const std::string& group,
                           const std::string& content = "/G gs 0 g 0 0 100 100 re f",
                           const std::vector<std::string>& more = {}) {
        std::vector<std::string> extra = {group};
        extra.insert(extra.end(), more.begin(), more.end());
        const std::string states = "/G << /SMask << /G 5 0 R " + mask + " >> >> /N << /SMask /None >> /M << /BM /Screen >> /H << /ca 0.5 >>";
        return Page(content, "<< /ExtGState << " + states + " >> /XObject << /X 6 0 R >> >>", extra);
    };
    const std::string shapes = "0.5 g 0 0 50 50 re f 1 g 50 50 50 50 re f";
    // Luminosity on black; colours by their weights; what the group leaves out lets nothing through.
    Image image = masked("/S /Luminosity", Form(shapes));
    CHECK(Near(At(image, 20, 20), 0x7F7F7F) && At(image, 80, 80) == 0 && At(image, 20, 80) == 0xFFFFFF);
    image = masked("/S /Luminosity", Form("1 0 0 rg 0 0 50 100 re f 0 1 0 rg 50 0 50 100 re f"));
    CHECK(Near(At(image, 20, 20), Rgb(0.7, 0.7, 0.7)) && Near(At(image, 80, 20), Rgb(0.41, 0.41, 0.41)));
    // On /BC in the group's colour space, also beside the group's box.
    const std::string small = Stream("0 g 10 10 30 30 re f",
                                     " /Subtype /Form /BBox [0 0 50 50] /Group << /S /Transparency /CS /DeviceRGB >>");
    image = masked("/S /Luminosity /BC [1 1 1]", small);
    CHECK(At(image, 20, 20) == 0xFFFFFF && At(image, 45, 45) == 0 && At(image, 80, 80) == 0);
    // Alpha, whatever the colour; and through a function, which turns the outside too.
    image = masked("/S /Alpha", Form("1 g 0 0 50 50 re f"));
    CHECK(At(image, 20, 20) == 0 && At(image, 80, 80) == 0xFFFFFF);
    image = masked("/S /Alpha /TR << /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0.2] /N 1 >>", small);
    CHECK(Near(At(image, 20, 20), 0xCCCCCC) && At(image, 45, 45) == 0 && At(image, 80, 80) == 0);
    CHECK_EQ(At(masked("/S /Alpha /TR /Identity", small), 80, 80), 0xFFFFFFu);
    // It lies where the state was set, not where the shape is; /None ends it.
    image = masked("/S /Alpha", small,
                   "0.5 0 0 0.5 50 0 cm /G gs 2 0 0 2 -100 0 cm 0 g 0 0 100 100 re f /N gs 1 0 0 rg 0 90 9 9 re f");
    CHECK(At(image, 60, 10) == 0 && At(image, 20, 20) == 0xFFFFFF && At(image, 72, 10) == 0xFFFFFF);
    CHECK_EQ(At(image, 5, 95), 0xFF0000u);
    // One used for a small shape first, then for more.
    image = masked("/S /Luminosity", Form(shapes),
                   "/G gs 0 g 10 10 5 5 re f 60 60 5 5 re f 20 20 60 60 re f 90 90 10 10 re f");
    CHECK(Near(At(image, 12, 12), 0x7F7F7F) && At(image, 62, 62) == 0);
    CHECK(Near(At(image, 30, 30), 0x7F7F7F) && At(image, 95, 95) == 0);
    // The opacity around it is not the mask's.
    image = masked("/S /Luminosity", Form(shapes), "/H gs /G gs 0 g 0 0 100 100 re f");
    CHECK(Near(At(image, 20, 20), 0xBFBFBF) && Near(At(image, 80, 80), 0x808080));
    // Over a group as a whole, together with its mode; a form without a group hands it on.
    const std::vector<std::string> group = {Form("1 0 0 rg 0 0 100 100 re f 0 0 1 rg 0 0 100 100 re f")};
    image = masked("/S /Luminosity", Form(shapes), "/G gs /X Do", group);
    CHECK(Near(At(image, 20, 20), 0x8080FF) && At(image, 80, 80) == 0x0000FF && At(image, 20, 80) == 0xFFFFFF);
    image = masked("/S /Luminosity", Form(shapes), "1 0 0 rg 0 0 100 100 re f /G gs /M gs /X Do", group);
    CHECK(Near(At(image, 20, 20), 0xFF0080) && At(image, 80, 80) == 0xFF00FF && At(image, 20, 80) == 0xFF0000);
    image = masked("/S /Luminosity", Form(shapes), "/G gs /X Do", {Form("0 0 1 rg 0 0 100 100 re f", "", nullptr)});
    CHECK(Near(At(image, 20, 20), 0x8080FF) && At(image, 80, 80) == 0x0000FF && At(image, 20, 80) == 0xFFFFFF);
    // An image's own mask takes its place.
    const std::string data = " /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray";
    image = masked("/S /Luminosity", Form(shapes), "/G gs 100 0 0 100 0 0 cm /X Do",
                   {Stream(std::string(1, '\0'), data + " /SMask 7 0 R"), Stream("\x80", data)});
    CHECK(Near(At(image, 20, 20), 0x7F7F7F) && Near(At(image, 20, 80), 0x7F7F7F));
    // Its own clips are not the page's: an even-odd clip set by the operator that asks for the mask stays one.
    const std::string rings = "/G gs 1 1 0 rg 10 10 80 80 re 30 30 40 40 re W* f* 1 0 0 rg 0 0 100 100 re f";
    image = masked("/S /Alpha", Form("0 0 100 100 re W n 0 g 0 0 100 100 re f"), rings);
    CHECK(At(image, 20, 20) == 0xFF0000 && At(image, 50, 50) == 0xFFFFFF && At(image, 5, 5) == 0xFFFFFF);
    // What is drawn may be what the mask is made of, as a group and without.
    const std::string same = "/ExtGState << /G << /SMask << /S /Alpha /G 5 0 R >> >> >> /XObject << /F 5 0 R >>";
    for (const char* const kind : {"", static_cast<const char*>(nullptr)}) {
        image = Page("/G gs /F Do", "<< " + same + " >>", {Form("0 0 1 rg 10 10 60 60 re f", "", kind)});
        CHECK(At(image, 40, 40) == 0x0000FF && At(image, 80, 40) == 0xFFFFFF);
    }
    // Within itself, and without a group to draw: something, and an end.
    const std::string itself = "<< /ExtGState << /G << /SMask << /S /Alpha /G 5 0 R >> >> >> >>";
    Page("/G gs 0 g 0 0 100 100 re f", itself, {Form("/G gs 1 g 0 0 50 50 re f", "/Resources " + itself)}, "form-depth ");
    image = Page("/G gs 0 g 0 0 100 100 re f", "<< /ExtGState << /G << /SMask << /S /Alpha >> >> >> >>");
    CHECK_EQ(At(image, 50, 50), 0xFFFFFFu);
}

// Bands of a page with effects are its rows, on paper and as a group, whichever of them is drawn first.
RGUI_TEST("pdf.group_bands") {
    const std::string resources =
        "<< /ExtGState << /S << /BM /SoftLight >> /H << /ca 0.5 >> /M << /SMask << /S /Luminosity /G 6 0 R >> >> >> "
        "/XObject << /F 5 0 R >> >>";
    const std::string content =
        "q 0.2 0.5 0.7 rg 50 50 m 90 60 l 30 95 l f Q q /S gs 0.8 0.3 0.3 rg 10 80 m 80 85 l 40 99 l f Q "
        "q /H gs /F Do Q q /M gs 0 0 1 rg 5 5 m 95 10 l 50 70 l f Q q 0 g 10 2 m 30 3 l 20 20 l f Q";
    const std::vector<std::string> extra = {Form("1 0 0 rg 20 20 m 70 25 l 40 75 l f 0 1 0 rg 30 30 40 40 re f"),
                                            Form("0.8 g 0 0 m 100 0 l 50 60 l f")};
    const auto file = PdfFile::Parse(PagePdf(content, resources, 100, 100, extra), nullptr);
    CHECK(file != nullptr);
    if (!file) return;
    Image whole;
    CHECK(rgui::pdf::RenderPage(*file, 0, 300, whole, nullptr, TestEnvironment()));
    for (const bool upwards : {false, true}) {
        rgui::pdf::BandIndex index;
        for (int i = 0; i < 6; i++) {
            const int top = 50 * (upwards ? 5 - i : i);
            Image band;
            CHECK(rgui::pdf::RenderPageRows(*file, 0, 300, top, 50, band, nullptr, TestEnvironment(), &index));
            // But for the rounding of slanted edges, which are cut at a band's.
            bool same = band.pixels.size() == 300 * 50;
            for (size_t k = 0; same && k < band.pixels.size(); k++) {
                same = Near(band.pixels[k], whole.pixels[static_cast<size_t>(top) * 300 + k]);
            }
            if (!same) std::printf("  the band at %d differs\n", top);
            CHECK(same);
        }
    }
}

// Pages made to cost: each ends within about a second, by itself or at a limit.
RGUI_TEST("pdf.limits_groups") {
    const auto times = [](int count, const std::string& what) {
        std::string out;
        for (int i = 0; i < count; i++) out += what;
        return out;
    };
    const auto draw = [](const char* what, const std::string& pdf, const char* stop) {
        Image image;
        RenderStats stats;
        const auto file = PdfFile::Parse(pdf, nullptr);
        const std::clock_t start = std::clock();
        CHECK(file && rgui::pdf::RenderPage(*file, 0, 1200, image, &stats, TestEnvironment()));
        const double ms = 1000.0 * static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC;
        std::string names;
        for (const std::string& name : stats.unknown) names += name + " ";
        std::printf("  %s: %.0f ms, %.0f M pixels, %.0f M units, %s\n", what, ms, static_cast<double>(stats.pixels) / 1e6,
                    static_cast<double>(stats.decoded) / 1e6, names.c_str());
        CHECK(names.find(stop) != std::string::npos);
#ifdef NDEBUG
        CHECK(ms < 2500);
#endif
        return stats.pixels;
    };
    const std::string fill = "0.5 g 0 0 100 100 re f ";
    for (const char* const mode : {"Multiply", "SoftLight", "ColorBurn", "Hue"}) {
        const std::string resources = "<< /ExtGState << /G << /BM /" + std::string(mode) + " >> >> >>";
        draw(mode, PagePdf("/G gs " + times(1 << 16, fill), resources), "budget ");
    }
    const std::string shown = "<< /ExtGState << /G << /ca 0.9 >> >> /XObject << /F 5 0 R >> >>";
    draw("groups that draw nothing", PagePdf("/G gs " + times(1 << 16, "/F Do "), shown, 100, 100, {Form("")}), "budget ");
    // Strips a pixel wide, which are little but rows, and shapes of a pixel, little but a layer each.
    std::string strips, dots;
    for (int i = 0; i < 1000; i++) {
        const std::string at = std::to_string(i / 10) + "." + std::to_string(i % 10);
        strips += at + " 0 0.08 100 re f ";
        dots += at + " 50 0.08 0.08 re f ";
    }
    for (const char* const mode : {"Multiply", "Luminosity"}) {
        const std::string resources = "<< /ExtGState << /G << /BM /" + std::string(mode) + " >> >> >>";
        draw("strips a pixel wide", PagePdf("/G gs " + times(200, strips), resources), "budget ");
        draw("dots", PagePdf("/G gs " + times(200, dots), resources), "");
    }
    const std::string multiply = "<< /ExtGState << /G << /BM /Multiply >> >> >>";
    CHECK(draw("one strip", PagePdf("/G gs 50 0 0.08 100 re f", multiply), "") > 1200 * 64);
    // Forms within forms, each a layer: deeper than layers may be, and more pixels than they may hold.
    std::vector<std::string> deep;
    for (int i = 0; i < 20; i++) {
        deep.push_back(Form("/G gs /F Do " + fill, "/Resources << /ExtGState << /G << /ca 0.9 >> >> /XObject << /F " +
                                                       std::to_string(6 + std::min(i, 18)) + " 0 R >> >>"));
    }
    draw("groups nested deep", PagePdf("/G gs /F Do", shown, 100, 100, deep), "group-budget ");
    // Masks: many places of one, each a page's pixels, and each drawn by one that is drawn by the next.
    std::string moved;
    for (int i = 0; i < 20000; i++) moved += "1 0 0 1 0.001 0 cm /G gs " + fill;
    const std::string masked = "<< /ExtGState << /G << /SMask << /S /Luminosity /G 5 0 R >> >> >> >>";
    draw("a mask set at many places", PagePdf(moved, masked, 100, 100, {Form(fill)}), "budget ");
    std::string shapes = "/G gs ";
    for (int i = 0; i < 1000; i++) shapes += std::to_string(i % 97) + " " + std::to_string(i % 89) + " 2 2 re f ";
    CHECK(draw("a mask for many shapes", PagePdf(shapes, masked, 100, 100, {Form(fill)}), "") < 20 * 1440000);
    const std::string unused = times(1 << 18, "1 0 0 1 0.001 0 cm /G gs ");
    draw("masks set and not used", PagePdf(unused, masked, 100, 100, {Form(fill)}), "gs:SMask ");
    // Past so many places a new one is refused; one that is known is not.
    std::string places;
    for (int i = 0; i < 5000; i++) places += "q 1 0 0 1 " + std::to_string(i) + " 0 cm /G gs Q ";
    Image known;
    const std::string drawn = "/G gs " + places + "/G gs 0 g 0 0 100 100 re f";
    const auto file = PdfFile::Parse(PagePdf(drawn, masked, 100, 100, {Form("1 g 0 0 50 100 re f")}), nullptr);
    CHECK(file && rgui::pdf::RenderPage(*file, 0, 100, known, nullptr, TestEnvironment()));
    CHECK(At(known, 20, 50) == 0 && At(known, 80, 50) == 0xFFFFFF);
    std::vector<std::string> chain;
    for (int i = 0; i < 20; i++) {
        const std::string next = std::to_string(5 + (i + 1) % 20);
        chain.push_back(Form(times(8, "1 0 0 1 0.01 0 cm /G gs " + fill),
                             "/Resources << /ExtGState << /G << /SMask << /S /Alpha /G " + next + " 0 R >> >> >> >>"));
    }
    draw("masks through masks", PagePdf("/G gs " + fill, masked, 100, 100, chain), "budget ");
    // Isolated groups whose resources name each other: searched for blend modes once.
    std::string names;
    for (int i = 0; i < 2000; i++) names += "/X" + std::to_string(i) + " " + std::to_string(5 + i % 200) + " 0 R ";
    std::vector<std::string> web;
    for (int i = 0; i < 200; i++) web.push_back(Form("", "/Resources << /XObject << " + names + " >> >>", "/I true"));
    const std::string all = "<< /XObject << " + names + " >> >>";
    draw("resources that name each other", PagePdf(times(1 << 16, "/X0 Do /X1 Do /X2 Do "), all, 100, 100, web), "budget ");
}
