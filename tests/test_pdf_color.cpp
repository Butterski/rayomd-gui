// SPDX-License-Identifier: Apache-2.0
// What the preview renderer reads besides operators: streams through their filters, functions,
// colour spaces.
#include "runner.h"

#include "pdf_testing.h"

#include "pdf/approx.h"
#include "pdf/colorspace.h"
#include "pdf/filters.h"
#include "pdf/function.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace {

using rgui::pdf::ColorSpace;
using rgui::pdf::DecodedStream;
using rgui::pdf::PageWork;
using rgui::pdf::PdfFile;
using rgui::pdf::PdfFunction;
using rgui::pdftest::Compress;
using rgui::pdftest::PagePdf;
using rgui::pdftest::Stream;

// A file whose objects 5 on are these.
std::shared_ptr<const PdfFile> Objects(const std::vector<std::string>& bodies) {
    return PdfFile::Parse(PagePdf("", "<< >>", 100, 100, bodies), nullptr);
}

std::string Decoded(const std::string& stream, std::string* reason = nullptr) {
    const auto file = Objects({stream});
    PageWork work;
    DecodedStream out;
    std::string why;
    const bool ok = rgui::pdf::DecodeStream(*file, file->Object(5), 1 << 20, work, out, &why);
    if (reason) *reason = why;
    return ok ? std::string(out.data.bytes) : "failed: " + why;
}

// The values of the function in object 5 at `in`; empty when it cannot be read.
std::vector<double> Values(const std::vector<std::string>& bodies, const std::vector<double>& in) {
    const auto file = Objects(bodies);
    PageWork work;
    const auto function = PdfFunction::Read(*file, file->Object(5), static_cast<int>(in.size()), work, nullptr);
    if (!function) return {};
    std::vector<double> out(static_cast<size_t>(function->Outputs()));
    function->Eval(in.data(), out.data());
    return out;
}

std::vector<double> Calculated(const std::string& program, const std::vector<double>& in, int outputs = 1) {
    std::string domain, range;
    for (size_t i = 0; i < in.size(); i++) domain += "-1000 1000 ";
    for (int i = 0; i < outputs; i++) range += "-100000 100000 ";
    return Values({Stream(program, " /FunctionType 4 /Domain [" + domain + "] /Range [" + range + "]")}, in);
}

bool Close(const std::vector<double>& got, const std::vector<double>& want, double most = 1e-6) {
    if (got.size() != want.size()) return false;
    for (size_t i = 0; i < got.size(); i++) {
        if (!(got[i] - want[i] <= most && want[i] - got[i] <= most)) return false;
    }
    return true;
}

// The space object 5 is, the page's work behind it.
std::shared_ptr<const ColorSpace> Space(const std::vector<std::string>& bodies, std::string* reason = nullptr) {
    const auto file = Objects(bodies);
    PageWork work;
    return ColorSpace::Read(*file, file->Object(5), file->Object(1), work, reason);
}

int Distance(uint32_t a, uint32_t b) {
    int most = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        most = std::max(most, std::abs(static_cast<int>(a >> shift & 255) - static_cast<int>(b >> shift & 255)));
    }
    return most;
}

} // namespace

RGUI_TEST("pdf.filters") {
    CHECK_EQ(Decoded(Stream("as it is")), std::string("as it is"));
    CHECK_EQ(Decoded(Stream(Compress("flat"), " /Filter /FlateDecode")), std::string("flat"));
    // ISO 32000-1's example of LZW, and a chain with the filters' short names.
    CHECK_EQ(Decoded(Stream("800B6050220C0C8501>", " /Filter [/ASCIIHexDecode /LZWDecode] /DecodeParms [null << >>]")),
             std::string("-----A---B"));
    CHECK_EQ(Decoded(Stream("87cURD]i,\"Ebo80~>", " /Filter [/A85]")), std::string("Hello World!"));
    // TIFF's predictor at 8, 16 and 4 bits a sample.
    const std::string shape = " /Filter /FlateDecode /DecodeParms << /Predictor 2 /Colors ";
    CHECK(Decoded(Stream(Compress(std::string("\x01\x02\x01\x02\x05\x00", 6)), shape + "2 /Columns 3 >>")) ==
          std::string("\x01\x02\x02\x04\x07\x04", 6));
    CHECK(Decoded(Stream(Compress(std::string("\x00\xFF\x00\x02", 4)), shape + "1 /Columns 2 /BitsPerComponent 16 >>")) ==
          std::string("\x00\xFF\x01\x01", 4));
    CHECK(Decoded(Stream(Compress("\x1F\x12"), shape + "1 /Columns 4 /BitsPerComponent 4 >>")) == "\x10\x13");
    // What an image filter ends keeps its parameters; nothing may follow it.
    const auto file =
        Objects({Stream(Compress("fax"), " /Filter [/FlateDecode /CCITTFaxDecode] /DecodeParms [null << /K -1 >>]")});
    PageWork work;
    DecodedStream out;
    CHECK(rgui::pdf::DecodeStream(*file, file->Object(5), 100, work, out, nullptr));
    CHECK(out.codec == rgui::pdf::ImageCodec::Ccitt && out.data.bytes == "fax");
    CHECK(out.parms && file->Get(*out.parms, "K").Int() == -1);
    CHECK_EQ(Decoded(Stream("x", " /Filter [/DCTDecode /FlateDecode]")), std::string("failed: filter:chain"));
    CHECK_EQ(Decoded(Stream("x", " /Filter /Brotli")), std::string("failed: filter:Brotli"));
    CHECK_EQ(Decoded(Stream("no zlib", " /Filter /FlateDecode")), std::string("failed: damaged"));
    CHECK_EQ(Decoded("<< /Filter /FlateDecode >>"), std::string("failed: stream"));
    // Damage late in the data leaves what comes before it; a page out of work gets nothing.
    const std::string whole = Compress(std::string(5000, 'a') + std::string(5000, 'b'));
    CHECK(Decoded(Stream(whole.substr(0, whole.size() - 6), " /Filter /FlateDecode")).substr(0, 100) == std::string(100, 'a'));
    const auto large = Objects({Stream(Compress(std::string(100000, 'x')), " /Filter /FlateDecode")});
    PageWork little;
    little.decode = 5000;
    std::string reason;
    CHECK(!rgui::pdf::DecodeStream(*large, large->Object(5), 1 << 20, little, out, &reason));
    CHECK(reason == "budget" && little.stop == PageWork::Stop::Decode);
    // An inline image's short keys.
    const auto brief = Objects({"<< /F /AHx >>"});
    CHECK(rgui::pdf::DecodeInline(*brief, brief->Object(5), "414243>", 100, work, out, nullptr) && out.data.bytes == "ABC");
}

// A form whose operators are compressed is drawn, and inflated once for later renders.
RGUI_TEST("pdf.render_compressed_form") {
    const std::string form =
        Stream(Compress("1 0 0 rg 0 0 100 100 re f"), " /Subtype /Form /BBox [0 0 100 100] /Filter /FlateDecode");
    const std::string pdf = PagePdf("/F Do", "<< /XObject << /F 5 0 R >> >>", 100, 100, {form});
    rgui::pdf::StreamCache streams;
    rgui::pdf::RenderEnvironment environment;
    environment.streams = &streams;
    for (const bool again : {false, true}) {
        const auto file = PdfFile::Parse(pdf, nullptr);
        rgui::gfx::Image image;
        rgui::pdf::RenderStats stats;
        CHECK(rgui::pdf::RenderPage(*file, 0, 20, image, &stats, environment));
        CHECK(stats.unknown.empty() && image.pixels[210] == 0xFFFF0000u);
        CHECK_EQ(stats.decoded == 16 * 25, again);  // the operators' bytes alone
    }
    CHECK_EQ(streams.Count(), size_t(1));
    // A picture's data are no operators, whether there is a cache or not.
    const auto picture = PdfFile::Parse(PagePdf("/F Do", "<< /XObject << /F 5 0 R >> >>", 100, 100,
                                                {Stream("0 0 9 9 re f", " /Subtype /Form /Filter /DCTDecode")}), nullptr);
    for (rgui::pdf::StreamCache* const cache : {&streams, static_cast<rgui::pdf::StreamCache*>(nullptr)}) {
        environment.streams = cache;
        rgui::gfx::Image image;
        rgui::pdf::RenderStats stats;
        CHECK(rgui::pdf::RenderPage(*picture, 0, 20, image, &stats, environment));
        CHECK(stats.unknown == std::vector<std::string>{"filter:image"});
    }
}

RGUI_TEST("pdf.approx") {
    namespace approx = rgui::pdf::approx;
    CHECK_NEAR(approx::Power(0.5, 1 / 2.4), 0.749153538438340749, 1e-10);
    CHECK_NEAR(approx::Power(7.25, -2.5), 0.007065696577485921, 1e-12);
    CHECK_EQ(approx::Power(10, 2), 100.0);
    CHECK_EQ(approx::Power(-2, 3), -8.0);
    CHECK_EQ(approx::Power(0, 0.5), 0.0);
    CHECK_EQ(approx::Power(0, 0), 1.0);
    CHECK_NEAR(approx::Ln(10), 2.30258509299404568, 1e-10);
    CHECK_NEAR(approx::Ln(1e-310), -713.801378828154, 1e-9);
    CHECK_NEAR(approx::SinDegrees(30), 0.5, 1e-12);
    CHECK_EQ(approx::SinDegrees(180), 0.0);
    CHECK_EQ(approx::CosDegrees(-90), 0.0);
    CHECK_NEAR(approx::CosDegrees(1000), 0.173648177666930349, 1e-12);
    CHECK_NEAR(approx::AtanDegrees(1, 2), 26.5650511770779894, 1e-9);
    CHECK_EQ(approx::AtanDegrees(1, 0), 90.0);
    CHECK_EQ(approx::AtanDegrees(0, -1), 180.0);
    CHECK_EQ(approx::AtanDegrees(-1, -1), 225.0);
}

RGUI_TEST("pdf.functions") {
    // Sampled: 0, 100 and 200 of 255 at three places, between them linear.
    const std::string line = Stream(std::string("\x00\x64\xC8", 3),
                                    " /FunctionType 0 /Domain [0 2] /Range [0 1] /Size [3] /BitsPerSample 8");
    CHECK(Close(Values({line}, {1.5}), {150 / 255.0}));
    CHECK(Close(Values({line}, {9}), {200 / 255.0}));
    // Two inputs, the first fastest, 4 bits a sample, two outputs, the second decoded backwards.
    const std::string plane =
        Stream("\x0F\xF0\x0F\xFF", " /FunctionType 0 /Domain [0 1 0 1] /Range [0 1 0 1] /Decode [0 1 1 0] "
                                   "/Size [2 2] /BitsPerSample 4");
    CHECK(Close(Values({plane}, {1, 0}), {1, 1}));
    CHECK(Close(Values({plane}, {0.5, 1}), {0.5, 0}));
    CHECK(Close(Values({"<< /FunctionType 2 /Domain [0 1] /C0 [0 1] /C1 [1 0] /N 2 >>"}, {0.5}), {0.25, 0.75}));
    // Stitching, the second piece backwards; its bound belongs to the later piece.
    const std::string stitched =
        "<< /FunctionType 3 /Domain [0 1] /Bounds [0.25] /Encode [0 1 1 0] /Functions [6 0 R 7 0 R] >>";
    const std::string first = "<< /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1 >>";
    const std::string second = "<< /FunctionType 2 /Domain [0 1] /C0 [5] /C1 [6] /N 1 >>";
    CHECK(Close(Values({stitched, first, second}, {0.125}), {0.5}));
    CHECK(Close(Values({stitched, first, second}, {0.25}), {6}));
    CHECK(Close(Values({stitched, first, second}, {1}), {5}));
    // An array of functions of one output each.
    CHECK(Close(Values({"[6 0 R 7 0 R]", first, second}, {0.5}), {0.5, 5.5}));

    CHECK(Close(Calculated("{ 360 mul sin 2 div exch 360 mul sin 2 div add }", {0.25, 0.25}), {1}));
    CHECK(Close(Calculated("{ dup 0 lt { neg } { 2 mul } ifelse }", {-3}), {3}));
    CHECK(Close(Calculated("{ dup 0 lt { neg } { 2 mul } ifelse }", {3}), {6}));
    CHECK(Close(Calculated("{ 1 2 3 4 4 1 roll }", {0}, 4), {4, 1, 2, 3}));
    CHECK(Close(Calculated("{ 1 2 3 4 4 -1 roll }", {0}, 4), {2, 3, 4, 1}));
    CHECK(Close(Calculated("{ 7 8 2 copy 1 index }", {0}, 5), {7, 8, 7, 8, 7}));
    CHECK(Close(Calculated("{ -7 2 idiv -7 3 mod 5 3 bitshift 6 3 and true not 1 not }", {0}, 6), {-3, -1, 40, 2, 0, -2}));
    CHECK(Close(Calculated("{ 2 10 exp 100 log 1 0 atan -2.5 round 3.7 cvi 0.2 ceiling }", {0}, 6), {1024, 2, 90, -2, 3, 1}));
    CHECK(Close(Calculated("{ pop pop pop 4 }", {1}, 2), {0, 0}));  // takes what is not there
    CHECK(Close(Calculated("{ true { 1 } if 0 0 div }", {0}, 2), {1, 0}));

    // Malformed ones, and one that is its own piece.
    CHECK(Calculated("{ 1 2 frob }", {0}).empty());
    CHECK(Calculated("{ { 1 } }", {0}).empty());
    CHECK(Calculated("{ 1 ", {0}).empty());
    const std::string itself = "<< /FunctionType 3 /Domain [0 1] /Bounds [0.5] /Encode [0 1 0 1] /Functions [5 0 R 5 0 R] >>";
    CHECK(Values({itself}, {0}).empty());
    CHECK(Values({"<< /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1 2] /N 1 >>"}, {0}).empty());
    CHECK(Values({Stream("\x01", " /FunctionType 0 /Domain [0 1] /Range [0 1] /Size [400] /BitsPerSample 8")}, {0}).empty());
    CHECK(Values({"[]"}, {0}).empty());
}

// What reading and evaluating take is paid for: a program of blanks that a thousand pieces share, steps by
// what they cost; and a limit holds for data without a filter.
RGUI_TEST("pdf.functions_pay") {
    std::string pieces, bounds, encode;
    for (int i = 0; i < 1023; i++) {
        pieces += "6 0 R ";
        encode += "0 1 ";
        if (i > 0) bounds += std::to_string(i / 1023.0) + " ";
    }
    const std::string stitched = "<< /FunctionType 3 /Domain [0 1] /Functions [" + pieces + "] /Bounds [" + bounds +
                                 "] /Encode [" + encode + "] >>";
    const std::string program = std::string(size_t(2) << 20, ' ') + "{ }";
    const auto blanks = Objects({stitched, Stream(program, " /FunctionType 4 /Domain [0 1] /Range [0 1]")});
    PageWork work;
    work.decode = uint64_t(1) << 28;
    std::string reason;
    CHECK(!PdfFunction::Read(*blanks, blanks->Object(5), 1, work, &reason) && reason == "budget");
    DecodedStream out;
    PageWork enough;
    CHECK(rgui::pdf::DecodeStream(*blanks, blanks->Object(6), 1000, enough, out, nullptr) && out.data.bytes.size() == 1000);

    const auto cost = [&](const std::string& steps) {
        const auto file = Objects({Stream(steps, " /FunctionType 4 /Domain [0 1] /Range [0 1]")});
        return PdfFunction::Read(*file, file->Object(5), 1, enough, nullptr)->Cost();
    };
    CHECK(cost("{ 0.4 exp }") >= cost("{ 0.4 mul }") + 40);
    // The last of many pieces, and a bound's own piece.
    const std::string line = "<< /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1 >>";
    const auto file = Objects({stitched, line});
    const auto many = PdfFunction::Read(*file, file->Object(5), 1, enough, nullptr);
    CHECK(many != nullptr);
    double end = 1, half = 511.5 / 1023, value = 0;
    many->Eval(&end, &value);
    CHECK_NEAR(value, 1, 1e-3);
    many->Eval(&half, &value);
    CHECK_NEAR(value, 0.5, 1e-2);
}

RGUI_TEST("pdf.colorspaces") {
    const double half[4] = {0.5, 0.5, 0.5, 0.5}, one[4] = {1, 1, 1, 1}, none[4] = {};
    CHECK_EQ(Space({"/DeviceGray"})->Rgb(half), 0xFF808080u);
    CHECK_EQ(Space({"[/CalRGB << /WhitePoint [1 1 1] >>]"})->Components(), 3);
    // Inks as print shows them.
    const auto cmyk = Space({"/DeviceCMYK"});
    CHECK_EQ(cmyk->Rgb(none), 0xFFFFFFFFu);
    const double cyan[4] = {1, 0, 0, 0}, black[4] = {0, 0, 0, 1}, red[4] = {0, 1, 1, 0};
    CHECK(Distance(cmyk->Rgb(cyan), 0xFF00AEEFu) <= 1);
    CHECK(Distance(cmyk->Rgb(black), 0xFF231F20u) <= 1);
    CHECK(Distance(cmyk->Rgb(red), 0xFFED1C24u) <= 1);
    double initial[4];
    cmyk->Initial(initial);
    CHECK_EQ(initial[3], 1.0);
    // An ICC profile by its number of components, or by an alternate that has as many.
    CHECK(Space({"[/ICCBased 6 0 R]", Stream("", " /N 4")})->Kind() == ColorSpace::Family::Cmyk);
    const std::string labProfile = Stream("", " /N 3 /Alternate [/Lab << /WhitePoint [1 1 1] >>]");
    CHECK(Space({"[/ICCBased 6 0 R]", labProfile})->Kind() == ColorSpace::Family::Lab);
    CHECK(Space({"[/ICCBased 6 0 R]", Stream("", " /N 3 /Alternate /DeviceGray")})->Kind() == ColorSpace::Family::Rgb);
    CHECK(Space({"[/ICCBased 6 0 R]", Stream("", " /Alternate /DeviceRGB")})->Kind() == ColorSpace::Family::Rgb);
    // Lab: white, and sRGB's red.
    const auto lab = Space({"[/Lab << /WhitePoint [0.95 1 1.09] /Range [-128 127 -128 127] >>]"});
    const double white[3] = {100, 0, 0}, labRed[3] = {53.2408, 80.0925, 67.2032};
    CHECK(Distance(lab->Rgb(white), 0xFFFFFFFFu) <= 1);
    CHECK(Distance(lab->Rgb(labRed), 0xFFFF0000u) <= 1);
    // Indexed: a table shorter than it says ends in zeros, an index beyond it is the last.
    const auto indexed = Space({"[/Indexed /DeviceRGB 2 <FF0000 00FF00 00>]"});
    const double index1 = 1, index9 = 9;
    CHECK_EQ(indexed->Rgb(&index1), 0xFF00FF00u);
    CHECK_EQ(indexed->Rgb(&index9), 0xFF000000u);
    const auto grays = Space({"[/Indexed /DeviceGray 1 6 0 R]", Stream(Compress("\x20\x40"), " /Filter /FlateDecode")});
    CHECK_EQ(grays->Rgb(&index1), 0xFF404040u);
    // Separation and DeviceN through functions of one and of two inputs.
    const auto spot = Space({"[/Separation /Orange /DeviceRGB 6 0 R]",
                             "<< /FunctionType 2 /Domain [0 1] /C0 [1 1 1] /C1 [1 0.5 0] /N 1 >>"});
    CHECK_EQ(spot->Rgb(one), 0xFFFF8000u);
    const auto duo = Space({"[/DeviceN [/A /B] /DeviceRGB 6 0 R]",
                            Stream("{ 0 }", " /FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1]")});
    const double mixed[2] = {1, 0.5};
    CHECK(duo->Components() == 2 && duo->Rgb(mixed) == 0xFFFF8000u);
    const auto pattern = Space({"[/Pattern /DeviceCMYK]"});
    CHECK(pattern->Kind() == ColorSpace::Family::Pattern && pattern->Components() == 4);
    CHECK(pattern->Base()->Kind() == ColorSpace::Family::Cmyk);

    std::string reason;
    CHECK(!Space({"[/Indexed 5 0 R 1 <0000>]"}, &reason) && reason == "colorspace:Indexed");
    CHECK(!Space({"[/Separation /X /DeviceRGB 6 0 R]", "<< /FunctionType 9 >>"}, &reason));
    CHECK_EQ(reason, std::string("colorspace:Separation"));
    CHECK(!Space({"/Nameless"}, &reason) && reason == "colorspace:Nameless");
    CHECK(!Space({"42"}, &reason) && reason == "colorspace:?");
}
