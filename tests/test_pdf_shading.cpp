// SPDX-License-Identifier: Apache-2.0
// Shadings of every type, by themselves and as patterns, against colours worked out by hand; meshes
// without gaps; and what hostile ones may cost.
#include "runner.h"

#include "pdf_testing.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

namespace {

using rgui::gfx::Image;
using rgui::pdf::PdfFile;
using rgui::pdf::RenderStats;
using rgui::pdftest::Compress;
using rgui::pdftest::PagePdf;
using rgui::pdftest::Stream;
using rgui::pdftest::TestEnvironment;

Image Render(const std::string& pdf, int width, RenderStats& stats) {
    Image image;
    const auto file = PdfFile::Parse(pdf, nullptr);
    CHECK(file != nullptr);
    if (file) CHECK(rgui::pdf::RenderPage(*file, 0, width, image, &stats, TestEnvironment()));
    return image;
}

// A page of 100 x 100 points, a pixel each, on which `shading` fills everything; `extra`: objects from 5 on.
Image Shaded(const std::string& shading, const std::vector<std::string>& extra = {}) {
    RenderStats stats;
    const std::string resources = "<< /Shading << /S " + shading + " >> >>";
    const Image image = Render(PagePdf("/S sh", resources, 100, 100, extra), 100, stats);
    for (const std::string& what : stats.unknown) std::printf("  not drawn: %s\n", what.c_str());
    CHECK(stats.unknown.empty());
    return image;
}

// The pixel whose centre is at (x + 0.5, y + 0.5) points from the page's lower left corner.
uint32_t At(const Image& image, int x, int y) {
    return image.pixels[static_cast<size_t>(99 - y) * 100 + static_cast<size_t>(x)] & 0xFFFFFF;
}

bool Near(uint32_t a, uint32_t b, int most = 3) {
    for (int shift = 0; shift < 24; shift += 8) {
        if (std::abs(static_cast<int>(a >> shift & 255) - static_cast<int>(b >> shift & 255)) > most) {
            std::printf("  colour %06x, expected %06x\n", a, b);
            return false;
        }
    }
    return true;
}

uint32_t Gray(double level) {
    return static_cast<uint32_t>(std::clamp(level, 0.0, 1.0) * 255 + 0.5) * 0x010101u;
}

const char kRamp[] = " /ColorSpace /DeviceGray /Function << /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1 >> ";

// The later of the circles between and beyond two that (x, y) lies on, or -1000.
double OnCircle(const double (&c)[6], double x, double y, bool before, bool past) {
    const double dx = c[3] - c[0], dy = c[4] - c[1], dr = c[5] - c[2], px = x - c[0], py = y - c[1];
    const double a = dx * dx + dy * dy - dr * dr, b = px * dx + py * dy + c[2] * dr, k = px * px + py * py - c[2] * c[2];
    std::vector<double> roots;
    if (std::abs(a) < 1e-9) {
        roots = {k / (2 * b)};
    } else if (b * b - a * k >= 0) {
        const double root = std::sqrt(b * b - a * k);
        roots = {(b + root) / a, (b - root) / a};
        if (roots[0] < roots[1]) std::swap(roots[0], roots[1]);
    }
    for (const double t : roots) {
        if (c[2] + t * dr >= 0 && (t >= 0 || before) && (t <= 1 || past)) return t;
    }
    return -1000;
}

// A mesh's data: numbers of 8 bits and points of 16 on [0, 100].
struct Mesh {
    std::string data;
    Mesh& Byte(int v) {
        data += static_cast<char>(v);
        return *this;
    }
    Mesh& Point(double x, double y) {
        for (const double v : {x, y}) {
            const int k = static_cast<int>(v / 100 * 65535 + 0.5);
            Byte(k >> 8).Byte(k & 255);
        }
        return *this;
    }
    std::string Object(int type, const std::string& extra = "", const std::string& colors = "0 1 0 1 0 1") const {
        return Stream(Compress(data), " /Filter /FlateDecode /ShadingType " + std::to_string(type) + " /BitsPerCoordinate 16" +
                                          " /BitsPerComponent 8 /BitsPerFlag 8 /Decode [0 100 0 100 " + colors + "]" + extra);
    }
};
const char kRgb[] = " /ColorSpace /DeviceRGB";

} // namespace

RGUI_TEST("pdf.shading_radial") {
    // One within the other, about one centre, growing and shrinking, then those that are not, and that touch;
    // every way to extend.
    const double sets[][6] = {{50, 50, 0, 50, 50, 40},   {50, 50, 30, 50, 50, 5},  {40, 55, 5, 50, 50, 45},
                              {50, 50, 45, 60, 40, 8},   {35, 50, 0, 50, 50, 40},  {20, 50, 10, 75, 50, 20},
                              {20, 20, 15, 80, 70, 15},  {30, 50, 5, 60, 50, 35},  {30, 50, 5, 59.9, 50, 35},
                              {70, 30, 25, 30, 60, 0},   {30.3, 50, 10.1, 60.6, 50, 40.4}};
    for (const auto& c : sets) {
        for (int extend = 0; extend < 4; extend++) {
            std::string shading = "<< /ShadingType 3 /Coords [";
            for (const double v : c) shading += std::to_string(v) + " ";
            const bool before = extend & 1, past = extend & 2;
            shading += std::string("] /Extend [") + (before ? "true " : "false ") + (past ? "true]" : "false]") + kRamp + ">>";
            const Image image = Shaded(shading);
            int off = 0;
            for (int y = 0; y < 100; y++) {
                for (int x = 0; x < 100; x++) {
                    // Pixels at the edge of what is painted may be off either way.
                    bool same = true;
                    const double t = OnCircle(c, x + 0.5, y + 0.5, before, past);
                    for (const double dx : {-0.02, 0.02}) {
                        for (const double dy : {-0.02, 0.02}) {
                            const double beside = OnCircle(c, x + 0.5 + dx, y + 0.5 + dy, before, past);
                            same = same && std::abs(beside - t) < 0.05;
                        }
                    }
                    const int got = static_cast<int>(At(image, x, y) & 255);
                    const int want = t < -999 ? 255 : static_cast<int>(Gray(t) & 255);
                    if (same && std::abs(got - want) > 3) off++;
                }
            }
            if (off > 0) std::printf("  %s: %d pixels off\n", shading.c_str(), off);
            CHECK_EQ(off, 0);
        }
    }
}

// The ends of an axis, of its domain and of what it extends to; a background is a pattern's alone.
RGUI_TEST("pdf.shading_axial") {
    const std::string axis = "<< /ShadingType 2 /ColorSpace /DeviceGray /Coords [20 0 80 0] /Background [0.5] /Domain [1 3] "
                             "/Function << /FunctionType 2 /Domain [1 3] /C0 [0.2] /C1 [0.4] /N 1 >> /Extend ";
    const Image before = Shaded(axis + "[true false] >>"), past = Shaded(axis + "[false true] >>");
    CHECK(Near(At(before, 5, 50), Gray(0.4), 1) && Near(At(past, 95, 50), Gray(0.8), 1));
    CHECK(At(before, 95, 50) == 0xFFFFFF && At(past, 5, 50) == 0xFFFFFF);
    for (const int x : {21, 50, 78}) CHECK(Near(At(before, x, 50), Gray(0.4 + 0.4 * (x + 0.5 - 20) / 60), 1));
    // The same shading by itself and as a pattern, whose background is its own.
    RenderStats stats;
    const std::string shading = axis + "[false false] >>";
    const Image both = Render(PagePdf("/S sh /Pattern cs /P scn 0 0 100 50 re f 0 50 100 10 re W n /S sh",
                                      "<< /Shading << /S 5 0 R >> /Pattern << /P << /PatternType 2 /Shading 5 0 R >> >> >>",
                                      100, 100, {shading}), 100, stats);
    CHECK(At(both, 5, 90) == 0xFFFFFF && At(both, 5, 55) == 0xFFFFFF);
    CHECK(Near(At(both, 5, 20), Gray(0.5), 1));
}

RGUI_TEST("pdf.shading_function") {
    const std::string product = Stream("{ mul 0 }", " /FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1]");
    const std::string two = Stream("{ 0 }", " /FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1]");
    // Red along x, green along y, over the middle of the page; nothing around it.
    const Image image = Shaded("<< /ShadingType 1 /ColorSpace /DeviceRGB /Matrix [50 0 0 50 25 25] /Function 5 0 R >>", {two});
    CHECK_EQ(At(image, 10, 50), 0xFFFFFFu);
    CHECK_EQ(At(image, 50, 76), 0xFFFFFFu);
    CHECK(Near(At(image, 25, 25), 0x030300, 1));
    CHECK(Near(At(image, 74, 50), 0xFC8200, 1));
    // A domain of its own, two functions of an output each, a box.
    const Image boxed = Shaded("<< /ShadingType 1 /ColorSpace [/DeviceN [/A /B] /DeviceRGB 5 0 R] /Domain [0 100 0 1] "
                               "/Matrix [1 0 0 100 0 0] /BBox [20 10 60 90] /Function [6 0 R 7 0 R] >>",
                               {two, Stream("{ pop 100 div }", " /FunctionType 4 /Domain [0 100 0 1] /Range [0 1]"),
                                Stream("{ exch pop }", " /FunctionType 4 /Domain [0 100 0 1] /Range [0 1]")});
    CHECK(Near(At(boxed, 40, 50), 0x678100, 1));
    CHECK(At(boxed, 19, 50) == 0xFFFFFF && At(boxed, 60, 50) == 0xFFFFFF);
    CHECK(At(boxed, 40, 9) == 0xFFFFFF && At(boxed, 40, 90) == 0xFFFFFF);
    CHECK(At(boxed, 20, 10) != 0xFFFFFF && At(boxed, 59, 89) != 0xFFFFFF);
}

RGUI_TEST("pdf.shading_triangles") {
    // Two triangles by their flags, the second beside the side of the last two corners.
    Mesh free;
    free.Byte(0).Point(0, 0).Byte(255).Byte(0).Byte(0);
    free.Byte(0).Point(100, 0).Byte(0).Byte(255).Byte(0);
    free.Byte(0).Point(0, 100).Byte(0).Byte(0).Byte(255);
    free.Byte(1).Point(100, 100).Byte(255).Byte(255).Byte(255);
    const Image image = Shaded("5 0 R", {free.Object(4, kRgb)});
    CHECK(Near(At(image, 0, 0), 0xFC0101));
    CHECK(Near(At(image, 98, 0), 0x03FB01));
    CHECK(Near(At(image, 49, 49), 0x038080));
    CHECK(Near(At(image, 99, 99), 0xFDFEFE));
    // A lattice whose colours are inputs of a function, from 0 to 255.
    Mesh lattice;
    for (const double y : {0.0, 50.0, 100.0}) {
        for (const double x : {0.0, 100.0}) lattice.Point(x, y).Byte(static_cast<int>(x * 2.55));
    }
    const Image gray = Shaded("5 0 R", {lattice.Object(5, " /VerticesPerRow 2 /ColorSpace /DeviceGray /Function << /FunctionType 2 "
                                                          "/Domain [0 255] /C0 [1] /C1 [0.99607843] /N 1 >>", "0 255")});
    for (const int x : {0, 30, 99}) CHECK(Near(At(gray, x, 3 * x / 4 + 5), Gray(1 - (x + 0.5) / 100)));
}

// A vertex or a patch that is not all there is not drawn: files leave an end of line behind their data.
RGUI_TEST("pdf.shading_data_ends") {
    Mesh triangle, patch;
    triangle.Byte(0).Point(30, 30).Byte(255).Byte(0).Byte(0).Byte(0).Point(90, 40).Byte(0).Byte(255).Byte(0);
    triangle.Byte(0).Point(50, 90).Byte(0).Byte(0).Byte(255);
    patch.Byte(0).Point(40, 40).Point(40, 50).Point(40, 60).Point(40, 70).Point(50, 70).Point(60, 70).Point(70, 70);
    patch.Point(70, 60).Point(70, 50).Point(70, 40).Point(60, 40).Point(50, 40);
    for (int i = 0; i < 12; i++) patch.Byte(20 * i);
    const std::pair<const Mesh&, int> meshes[] = {{triangle, 4}, {patch, 6}};
    for (const auto& [mesh, type] : meshes) {
        const Image whole = Shaded("5 0 R", {mesh.Object(type, kRgb)});
        CHECK(At(whole, 55, 50) != 0xFFFFFF && At(whole, 10, 10) == 0xFFFFFF);
        for (const char* const rest : {"\n", "\r\n", "\1\2\3\4\5"}) {
            Mesh longer = mesh;
            longer.data += rest;
            CHECK(Shaded("5 0 R", {longer.Object(type, kRgb)}).pixels == whole.pixels);
        }
    }
}

// Between the corners of a mesh colours are those of its space, as along an axis whose function gives them.
RGUI_TEST("pdf.shading_mesh_spaces") {
    const std::string spot = " /ColorSpace [/Separation /Spot /DeviceCMYK << /FunctionType 2 /Domain [0 1] /C0 [0 0 0 0] "
                             "/C1 [0 1 1 0] /N 3 >>]";
    const std::string inks = Stream("{ 2 copy mul 3 1 roll dup mul exch dup dup mul mul 0 }",
                                    " /FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1 0 1]");
    const struct {
        std::string space, decode, function;
        std::vector<int> left, right;
    } sets[] = {{" /ColorSpace /DeviceCMYK", "0 1 0 1 0 1 0 1", "/C0 [1 0 0 0] /C1 [0 0 1 0.2]",
                 {255, 0, 0, 0}, {0, 0, 255, 51}},
                {" /ColorSpace [/Lab << /WhitePoint [0.95 1 1.09] /Range [-100 100 -100 100] >>]",
                 "0 100 -100 100 -100 100", "/C0 [40 60 -80] /C1 [80 -60 60]", {102, 204, 26}, {204, 51, 204}},
                {" /ColorSpace [/DeviceN [/A /B] /DeviceCMYK 6 0 R]", "0 1 0 1", "/C0 [1 0] /C1 [0 1]", {255, 0}, {0, 255}},
                {spot, "0 1", "/C0 [0] /C1 [1]", {0}, {255}},
                {" /ColorSpace /DeviceRGB", "0 1 0 1 0 1", "/C0 [1 0 0.2] /C1 [0 0.6 1]", {255, 0, 51}, {0, 153, 255}}};
    for (const auto& set : sets) {
        const std::string axial = "<< /ShadingType 2 /Coords [0 0 100 0]" + set.space +
                                  " /Function << /FunctionType 2 /Domain [0 1] " + set.function + " /N 1 >> >>";
        const Image axis = Shaded(axial, {"null", inks});
        const auto colored = [](Mesh& mesh, const std::vector<int>& numbers) {
            for (const int number : numbers) mesh.Byte(number);
        };
        Mesh lattice, patch;
        for (const double y : {0.0, 100.0}) {
            colored(lattice.Point(0, y), set.left);
            colored(lattice.Point(100, y), set.right);
        }
        const double k = 100.0 / 3;
        patch.Byte(0).Point(0, 0).Point(0, k).Point(0, 2 * k).Point(0, 100).Point(k, 100).Point(2 * k, 100).Point(100, 100);
        patch.Point(100, 2 * k).Point(100, k).Point(100, 0).Point(2 * k, 0).Point(k, 0);
        for (const auto* const numbers : {&set.left, &set.left, &set.right, &set.right}) colored(patch, *numbers);
        const Image drawn[] = {Shaded("5 0 R", {lattice.Object(5, set.space + " /VerticesPerRow 2", set.decode), inks}),
                               Shaded("5 0 R", {patch.Object(6, set.space, set.decode), inks})};
        for (const Image& image : drawn) {
            for (int x = 0; x < 100; x++) CHECK(Near(At(image, x, 37), At(axis, x, 37), 3));
        }
    }
}

// More inks than a corner holds are mixed as they are seen, and named.
RGUI_TEST("pdf.shading_mesh_inks") {
    const auto drawn = [](const std::string& space, int inks, const std::string& program, RenderStats& stats) {
        Mesh lattice;
        std::string decode;
        for (int i = 0; i < inks; i++) decode += " 0 1";
        for (const double y : {0.0, 100.0}) {
            for (const double x : {0.0, 100.0}) {
                lattice.Point(x, y);
                for (int i = 0; i < inks; i++) lattice.Byte(x > 0 ? 255 : 0);
            }
        }
        const std::string named = " /VerticesPerRow 2 /ColorSpace [/DeviceN [" + space + "] /DeviceGray 6 0 R]";
        const std::string mesh = lattice.Object(5, named, decode);
        std::string domain;
        for (int i = 0; i < inks; i++) domain += "0 1 ";
        const std::string function = Stream(program, " /FunctionType 4 /Domain [" + domain + "] /Range [0 1]");
        return Render(PagePdf("/S sh", "<< /Shading << /S 5 0 R >> >>", 100, 100, {mesh, function}), 100, stats);
    };
    RenderStats stats;
    const Image five = drawn("/A /B /C /D /E", 5, "{ pop pop pop pop dup mul 1 exch sub }", stats);
    CHECK(stats.unknown == std::vector<std::string>{"shading:inks"} && Near(At(five, 50, 50), 0x7E7E7E));
    const Image four = drawn("/A /B /C /D", 4, "{ pop pop pop dup mul 1 exch sub }", stats);
    CHECK(stats.unknown.empty() && Near(At(four, 50, 50), Gray(1 - 0.505 * 0.505)));
}

// The corners of a mesh in many colours, whose triangles are cut differently, leave no gap between them.
RGUI_TEST("pdf.shading_mesh_cuts") {
    uint32_t seed = 5;
    const auto next = [&seed](int most) {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<int>((seed >> 16) % static_cast<uint32_t>(most));
    };
    for (int round = 0; round < 20; round++) {
        Mesh mesh;
        for (int y = 0; y < 5; y++) {
            for (int x = 0; x < 5; x++) {
                const auto place = [&](int i) { return i == 0 || i == 4 ? 25.0 * i : 25.0 * i + next(1600) / 100.0 - 8; };
                mesh.Point(place(x), place(y)).Byte(next(256)).Byte(next(256)).Byte(255);  // blue, never white
            }
        }
        const std::string three = " /VerticesPerRow 5 /ColorSpace [/DeviceN [/A /B /C] /DeviceRGB 6 0 R]";
        const Image image = Shaded("5 0 R", {mesh.Object(5, three),
                                             Stream("{ dup mul exch dup mul exch 3 2 roll dup mul 3 1 roll pop 0.2 }",
                                                    " /FunctionType 4 /Domain [0 1 0 1 0 1] /Range [0 1 0 1 0 1]")});
        CHECK_EQ(std::count(image.pixels.begin(), image.pixels.end(), 0xFFFFFFFFu), std::ptrdiff_t(0));
    }
}

// What a shading takes is paid, its colours are as many as can be told apart, and a pixel it covers less than
// wholly at its far side is there.
RGUI_TEST("pdf.shading_steps") {
    RenderStats stats;
    const std::string ramp = std::string("<< /ShadingType 2 /Coords [0 0 100 0]") + kRamp + ">>";
    const Image wide = Render(PagePdf("/S sh", "<< /Shading << /S " + ramp + " >> >>"), 1000, stats);
    int colors = 1;
    for (size_t x = 1; x < 1000; x++) colors += wide.pixels[x] != wide.pixels[x - 1];
    CHECK_EQ(colors, 256);
    CHECK(stats.decoded > 1024 * 10);
    std::string points;
    for (int y = 0; y < 2; y++) {
        for (int x = 0; x < 1000; x++) points += {static_cast<char>(x * 255 / 999), static_cast<char>(255 * y), '\0'};
    }
    const std::string lattice = Stream(points, " /ShadingType 5 /VerticesPerRow 1000 /BitsPerCoordinate 8 /BitsPerComponent 8 "
                                               "/Decode [0 99.6 0 99.6 0 1] /ColorSpace /DeviceGray");
    const Image dark = Render(PagePdf("/S sh", "<< /Shading << /S 5 0 R >> >>", 100, 100, {lattice}), 100, stats);
    CHECK(At(dark, 99, 0) == 0 && At(dark, 0, 98) == 0 && At(dark, 99, 98) == 0);
    CHECK(stats.decoded > 2000 * 60 && stats.geometry >= 1998);
}

// Numbers of any width, and vertices that end within a byte.
RGUI_TEST("pdf.shading_bits") {
    std::string bits;
    const auto put = [&bits](uint32_t value, int width) {
        for (int i = width - 1; i >= 0; i--) bits += static_cast<char>('0' + (value >> i & 1));
    };
    for (const int coordinate : {12, 24, 32}) {
        bits.clear();
        const double most = static_cast<double>((uint64_t(1) << coordinate) - 1);
        const int points[][3] = {{0, 0, 0}, {100, 0, 1}, {0, 100, 2}, {100, 100, 3}};  // the last beside the side b c
        for (const auto& point : points) {
            put(point[2] == 3 ? 1 : 0, 2);
            for (int i = 0; i < 2; i++) put(static_cast<uint32_t>(point[i] / 100.0 * most + 0.5), coordinate);
            for (int i = 0; i < 3; i++) put(point[2] == i || point[2] == 3 ? 15 : 0, 4);
            while (bits.size() % 8 != 0) bits += '1';
        }
        std::string data;
        for (size_t i = 0; i < bits.size(); i += 8) data += static_cast<char>(std::stoi(bits.substr(i, 8), nullptr, 2));
        const std::string entries = " /ShadingType 4 /BitsPerCoordinate " + std::to_string(coordinate) +
                                    " /BitsPerComponent 4 /BitsPerFlag 2 /Decode [0 100 0 100 0 1 0 1 0 1]" + kRgb;
        const Image image = Shaded("5 0 R", {Stream(data, entries)});
        CHECK(Near(At(image, 0, 0), 0xFC0101) && Near(At(image, 98, 0), 0x03FB01) && Near(At(image, 0, 98), 0x0301FB));
        CHECK(Near(At(image, 99, 99), 0xFDFEFE) && Near(At(image, 99, 50), 0x80FF80));
    }
}

RGUI_TEST("pdf.shading_patches") {
    // A square whose sides are straight: colours are those of its corners, mixed.
    const auto square = [](Mesh& mesh, double x0, double y0, double side, double bulge) {
        const double t = side / 3;
        mesh.Byte(0).Point(x0, y0).Point(x0 + bulge, y0 + t).Point(x0 - bulge, y0 + 2 * t).Point(x0, y0 + side);
        mesh.Point(x0 + t, y0 + side).Point(x0 + 2 * t, y0 + side).Point(x0 + side, y0 + side);
        mesh.Point(x0 + side - bulge, y0 + 2 * t).Point(x0 + side + bulge, y0 + t).Point(x0 + side, y0);
        mesh.Point(x0 + 2 * t, y0).Point(x0 + t, y0);
    };
    Mesh coons;
    square(coons, 20, 20, 60, 0);
    coons.Byte(255).Byte(0).Byte(0).Byte(0).Byte(255).Byte(0).Byte(0).Byte(0).Byte(255).Byte(255).Byte(255).Byte(0);
    const Image image = Shaded("5 0 R", {coons.Object(6, kRgb)});
    CHECK_EQ(At(image, 19, 50), 0xFFFFFFu);
    CHECK(Near(At(image, 20, 20), 0xFD0200));
    CHECK(Near(At(image, 20, 79), 0x02FD00));
    CHECK(Near(At(image, 79, 79), 0x0202FB));
    CHECK(Near(At(image, 79, 20), 0xFFFB02, 5));
    CHECK(Near(At(image, 50, 50), 0x808040));
    // The same as a tensor-product patch, with a second patch at its right side.
    Mesh tensor;
    square(tensor, 10, 30, 30, 0);
    tensor.Point(20, 40).Point(20, 50).Point(30, 50).Point(30, 40);
    tensor.Byte(0).Byte(0).Byte(255).Byte(255);
    tensor.Byte(2).Point(50, 30).Point(60, 30).Point(70, 30).Point(70, 40).Point(70, 50).Point(70, 60);
    tensor.Point(60, 60).Point(50, 60);
    tensor.Point(50, 50).Point(50, 40).Point(60, 40).Point(60, 50);
    tensor.Byte(0).Byte(0);
    const Image two = Shaded("5 0 R", {tensor.Object(7, " /ColorSpace /DeviceGray", "0 1")});
    CHECK(Near(At(two, 24, 45), Gray(14.5 / 30)));
    CHECK(Near(At(two, 40, 45), Gray(29.5 / 30)));
    CHECK(Near(At(two, 54, 45), Gray(15.5 / 30)));
    CHECK_EQ(At(two, 70, 45), 0xFFFFFFu);

    // A patch at a side of the last one is the patch that repeats the points and colours of that side.
    const double first[12][2] = {{35, 35}, {30, 45}, {40, 55}, {35, 65}, {45, 60}, {55, 70},
                                 {65, 65}, {70, 55}, {60, 45}, {65, 35}, {55, 40}, {45, 30}};
    const double rest[8][2] = {{52, 80}, {60, 95}, {85, 90}, {97, 85}, {90, 60}, {95, 30}, {85, 10}, {60, 20}};
    const int levels[4] = {0, 80, 160, 220};
    for (int side = 1; side <= 3; side++) {
        Mesh joined, repeated;
        for (Mesh* mesh : {&joined, &repeated}) {
            mesh->Byte(0);
            for (const auto& point : first) mesh->Point(point[0], point[1]);
            for (const int level : levels) mesh->Byte(level);
            mesh->Byte(mesh == &joined ? side : 0);
            for (int i = 0; i < 4 && mesh == &repeated; i++) {
                const double(&point)[2] = first[(3 * side + i) % 12];
                mesh->Point(point[0], point[1]);
            }
            for (const auto& point : rest) mesh->Point(point[0], point[1]);
            for (int i = 0; i < 2 && mesh == &repeated; i++) mesh->Byte(levels[(side + i) % 4]);
            mesh->Byte(100).Byte(30);
        }
        const auto drawn = [](const Mesh& mesh) {
            return Shaded("5 0 R", {mesh.Object(6, " /ColorSpace /DeviceGray", "0 1")});
        };
        CHECK(drawn(joined).pixels == drawn(repeated).pixels);
    }

    // A patch folded over itself: the part of the greater v is on top (section 8.7.4.5.7).
    Mesh fold;
    fold.Byte(0).Point(0, 0).Point(0, 100).Point(0, 100).Point(0, 25).Point(33, 25).Point(66, 25).Point(100, 25);
    fold.Point(100, 100).Point(100, 100).Point(100, 0).Point(66, 0).Point(33, 0).Byte(0).Byte(255).Byte(255).Byte(0);
    const Image folded = Shaded("5 0 R", {fold.Object(6, " /ColorSpace /DeviceGray", "0 1")});
    CHECK((At(folded, 50, 50) & 255) > 180 && (At(folded, 50, 10) & 255) < 20);

    // A bent side is its curve at any size.
    Mesh bent;
    bent.Byte(0).Point(0, 0).Point(0, 33).Point(0, 67).Point(0, 100).Point(33, 100).Point(67, 100).Point(100, 100);
    bent.Point(100, 67).Point(100, 33).Point(100, 0).Point(100, 80).Point(0, 80).Byte(0).Byte(0).Byte(0).Byte(0);
    RenderStats stats;
    const Image curve = Render(PagePdf("/S sh", "<< /Shading << /S 5 0 R >> >>", 100, 100,
                                       {bent.Object(6, " /ColorSpace /DeviceGray", "0 1")}), 1000, stats);
    for (int i = 20; i <= 80; i++) {
        const double t = i / 100.0, s = 1 - t;
        const int x = static_cast<int>(1000 * (3 * s * t * t + t * t * t));
        const auto below = [&](double by) {
            const int row = 999 - static_cast<int>(2400 * s * t + by);
            return curve.pixels[static_cast<size_t>(row) * 1000 + static_cast<size_t>(x)];
        };
        CHECK(below(1.8) == 0xFF000000u && below(-1.8) == 0xFFFFFFFFu);
    }

    // Patches whose sides bend more and less leave no gap where they meet, whatever each is divided into.
    for (int round = 0; round < 24; round++) {
        Mesh wall;
        const double bends[] = {0, 0.1 * round, 0.5 * round, 0.02 * round, 0}, t = 25.0 / 3;
        for (int cell = 0; cell < 16; cell++) {
            const double x = 25 * (cell % 4), y = 25 * (cell / 4), left = bends[cell % 4], right = bends[cell % 4 + 1];
            wall.Byte(0).Point(x, y).Point(x + left, y + t).Point(x - left, y + 2 * t).Point(x, y + 25);
            wall.Point(x + t, y + 25).Point(x + 2 * t, y + 25).Point(x + 25, y + 25);
            wall.Point(x + 25 - right, y + 2 * t).Point(x + 25 + right, y + t);
            wall.Point(x + 25, y).Point(x + 2 * t, y).Point(x + t, y).Byte(0).Byte(0).Byte(0).Byte(0);
        }
        const Image filled = Shaded("5 0 R", {wall.Object(6, " /ColorSpace /DeviceGray", "0 1")});
        CHECK_EQ(std::count(filled.pixels.begin(), filled.pixels.end(), 0xFF000000u), std::ptrdiff_t(100 * 100));
    }
}

// Patterns lie where the content that names them does, whatever the CTM is when they are painted with.
RGUI_TEST("pdf.shading_patterns") {
    const std::string ramp = std::string("/Shading << /ShadingType 2 /Coords [0 0 100 0]") + kRamp;
    const std::string axial = "<< /PatternType 2 " + ramp + ">> >>";
    const std::string ground = "<< /PatternType 2 /Matrix [0.5 0 0 1 20 0] " + ramp + "/Background [0.4] >> >>";
    const std::string resources = "<< /Pattern << /P " + axial + " /G " + ground + " /T << /PatternType 1 >> "
                                  "/E << /PatternType 2 /ExtGState << /ca 0.5 >> " + ramp + ">> >> >> "
                                  "/XObject << /F 5 0 R >> /ExtGState << /H << /ca 0.5 >> >> >>";
    const std::string form = Stream("/Pattern cs /P scn 0 0 100 10 re f",
                                    " /Subtype /Form /BBox [0 0 100 100] /Matrix [0.5 0 0 1 10 0] "
                                    "/Resources << /Pattern << /P " + axial + " >> >>");
    RenderStats stats;
    const Image image = Render(PagePdf("/Pattern cs /P scn q 0.1 0 0 0.1 0 0 cm 0 900 1000 100 re f Q "
                                       "/Pattern CS /P SCN 10 w 0 75 m 100 75 l S  /G scn 0 50 100 10 re f  "
                                       "/H gs /P scn 0 30 100 10 re f  q 1 0 0 1 0 0 cm /F Do Q  "
                                       "/P scn 0 15 100 4 re f  0 0 1 rg 90 0 10 10 re f",
                                       resources, 100, 100, {form}),
                               100, stats);
    CHECK(stats.unknown.empty());
    for (const int x : {5, 50, 95}) {
        const double t = (x + 0.5) / 100;
        CHECK(Near(At(image, x, 95), Gray(t)));
        CHECK(Near(At(image, x, 75), Gray(t)));
        CHECK(Near(At(image, x, 35), Gray(0.5 + t / 2)) && Near(At(image, x, 17), Gray(0.5 + t / 2)));
        CHECK(Near(At(image, x, 55), x == 50 ? Gray(0.61) : Gray(0.4)));
    }
    CHECK_EQ(At(image, 5, 5), 0xFFFFFFu);
    CHECK(Near(At(image, 40, 5), Gray(0.5 + 0.61 / 2)));
    CHECK(Near(At(image, 95, 5), 0x8080FF));

    // Text, from the glyph cache and as outlines, takes the colours of where it stands.
    const std::string font = "/Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >>";
    const std::string words = "BT /F1 40 Tf 0 50 Td (HHH) Tj ET BT /F1 40 Tf 1 0 0.02 1 0 0 Tm (HHH) Tj ET";
    const std::string both = "<< /Pattern << /P " + axial + " >> " + font + " >>";
    const Image text = Render(PagePdf("/Pattern cs /P scn " + words, both, 100, 100), 100, stats);
    if (stats.unknown.empty()) {
        for (const int y : {20, 70}) {
            int left = 255, right = 255;
            for (int x = 0; x < 20; x++) left = std::min(left, static_cast<int>(At(text, x, y) & 255));
            for (int x = 65; x < 90; x++) right = std::min(right, static_cast<int>(At(text, x, y) & 255));
            CHECK(left < 30 && right > 150 && right < 240);
        }
    }
    // What is not drawn is named.
    Render(PagePdf("/Pattern cs /T scn 0 0 9 9 re f /X scn 0 0 9 9 re f /E scn", resources, 100, 100, {form}), 100, stats);
    CHECK((stats.unknown == std::vector<std::string>{"pattern:tiling", "pattern:missing", "pattern:ExtGState"}));
}

// The rows of a page drawn by themselves are those of the whole page.
RGUI_TEST("pdf.shading_bands") {
    Mesh patch;
    patch.Byte(0).Point(5, 5).Point(20, 35).Point(0, 65).Point(5, 95).Point(35, 80).Point(65, 99).Point(95, 95);
    patch.Point(80, 65).Point(99, 35).Point(95, 5).Point(65, 20).Point(35, 0).Byte(0).Byte(90).Byte(255).Byte(30);
    const std::string shadings = std::string("/A << /ShadingType 2 /Coords [10 20 80 90]") + kRamp + ">> /R << /ShadingType 3 "
                                 "/Extend [true true] /Coords [40 45 10 50 50 40]" + kRamp + ">> /M 5 0 R";
    const auto file = PdfFile::Parse(PagePdf("/R sh /A sh /Pattern cs /P scn 20 20 60 60 re f 0 40 100 9 re W n /M sh",
                                             "<< /Shading << " + shadings + " >> /Pattern << /P << /PatternType 2 /Matrix "
                                             "[0.7 0.1 0 0.7 20 10] /Shading 5 0 R >> >> >>", 100, 100,
                                             {patch.Object(6, kRamp, "0 1")}), nullptr);
    Image whole, band;
    RenderStats stats;
    CHECK(rgui::pdf::RenderPage(*file, 0, 300, whole, &stats, TestEnvironment()));
    CHECK(stats.unknown.empty());
    for (int top = 0; top < 300; top += 75) {
        CHECK(rgui::pdf::RenderPageRows(*file, 0, 300, top, 75, band, &stats, TestEnvironment()));
        CHECK(std::equal(band.pixels.begin(), band.pixels.end(), whole.pixels.begin() + 300 * top));
    }
}

RGUI_TEST("pdf.shading_malformed") {
    const auto unknown = [](const std::string& shading, const std::vector<std::string>& extra = {}) {
        RenderStats stats;
        Render(PagePdf("/S sh", "<< /Shading << /S " + shading + " >> >>", 100, 100, extra), 50, stats);
        return stats.unknown.empty() ? std::string() : stats.unknown.front();
    };
    const std::string ramp = kRamp;
    CHECK_EQ(unknown("42"), std::string("shading:missing"));
    CHECK_EQ(unknown("<< /ShadingType 9 " + ramp + ">>"), std::string("shading:9"));
    CHECK_EQ(unknown("<< /ShadingType 2 /Coords [1 2 3] " + ramp + ">>"), std::string("shading:coords"));
    CHECK_EQ(unknown("<< /ShadingType 3 /Coords [1 2 -3 4 5 6] " + ramp + ">>"), std::string("shading:coords"));
    CHECK_EQ(unknown("<< /ShadingType 2 /Coords [0 0 1 1] /ColorSpace /DeviceRGB /Function << /FunctionType 2 /N 1 >> >>"),
             std::string("shading:function"));
    CHECK_EQ(unknown("<< /ShadingType 4 " + ramp + ">>"), std::string("shading:data"));
    CHECK_EQ(unknown("5 0 R", {Stream("abc", " /ShadingType 6 /ColorSpace /DeviceGray")}), std::string("shading:mesh"));
    // Nothing to paint is no fault: no length, no size, data that end early, a matrix without an inverse.
    CHECK_EQ(unknown("<< /ShadingType 2 /Coords [5 5 5 5] " + ramp + ">>"), std::string());
    CHECK_EQ(unknown("<< /ShadingType 3 /Coords [5 5 3 5 5 3] /Extend [true true] " + ramp + ">>"), std::string());
    CHECK_EQ(unknown("5 0 R", {Mesh().Byte(3).Point(1, 1).Object(6, kRgb)}), std::string());
    CHECK_EQ(unknown("<< /ShadingType 1 /Matrix [0 0 0 0 0 0] /ColorSpace /DeviceGray /Function 5 0 R >>",
                     {Stream("{ pop }", " /FunctionType 4 /Domain [0 1 0 1] /Range [0 1]")}), std::string());
}

// Each stops at its budget, or ends, in about a second.
RGUI_TEST("pdf.shading_limits") {
#if defined(__SANITIZE_ADDRESS__)
    constexpr double kSlow = 10;
#else
    constexpr double kSlow = 1;
#endif
    const auto times = [](int count, const std::string& what) {
        std::string out;
        for (int i = 0; i < count; i++) out += what;
        return out;
    };
    const auto costs = [&](const char* what, const std::string& pdf, bool stops) {
        RenderStats stats;
        const std::clock_t start = std::clock();
        Render(pdf, 1200, stats);
        const double ms = 1000.0 * static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC;
        std::printf("%s: %.0f ms, geometry %llu, pixels %llu, decoded %llu\n", what, ms,
                    static_cast<unsigned long long>(stats.geometry), static_cast<unsigned long long>(stats.pixels),
                    static_cast<unsigned long long>(stats.decoded));
        CHECK(ms < 1500 * kSlow);
        const bool stopped = std::any_of(stats.unknown.begin(), stats.unknown.end(),
                                         [](const std::string& name) { return name == "budget" || name == "geometry"; });
        CHECK_EQ(stopped, stops);
    };
    const auto page = [](const std::string& content, const std::string& shading, const std::vector<std::string>& extra = {}) {
        return PagePdf(content, "<< /Shading << /S " + shading + " >> >>", 100, 100, extra);
    };
    const std::string slow =
        Stream("{ pop " + times(1300, "0.9 exp ") + "}", " /FunctionType 4 /Domain [0 1 0 1] /Range [0 1]");
    const std::string everywhere = "<< /ShadingType 1 /ColorSpace /DeviceGray /Matrix [100 0 0 100 0 0] /Function 5 0 R >>";
    costs("a long function at every pixel", page("/S sh", everywhere, {slow}), true);
    const std::string cone = std::string("<< /ShadingType 3 /Extend [true true] /Coords [10 50 5 90 50 9]") + kRamp + ">>";
    costs("two circles apart, again and again", page(times(2000, "/S sh "), cone), true);
    const std::string nested = std::string("<< /ShadingType 3 /Extend [true true] /Coords [45 50 0 50 50 50]") + kRamp + ">>";
    costs("two circles in each other, again and again", page(times(2000, "/S sh "), nested), true);
    // 16 MiB of zeros are points at one place.
    const auto mesh = [](const std::string& data, const std::string& type) {
        return Stream(Compress(data), " /Filter /FlateDecode /BitsPerCoordinate 8 /BitsPerComponent 8 /BitsPerFlag 8 "
                                      "/ColorSpace /DeviceGray /Decode [0 100 0 100 0 1] /ShadingType " + type);
    };
    const std::string zeros(size_t(16) << 20, '\0');
    costs("a lattice of zeros", page("/S sh", "5 0 R", {mesh(zeros, "5 /VerticesPerRow 65536")}), true);
    costs("patches of zeros", page("/S sh", "5 0 R", {mesh(zeros, "6")}), false);
    std::string large;
    for (int i = 0; i < 1 << 18; i++) large += std::string("\0\0\0\0\0\xFF\0\xFF\0\0\xFF\x80", 12);
    costs("triangles as large as the page", page("/S sh", "5 0 R", {mesh(large, "4")}), true);
    // As many patterns as forms that place them, each a mesh as large as the page.
    const std::string form = Stream("/Pattern cs /P scn 0 0 1 1 re f 1.001 0 0 1 0 0 cm /F Do",
                                    " /Subtype /Form /BBox [-999 -999 999 999] /Matrix [1.01 0 0 1 0 0] /Resources << "
                                    "/XObject << /F 6 0 R >> /Pattern << /P << /PatternType 2 /Shading 5 0 R >> >> >>");
    std::string uses;
    for (int i = 0; i < 400; i++) uses += "1 0 0 1 0.01 0 cm /F Do ";
    Mesh one;
    one.Byte(0).Point(0, 0).Byte(0).Byte(0).Point(100, 0).Byte(9).Byte(0).Point(0, 100).Byte(200);
    costs("a mesh as thousands of patterns",
          PagePdf(uses, "<< /XObject << /F 6 0 R >> >>", 100, 100, {one.Object(4, " /ColorSpace /DeviceGray", "0 1"), form}),
          true);
    // Strips a pixel wide are little but rows.
    std::string strips;
    for (int i = 0; i < 1000; i++) strips += std::to_string(i / 10) + "." + std::to_string(i % 10) + " 0 0.1 100 re f ";
    costs("a gradient in narrow strips",
          PagePdf("/Pattern cs /P scn " + times(90, strips),
                  "<< /Pattern << /P << /PatternType 2 /Shading " + nested + " >> >> >>", 100, 100), true);
    std::string spots;
    for (int i = 0; i < 20000; i++) {
        spots += "q 1 0 0 1 " + std::to_string(i % 90) + " " + std::to_string(i % 77) + " cm 0 0 3 3 re W n /S sh Q ";
    }
    costs("20,000 small gradients", page(spots, std::string("<< /ShadingType 2 /Coords [0 0 3 3]") + kRamp + ">>"), false);
}
