// SPDX-License-Identifier: Apache-2.0
// rgui-fuzz-seeds <source dir> <out dir>: the starting corpus of every harness, in
// <out dir>/<harness>/. PDFs the engine builds from the test corpus (preview options, and a few export
// variants), the font programs embedded in them plus two system fonts, emoji fonts made here, the JPEG test data and the JPEGs inside
// the PDFs, functions, colour spaces, shadings, transparency groups, tiles and images, fonts of PDF files, the bundled
// Omarchy themes and the theme fixtures, an EPUB and a DOCX the engine builds, EPUB chapters and style sheets,
// pictures of every type, fontconfig files, a settings file, Markdown for the editor's helpers, DOCX bodies, the
// XKB keymaps and Compose fixture, formulas as Office Math and MathML, D-Bus messages built with our encoder,
// and Wayland event streams for every event of every object FuzzWlWire makes.
#include "harness.h"

#include "../ccitt_encoder.h"
#include "../doc_testing.h"
#include "../emoji_font.h"
#include "../font_testing.h"
#include "../jbig2_encoder.h"
#include "../jpx_encoder.h"

#include "common/crc32.h"
#include "common/file_io.h"
#include "core/docx.h"
#include "core/epub.h"
#include "core/flate.h"
#include "core/math_parser.h"
#include "core/omml.h"
#include "pdf/reader.h"
#include "platform/linux/dbus_wire.h"
#include "platform/linux/wl_wire.h"
#include "rayomd/tiny_pdf.h"
#include "ui/theme.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path g_out;
int g_written = 0;

void Write(const char* harness, const std::string& name, std::string_view bytes) {
    const fs::path dir = g_out / harness;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (!RayoMd::File::WriteAll(dir / name, bytes)) {
        std::fprintf(stderr, "rgui-fuzz-seeds: cannot write %s/%s\n", harness, name.c_str());
        std::exit(1);
    }
    ++g_written;
}

std::string Read(const fs::path& path) {
    std::string text;
    if (!RayoMd::File::ReadAll(path, 64u << 20, text)) return {};
    return text;
}

void CopyDir(const char* harness, const fs::path& dir, const char* extension) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file()) continue;
        if (extension && entry.path().extension() != extension) continue;
        Write(harness, entry.path().filename().string(), Read(entry.path()));
    }
}

// The font programs and DCT images of a PDF (built uncompressed: the streams are in place).
void Extract(const std::string& name, const std::string& bytes) {
    std::string error;
    const auto file = rgui::pdf::PdfFile::Parse(bytes, &error);
    if (!file) return;
    for (uint32_t num = 1; num < file->ObjectCount(); ++num) {
        const rgui::pdf::PdfValue& object = file->Object(num);
        for (const char* key : {"FontFile", "FontFile2", "FontFile3"}) {
            const rgui::pdf::PdfValue& stream = file->Get(object, key);
            std::string_view data;
            if (file->StreamData(stream, data, nullptr)) {
                Write("font", name + "-" + std::to_string(num) + "-" + key, data);
            }
        }
        rgui::pdf::PdfRawStream raw;
        if (file->RawStream(object, raw) && raw.data.size() > 2 && static_cast<uint8_t>(raw.data[0]) == 0xFF &&
            static_cast<uint8_t>(raw.data[1]) == 0xD8) {
            Write("jpeg", name + "-" + std::to_string(num) + ".jpg", raw.data);
        }
    }
}

void Pdfs(const fs::path& source) {
    struct Doc {
        const char* name;
        fs::path path;
    };
    const Doc docs[] = {
        {"tester", source / "external/rayomd/tester.md"},
        {"ascii", source / "tests/corpus/ascii.md"},
        {"svg", source / "tests/corpus/svg.md"},
        {"photo", source / "tests/corpus/photo.md"},
        {"math", source / "external/rayomd/docs/development/native_math.md"},
    };
    for (const Doc& doc : docs) {
        const std::string markdown = Read(doc.path);
        if (markdown.empty()) continue;
        for (int variant = 0; variant < 4; ++variant) {
            if (variant > 0 && std::strcmp(doc.name, "tester") != 0) break;
            TinyPdf::PdfOptions options;
            options.sourcePath = doc.path.string();
            if (variant == 1) {
                options.toc = true;
                options.pageNumbers = true;
            } else if (variant == 2) {
                options.pdfua = true;
            } else if (variant == 3) {
                options.compress = true;  // FlateDecode content and fonts: the "filter:" paths
            }
            std::string bytes;
            if (!TinyPdf::BuildPdf(markdown, options, bytes).Ok()) continue;
            const std::string name = std::string(doc.name) + "-" + std::to_string(variant);
            Write("pdf", name + ".pdf", bytes);
            if (!options.compress) Extract(name, bytes);
        }
    }
    // Source Sans 3 as the PDF theme's font: a CID-keyed bare CFF program (CIDFontType0C).
    const fs::path otf = "/usr/share/fonts/adobe-source-sans/SourceSans3-Regular.otf";
    if (fs::exists(otf)) {
        TinyPdf::PdfOptions options;
        options.theme.fontPath = otf.string();
        std::string bytes;
        if (TinyPdf::BuildPdf("# Source Sans\n\nText *and* **bold** `code`.\n", options, bytes).Ok()) {
            Write("pdf", "sourcesans.pdf", bytes);
            Extract("sourcesans", bytes);
        }
    }
}

// A function of each type, and colour spaces over them.
void Colors() {
    const auto stream = [](const std::string& entries, const std::string& data) {
        return "<< " + entries + " /Length " + std::to_string(data.size()) + " >>\nstream\n" + data + "\nendstream";
    };
    const std::string linear = "<< /FunctionType 2 /Domain [0 1] /C0 [1 1 1] /C1 [0 0.5 1] /N 1.7 >>";
    const std::string sampled = stream("/FunctionType 0 /Domain [0 1 0 1] /Range [0 1 0 1 0 1] /Size [2 2] /BitsPerSample 8", "abcdefghijkl");
    const std::string calculator = stream("/FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1]",
                                          "{ 2 copy gt { exch } if dup 360 mul sin abs 3 1 roll 2 exp 0.5 add 3 -1 roll }");
    Write("color", "exponential", linear);
    Write("color", "sampled", sampled);
    Write("color", "stitched", "<< /FunctionType 3 /Domain [0 1] /Bounds [0.5] /Encode [0 1 1 0] /Functions [2 0 R 2 0 R] >>\nendobj" + linear);
    Write("color", "calculator", calculator);
    Write("color", "separation", "[/Separation /Spot [/ICCBased 3 0 R] 2 0 R]\nendobj" + linear + "\nendobj" + stream("/N 3 /Alternate /DeviceRGB", ""));
    Write("color", "device-n", "[/DeviceN [/A /B] [/Lab << /Range [-90 90 -90 90] >>] 2 0 R]\nendobj" + calculator);
    Write("color", "indexed", "[/Indexed /DeviceCMYK 1 2 0 R]\nendobj" + stream("/Filter /ASCIIHexDecode", "00FF00FF FF00FF00>"));
    Write("color", "filters", stream("/Filter [/A85 /LZW /RL] /DecodeParms [null << /EarlyChange 0 /Predictor 2 /Colors 3 >>]", "J..)6T`?p&~>"));
}

// Simple fonts over small programs of each kind, and fonts not embedded.
void PdfFonts() {
    using namespace rgui::fonttest;
    const auto stream = [](const std::string& entries, const std::string& bytes) {
        return "<< " + entries + " /Length " + std::to_string(bytes.size()) + " >>\nstream\n" + bytes + "\nendstream";
    };
    const auto embedded = [](const std::string& entries, const std::string& key, const std::string& program) {
        return "<< /Type /Font " + entries + " /Widths [500 600] /FirstChar 65 /FontDescriptor << /Flags 4 /" + key +
               " 2 0 R >> >>\nendobj<< /Length " + std::to_string(program.size()) + " >>\nstream\n" + program + "\nendstream";
    };
    const std::string differences = "/Encoding << /BaseEncoding /MacRomanEncoding /Differences [65 /foo /uni0042] >>";
    const std::string trueType = TrueType(4, {{1, 0, 0, {{65, 1}}}, {3, 0, 4, {{0xF041, 2}}}, {3, 1, 12, {{66, 3}}}}, {"foo", "B"});
    Write("pdf_font", "truetype", embedded("/Subtype /TrueType " + differences, "FontFile2", trueType));
    Write("pdf_font", "truetype-codes", embedded("/Subtype /TrueType", "FontFile2", trueType));
    Write("pdf_font", "type1c", embedded("/Subtype /Type1 " + differences, "FontFile3", Type1C()));
    const auto call = [](int subroutine, char op) { return Number(subroutine - 107) + op; };
    Write("pdf_font", "subroutines", embedded("/Subtype /Type1", "FontFile3",
          CffOfSubroutines({"\x0E", call(0, '\x1D'), call(0, '\x0A') + "\x0E"}, {Box(100, 700)}, {Number(9) + "\x07\x0B"})));
    Write("pdf_font", "opentype", embedded("/Subtype /Type1", "FontFile3", Sfnt("OTTO", {{"CFF ", Type1C()}})));
    Write("pdf_font", "type0", "<< /Type /Font /Subtype /Type0 /Encoding /Identity-H /DescendantFonts [3 0 R] >>\nendobj<< /Length " +
          std::to_string(trueType.size()) + " >>\nstream\n" + trueType + "\nendstream\nendobj<< /Type /Font /Subtype /CIDFontType2 " +
          "/FontDescriptor << /FontFile2 2 0 R >> /W [1 [500 600] 200 300 7] /DW 250 >>");
    Write("pdf_font", "gid-map", "<< /Type /Font /Subtype /Type0 /Encoding /Identity-H /DescendantFonts [3 0 R] >>\nendobj" +
          stream("", trueType) + "\nendobj<< /Type /Font /Subtype /CIDFontType2 /FontDescriptor << /FontFile2 2 0 R >> " +
          "/CIDToGIDMap 4 0 R /W [1 2] >>\nendobj" + stream("", std::string("\0\1\0", 3)));
    Write("pdf_font", "type1", embedded("/Subtype /Type1 " + differences, "FontFile", Type1()));
    std::string masters = Type1Of({10, 700, 1013, 0, 0, 1021, 30, 40, 8, 20, 4, 15, 1216, 1217, 1217, 1005, 1009, 1014}, {}, 4);
    Write("pdf_font", "type1-masters", embedded("/Subtype /MMType1", "FontFile",
                                                masters.insert(3, "/WeightVector [0.25 0.75] def\n")));
    Write("pdf_font", "type1-hex", embedded("/Subtype /Type1", "FontFile", Type1(Type1Form::Hex)));
    Write("pdf_font", "type1-pfb", embedded("/Subtype /MMType1", "FontFile", Type1(Type1Form::Pfb)));
    const auto composite = [&stream](const std::string& entries, const std::string& cidFont, const std::string& bytes) {
        return "<< /Type /Font /Subtype /Type0 /DescendantFonts [3 0 R] " + entries + " >>\nendobj" + stream("", bytes) +
               "\nendobj<< /Type /Font /BaseFont /Arial " + cidFont + " >>";
    };
    const std::string cmap = "/WMode 1 def /Identity-V usecmap 2 begincodespacerange <00> <80> <8140> <9FFC> endcodespacerange "
                             "1 begincidchar <41> 7 endcidchar 1 begincidrange <8140> <8142> 100 endcidrange "
                             "1 beginbfrange <20> <21> [<0041> <D83DDE00>] endbfrange";
    Write("pdf_font", "cmap", composite("/Encoding 2 0 R", "/Subtype /CIDFontType2 /DW2 [800 -900] /W2 [2 [-500 1 2] 3 9 -7 8 9]", cmap));
    Write("pdf_font", "tounicode", composite("/Encoding /Identity-H /ToUnicode 2 0 R", "/Subtype /CIDFontType2 /W [32 [200]]", cmap));
    Write("pdf_font", "utf16", composite("/Encoding /UniJIS-UTF16-V", "/Subtype /CIDFontType0 /W [1 95 500]", ""));
    Write("pdf_font", "shift-jis", composite("/Encoding /90ms-RKSJ-H", "/Subtype /CIDFontType0 /W [231 389 500]", ""));
    Write("pdf_font", "japan1", composite("/Encoding /Identity-H", "/Subtype /CIDFontType0 /CIDSystemInfo << /Ordering (Japan1) >>", ""));
    Write("pdf_font", "type3", "<< /Type /Font /Subtype /Type3 /FontMatrix [0.01 0 0 0.01 0 0] /FirstChar 65 /Widths [50 60] /Encoding "
          "<< /Differences [65 /a /b] >> /CharProcs << /b 2 0 R /a 2 0 R >> >>\nendobj" + stream("", "0 0 9 9 re f"));
    Write("pdf_font", "helvetica", "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Oblique >>");
    Write("pdf_font", "symbol", "<< /Type /Font /Subtype /TrueType /BaseFont /ABCDEF+Symbol,Bold >>");
}

// Pictures of runs in every mode of CCITT, with the bytes the harness takes its parameters from.
void Ccitt() {
    namespace coder = rgui::ccitttest;
    using coder::Align;
    const coder::Image picture = coder::MakeImage(200, 60);
    const auto write = [&](const char* name, int flags, const coder::Mode& mode) {
        const char head[5] = {static_cast<char>(flags), static_cast<char>(mode.k), 0, static_cast<char>(199), 2};
        Write("ccitt", name, std::string(head, sizeof head) + coder::Encode(picture, mode));
    };
    write("group-4", 4, {-1, false, Align::None, true});
    write("group-4-bytes", 2 | 8, {-1, false, Align::Rows, false});
    write("group-3", 1 | 4, {0, true, Align::FillThenEol, true});
    write("group-3-bare", 4 | 16, {0, false, Align::None, false});
    write("group-3-mixed", 1 | 2 | 4, {4, true, Align::EolAtByte, true});
    const std::string data = coder::Encode(picture, {});
    Write("image", "ccitt",
          "<< /Subtype /Image /Width 200 /Height 60 /ImageMask true /Filter /CCF /DecodeParms << /K -1 /Columns 200 >> "
          "/Length " +
              std::to_string(data.size()) + " >>\nstream\n" + data + "\nendstream");
}

// The pages of T.88 annex H, which have most kinds of segments, and generic regions of each template.
void Jbig2() {
    namespace coder = rgui::jbig2test;
    const auto write = [](const char* name, const std::string& globals, const std::string& data) {
        const char head[2] = {static_cast<char>(globals.size() >> 8), static_cast<char>(globals.size())};
        Write("jbig2", name, std::string(head, sizeof head) + globals + data);
    };
    const std::string file = coder::Hex(coder::kAnnexH), globals = file.substr(0x0D, 0x30 - 0x0D);
    write("huffman-mmr", globals, file.substr(0x30, 0x190 - 0x30));
    write("arithmetic", globals, file.substr(0x190, 0x2AA - 0x190));
    write("refinement", "", file.substr(0x2AA, 0x351 - 0x2AA));
    const int at[4][8] = {{3, -1, -3, -1, 2, -2, -2, -2}, {3, -1}, {-7, -1}, {2, -1}};
    for (int templ = 0; templ < 4; templ++) {
        std::string data;
        coder::Segment(data, 0, 48, {}, coder::PageInfo(90, 60, 0));
        coder::Segment(
            data, 1, 39, {},
            coder::GenericData(coder::RandomImage(80, 50, templ * 10), 3, 2, 0, templ, templ % 2 == 1, at[templ]));
        write(("generic-" + std::to_string(templ)).c_str(), "", data);
    }
}

// Codestreams of each feature, used in turn in every way the first byte says; one of them as a PDF's image.
void Jpx(const fs::path& source) {
    std::error_code ec;
    int number = 0;
    for (const fs::directory_entry& entry : fs::directory_iterator(source / "tests/data/jpx", ec)) {
        const std::string data = Read(entry.path());
        Write("jpx", entry.path().filename().string(), static_cast<char>(37 * number++) + data);
        if (entry.path().stem() != "rev_rgb") continue;
        Write("image", "jpx",
              "<< /Subtype /Image /Width 19 /Height 15 /ColorSpace /DeviceGray /SMaskInData 1 /Filter /JPXDecode "
              "/Length " +
                  std::to_string(data.size()) + " >>\nstream\n" + data + "\nendstream");
    }
    for (uint32_t seed = 0; seed < 40; seed++) {
        rgui::jbig2test::g_seed = seed * 7919 + 1;
        const auto coded = rgui::jpxtest::Encode(rgui::jpxtest::RandomOptions(), [](int x, int y, int) {
            return (x ^ y) & 1;
        });
        Write("jpx", "made-" + std::to_string(seed), static_cast<char>(37 * number++) + coded.data);
    }
}

// Images of each kind of data, colour and mask, every one with its masks and tables behind it.
void Images(const fs::path& source) {
    const auto image = [](const std::string& size, const std::string& entries, const std::string& data) {
        return "<< /Subtype /Image " + size + " " + entries + " /Length " + std::to_string(data.size()) +
               " >>\nstream\n" + data + "\nendstream";
    };
    const auto flate = [](const std::string& data) {
        std::vector<uint8_t> out(RayoMd::Flate::ZlibBound(data.size()));
        RayoMd::Flate::Scratch scratch;
        const size_t size = RayoMd::Flate::ZlibCompress(data, out.data(), scratch);
        return std::string(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(size));
    };
    std::string noise;
    for (int i = 0; i < 4096; i++) noise += static_cast<char>(i * i >> 3);
    const std::string end = "\nendobj", small = "/Width 20 /Height 9",
                      gray = "/ColorSpace /DeviceGray /BitsPerComponent 8";
    Write("image", "gray16", image(small, "/ColorSpace /DeviceGray /BitsPerComponent 16", noise));
    Write("image", "inks",
          image(small, "/ColorSpace /DeviceCMYK /BitsPerComponent 4 /Decode [1 0 1 0 1 0 1 0]", noise));
    Write("image", "indexed",
          image(small, "/ColorSpace [/Indexed /DeviceRGB 3 <FF000000FF000000FFFFFF00>] /BitsPerComponent 2 /Filter /Fl",
                flate(noise.substr(0, 45))));
    Write("image", "device-n",
          image(small, "/ColorSpace [/DeviceN [/A /B] /DeviceRGB 2 0 R] /BitsPerComponent 8 /Filter /RunLengthDecode",
                "\x81\x20\x81\x90\x80") +
              end +
              "<< /FunctionType 4 /Domain [0 1 0 1] /Range [0 1 0 1 0 1] /Length 12 >>\nstream\n{ 2 copy mul "
              "}\nendstream");
    std::string rows;
    for (int y = 0; y < 9; y++) rows += static_cast<char>(y % 5) + noise.substr(static_cast<size_t>(y) * 60, 60);
    Write("image", "predictor",
          image(small,
                "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /FlateDecode /DecodeParms << /Predictor 15 /Colors "
                "3 /Columns 20 >>",
                flate(rows)));
    Write("image", "tiff",
          image(small,
                "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter [/A85 /Fl] /DecodeParms [null << /Predictor 2 "
                "/Colors 3 /Columns 20 >>]",
                "GhVa^!!!~>"));
    Write("image", "soft-mask",
          image(small, "/ColorSpace /DeviceRGB /BitsPerComponent 8 /SMask 2 0 R", noise) + end +
              image(small, gray + " /Matte [1 0.5 0]", noise));
    Write("image", "finer-mask",
          image("/Width 3 /Height 1", "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Mask 2 0 R", "abcdefghi") + end +
              image("/Width 70 /Height 30", "/ImageMask true", noise));
    Write("image", "key", image(small, "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Mask [0 99 20 255 0 200]", noise));
    Write("image", "stencil", image("/W 200 /H 40", "/IM true /D [1 0]", noise));
    for (const char* name : {"cmyk.jpg", "gray-progressive.jpg", "420-restart-rows.jpg"}) {
        Write("image", name,
              image("/Width 157 /Height 113", "/Filter /DCTDecode", Read(source / "tests/data/jpeg" / name)));
    }
}

std::string StreamOf(const std::string& entries, const std::string& data) {
    return "<< " + entries + " /Length " + std::to_string(data.size()) + " >>\nstream\n" + data + "\nendstream";
}

// A file of the objects 1..N, of which 1 is the catalog.
template <size_t N>
std::string PdfOf(const std::string (&bodies)[N]) {
    std::string pdf = "%PDF-1.7\n", table = "0000000000 65535 f \n";
    for (size_t i = 0; i < N; i++) {
        char entry[32];
        std::snprintf(entry, sizeof entry, "%010zu 00000 n \n", pdf.size());
        table += entry;
        pdf += std::to_string(i + 1) + " 0 obj\n" + bodies[i] + "\nendobj\n";
    }
    const std::string at = std::to_string(pdf.size()), size = std::to_string(N + 1);
    return pdf + "xref\n0 " + size + "\n" + table + "trailer\n<< /Size " + size + " /Root 1 0 R >>\nstartxref\n" + at + "\n%%EOF\n";
}

// Pages with blend modes, soft masks and groups.
void Groups() {
    const char* const modes[] = {"Multiply", "Screen", "Overlay", "Darken", "Lighten", "ColorDodge", "ColorBurn", "HardLight",
                                 "SoftLight", "Difference", "Exclusion", "Hue", "Saturation", "Color", "Luminosity"};
    int number = 0;
    for (const char* const mode : modes) {
        const bool alpha = number % 2 == 1;
        const std::string group = " /Subtype /Form /BBox [0 0 40 40] /Group << /S /Transparency /CS /DeviceRGB /I " +
                                  std::string(number % 3 == 0 ? "true" : "false") + " /K " + (number % 5 == 4 ? "true" : "false") + " >>";
        const std::string content = "0 1 0.5 rg 0 0 30 48 re f /B gs 1 0.2 0 rg 4 4 24 40 re B /M gs /X Do /N gs 9 9 20 20 re W f "
                                    "/B gs BT /F 20 Tf 5 5 Td (fj) Tj ET /S sh";
        const std::string bodies[] = {
            "<< /Pages 2 0 R >>", "<< /Kids [3 0 R] /Count 1 >>",
            "<< /Type /Page /MediaBox [0 0 48 48] /Contents 4 0 R /Resources 5 0 R >>", StreamOf("", content),
            "<< /ExtGState << /B << /BM /" + std::string(mode) + " /ca 0.7 >> /N << /SMask /None /BM [/Normal] >> /M << /SMask << /S /" +
                (alpha ? "Alpha" : "Luminosity") + " /G 6 0 R /BC [0.2 0.9 0.1] /TR << /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >> >> >> >> "
                "/XObject << /X 7 0 R >> /Font << /F << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> /Shading << /S << /ShadingType 2 "
                "/Coords [0 0 48 0] /ColorSpace /DeviceGray /Function << /FunctionType 2 /Domain [0 1] /N 1 >> >> >> >>",
            StreamOf(group, "0.6 g 0 0 20 40 re f"), StreamOf(group + " /Resources 5 0 R", "/B gs 0 0 1 rg 8 8 30 30 re f")};
        Write("pdf", "group-" + std::to_string(++number) + ".pdf", PdfOf(bodies));
    }
}

// A shading of each type, alone and on a page, by itself and as a pattern.
void Shadings() {
    const std::string ramp = " /ColorSpace /DeviceRGB /Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0.5 1] /N 1.7 >> ";
    const std::string mesh = " /ColorSpace /DeviceGray /BitsPerCoordinate 8 /BitsPerComponent 8 /BitsPerFlag 8 /Decode [0 48 0 48 0 1]";
    std::string triangles, lattice, coons, tensor;
    for (const char* const vertex : {"\0\x10\x10\x20", "\0\xF0\x20\x90", "\0\x40\xE0\xF0", "\1\xF0\xF0\x10", "\2\x90\x90\x80"}) {
        triangles.append(vertex, 4);
    }
    for (int i = 0; i < 9; i++) lattice += {static_cast<char>(i % 3 * 100), static_cast<char>(i / 3 * 100), static_cast<char>(i * 25)};
    const char around[] = "\x20\x20\x10\x50\x30\x90\x20\xD0\x50\xF0\x90\xB0\xD0\xD0\xF0\x90\xB0\x50\xD0\x20\x90\x10\x50\x30";
    const char next[] = "\x50\xF0\x90\xB0\xD0\xF8\xF0\x90\xB0\x50\xD0\x20\x90\x10\x50\x30";
    coons = std::string(1, '\0') + std::string(around, 24) + "\x10\x60\xA0\xF0" + "\2" + std::string(next, 16) + "\x40\xE0";
    tensor = std::string(1, '\0') + std::string(around, 24) + "\x50\x50\x50\xA0\xA0\xA0\xA0\x50" + "\x10\x60\xA0\xF0";
    const std::string shadings[] = {
        "<< /ShadingType 1 /Matrix [40 5 -5 40 4 2] /ColorSpace /DeviceGray /Function << /FunctionType 0 /Domain [0 1 0 1] /Range [0 1] >> >>",
        "<< /ShadingType 2 /Coords [5 5 40 20] /Extend [true false] /Background [0 1 0]" + ramp + ">>",
        "<< /ShadingType 3 /Coords [20 20 2 24 24 20] /Extend [true true] /BBox [4 4 44 40]" + ramp + ">>",
        "<< /ShadingType 3 /Coords [10 20 4 36 24 9] /Extend [false true]" + ramp + ">>",
        StreamOf("/ShadingType 4" + mesh, triangles),
        StreamOf("/ShadingType 5 /VerticesPerRow 3" + mesh, lattice),
        StreamOf("/ShadingType 6" + mesh, coons),
        StreamOf("/ShadingType 7" + mesh, tensor),
        StreamOf("/ShadingType 7" + mesh + " /Function << /FunctionType 2 /Domain [0 1] /N 2 >>", tensor),
    };
    int number = 0;
    for (const std::string& shading : shadings) {
        const std::string name = "shading-" + std::to_string(++number);
        Write("color", name, shading);
        const std::string content = "/S sh /Pattern cs /P scn 8 8 30 30 re f /Pattern CS /P SCN 3 w 0 0 m 48 48 l S";
        const std::string bodies[] = {"<< /Pages 2 0 R >>", "<< /Kids [3 0 R] /Count 1 >>",
                                      "<< /Type /Page /MediaBox [0 0 48 48] /Contents 4 0 R /Resources << /Shading << /S 5 0 R >> "
                                      "/Pattern << /P << /PatternType 2 /Matrix [0.5 0 0 0.5 9 9] /Shading 5 0 R >> >> >> >>",
                                      StreamOf("", content), shading};
        Write("pdf", name + ".pdf", PdfOf(bodies));
    }
}

// Pages with Type 3 glyphs, tiling patterns and text as a clip.
void Tiles() {
    const char* const steps[] = {"/XStep 9 /YStep 11", "/XStep -5 /YStep 4.5 /Matrix [0.8 0.6 -0.6 0.8 3 1]",
                                 "/XStep 0.3 /YStep 30 /Matrix [0 1 -1 0 0 0]"};
    int number = 0;
    for (const char* const step : steps) {
        const std::string plain = number % 2 == 1 ? "2" : "1";
        const std::string content = "/U cs 0 0.4 1 /P scn 0 0 48 30 re f /U CS 1 0 0 /P SCN 4 w 3 40 40 6 re S /M gs 0 0.5 0 rg BT /T 12 Tf "
                                    "2 30 Td (abc) Tj 0.8 0.6 -0.6 0.8 9 4 Tm (ba) Tj ET BT 7 Tr /F 20 Tf 5 5 Td (fj) Tj ET 0 0 48 48 re f";
        const std::string bodies[] = {
            "<< /Pages 2 0 R >>", "<< /Kids [3 0 R] /Count 1 >>",
            "<< /Type /Page /MediaBox [0 0 48 48] /Contents 4 0 R /Resources 5 0 R >>", StreamOf("", content),
            "<< /Pattern << /P 6 0 R >> /ColorSpace << /U [/Pattern /DeviceRGB] >> /ExtGState << /M << /BM /Multiply /ca 0.8 >> >> "
            "/Font << /T 7 0 R /F << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >>",
            StreamOf("/PatternType 1 /TilingType 1 /BBox [0 0 9 9] /PaintType " + plain + " " + step + " /Resources 5 0 R",
                     "1 0 0 rg 0 0 6 6 re f 0 1 0 RG 0 9 m 9 0 l S q BT /T 4 Tf 1 1 Td (a) Tj ET"),
            "<< /Type /Font /Subtype /Type3 /FontMatrix [0.001 0 0 0.001 0 0] /FontBBox [0 0 1000 900] /FirstChar 97 /Widths [1000 900 500] "
            "/Encoding << /Differences [97 /a /b /c] >> /CharProcs << /a 8 0 R /b 9 0 R /c 8 0 R >> /Resources 5 0 R >>",
            StreamOf("", "1000 0 0 0 800 800 d1 1 0 0 rg 0 0 800 800 re 200 200 400 400 re f*"),
            StreamOf("", "900 0 d0 0 0 700 500 re f 0.2 0.9 0 rg 100 100 300 900 re f /Pattern cs /P scn 0 0 90 90 re f")};
        Write("pdf", "tiles-" + std::to_string(++number) + ".pdf", PdfOf(bodies));
    }
}

void Themes(const fs::path& source) {
    for (const rgui::ui::BundledTheme& theme : rgui::ui::kBundledThemes) {
        std::string input(1, static_cast<char>(theme.lightModeFile ? 1 : 0));
        input += theme.colors;
        input += '\0';
        if (theme.shell) input += theme.shell;
        Write("theme", theme.slug, input);
    }
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(source / "tests/data/themes/fixtures", ec)) {
        if (!entry.is_directory()) continue;
        std::string input(1, static_cast<char>(fs::exists(entry.path() / "light.mode") ? 1 : 0));
        input += Read(entry.path() / "colors.toml");
        Write("theme", "fixture-" + entry.path().filename().string(), input);
    }
}

std::string Take(rgui_dbus_buf& buf) {
    std::string bytes(reinterpret_cast<const char*>(buf.data), buf.size);
    rgui_dbus_buf_free(&buf);
    return bytes;
}

void Dbus() {
    auto message = [](uint8_t type, const char* path, const char* interface, const char* member, const char* signature,
                      const std::string& body, uint32_t replySerial) {
        rgui_dbus_message m;
        std::memset(&m, 0, sizeof m);
        m.type = type;
        m.serial = 7;
        m.reply_serial = replySerial;
        m.path = path;
        m.interface = interface;
        m.member = member;
        m.error_name = type == RGUI_DBUS_ERROR ? "org.freedesktop.DBus.Error.UnknownMethod" : nullptr;
        m.destination = ":1.42";
        m.sender = "org.freedesktop.portal.Desktop";
        m.signature = signature;
        m.body = reinterpret_cast<const uint8_t*>(body.data());
        m.body_size = static_cast<uint32_t>(body.size());
        rgui_dbus_buf out;
        std::memset(&out, 0, sizeof out);
        rgui_dbus_encode_message(&out, &m);
        return Take(out);
    };
    rgui_dbus_buf b;

    std::memset(&b, 0, sizeof b);
    rgui_dbus_put_string(&b, ":1.42");
    const std::string hello = Take(b);
    Write("dbus", "hello-reply", message(RGUI_DBUS_METHOD_RETURN, nullptr, nullptr, nullptr, "s", hello, 1));

    std::memset(&b, 0, sizeof b);
    rgui_dbus_put_signature(&b, "v");
    rgui_dbus_put_signature(&b, "u");
    rgui_dbus_put_uint32(&b, 1);
    Write("dbus", "read-reply", message(RGUI_DBUS_METHOD_RETURN, nullptr, nullptr, nullptr, "v", Take(b), 2));

    std::memset(&b, 0, sizeof b);
    rgui_dbus_put_string(&b, "org.freedesktop.appearance");
    rgui_dbus_put_string(&b, "color-scheme");
    rgui_dbus_put_signature(&b, "u");
    rgui_dbus_put_uint32(&b, 2);
    Write("dbus", "setting-changed",
          message(RGUI_DBUS_SIGNAL, "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Settings",
                  "SettingChanged", "ssv", Take(b), 0));

    std::memset(&b, 0, sizeof b);
    rgui_dbus_put_uint32(&b, 0);
    rgui_dbus_array dict = rgui_dbus_open_array(&b, '{');
    rgui_dbus_open_struct(&b);
    rgui_dbus_put_string(&b, "uris");
    rgui_dbus_put_signature(&b, "as");
    rgui_dbus_array uris = rgui_dbus_open_array(&b, 's');
    rgui_dbus_put_string(&b, "file:///home/user/My%20Notes/a.md");
    rgui_dbus_close_array(&b, uris);
    rgui_dbus_open_struct(&b);
    rgui_dbus_put_string(&b, "choices");
    rgui_dbus_put_signature(&b, "a(ss)");
    rgui_dbus_array choices = rgui_dbus_open_array(&b, '(');
    rgui_dbus_open_struct(&b);
    rgui_dbus_put_string(&b, "encoding");
    rgui_dbus_put_string(&b, "utf8");
    rgui_dbus_close_array(&b, choices);
    rgui_dbus_close_array(&b, dict);
    const std::string response = Take(b);
    Write("dbus", "response",
          message(RGUI_DBUS_SIGNAL, "/org/freedesktop/portal/desktop/request/1_42/rayomd_gui_1",
                  "org.freedesktop.portal.Request", "Response", "ua{sv}", response, 0));
    // The iterator alone: a signature length byte, the signature, the body.
    std::string iterator(1, static_cast<char>(6));
    iterator += "ua{sv}";
    iterator += response;
    Write("dbus", "iterator-response", iterator);

    std::memset(&b, 0, sizeof b);
    rgui_dbus_put_string(&b, "No such method");
    Write("dbus", "error", message(RGUI_DBUS_ERROR, nullptr, nullptr, nullptr, "s", Take(b), 3));

    std::memset(&b, 0, sizeof b);
    rgui_dbus_array creds = rgui_dbus_open_array(&b, '{');
    rgui_dbus_open_struct(&b);
    rgui_dbus_put_string(&b, "UnixUserID");
    rgui_dbus_put_signature(&b, "u");
    rgui_dbus_put_uint32(&b, 1000);
    rgui_dbus_open_struct(&b);
    rgui_dbus_put_string(&b, "ProcessID");
    rgui_dbus_put_signature(&b, "u");
    rgui_dbus_put_uint32(&b, 4242);
    rgui_dbus_close_array(&b, creds);
    Write("dbus", "credentials", message(RGUI_DBUS_METHOD_RETURN, nullptr, nullptr, nullptr, "a{sv}", Take(b), 4));
}

// Office Math as the engine and Word write it, and MathML, each after the byte that picks the reader.
void Formulas() {
    const char* const tex[] = {
        "x=\\frac{-b\\pm\\sqrt[3]{b^2-4ac}}{2a}",
        "\\sum_{i=1}^n\\int_0^1 f'(x)\\,dx\\ne\\lim_{x\\to 0}\\sin^2 x",
        "\\left(\\hat{a}\\middle|\\overline{bc}\\right]\\binom{n}{k}\\underbrace{a+b}_{n}\\xrightarrow[a]{b}",
        "\\begin{pmatrix}a&b\\\\c&d\\end{pmatrix}=\\begin{cases}1&\\text{if }x\\\\0&\\boxed{y}\\end{cases}",
        "\\begin{aligned}a&=\\mathbf{b}\\tag{1}\\\\&=\\mathbb{R}\\phantom{x}\\cancel{y}\\end{aligned}",
    };
    int number = 0;
    for (const char* formula : tex) {
        std::string omml(1, '\0');
        TinyPdf::Internal::MathParseResult parsed;
        TinyPdf::Internal::AppendOmml(omml, formula, true, parsed);
        Write("formula", "engine-" + std::to_string(number++), omml);
    }
    Write("formula", "word", std::string(1, '\0') +
          "<m:oMath><m:eqArr><m:eqArrPr><m:maxDist m:val=\"1\"/><m:ctrlPr/></m:eqArrPr><m:e><m:r><m:rPr>"
          "<m:scr m:val=\"fraktur\"/>"
          "</m:rPr><w:rPr><w:i/></w:rPr><m:t>a&amp;=b</m:t></m:r><m:sPre><m:sub/><m:sup><m:r><m:t>2</m:t></m:r>"
          "</m:sup><m:e>"
          "<m:groupChr><m:e><m:r><m:t>\xF0\x9D\x91\xA5</m:t></m:r></m:e></m:groupChr></m:e></m:sPre><m:r><m:t>"
          "#1</m:t></m:r></m:e>"
          "</m:eqArr></m:oMath>");
    Write("formula", "mathjax", "\1<math display=\"block\"><munderover><mo movablelimits=\"true\">&#x2211;</mo>"
          "<mi>i</mi><mn>9</mn>"
          "</munderover><mrow><mo stretchy=\"true\" form=\"prefix\">{</mo>"
          "<mtable columnalign=\"right left\" displaystyle=\"true\">"
          "<mlabeledtr><mtd><mtext>(1)</mtext></mtd><mtd><mfrac linethickness=\"0\"><mi>a</mi><mi>b</mi>"
          "</mfrac></mtd></mlabeledtr>"
          "</mtable></mrow><mspace width=\"1em\"/></math>");
    Write("formula", "katex", "\1<math><semantics><mrow><mover accent=\"true\"><mi>x</mi><mo>^</mo></mover><mi>"
          "sin</mi><mo>&#x2061;</mo>"
          "<mo fence=\"true\">(</mo><mroot><mi mathvariant=\"bold\">y</mi><mn>1,2</mn></mroot>"
          "<mo fence=\"true\">)</mo></mrow>"
          "<annotation encoding=\"application/x-tex\">\\hat x</annotation></semantics></math>");
    Write("formula", "mathml", "\1<math><mfenced open=\"[\" separators=\";,\"><mi>a</mi><mi>b</mi></mfenced>"
          "<mmultiscripts><mi>X</mi>"
          "<mi>c</mi><none/><mprescripts/><mi>d</mi><mi>e</mi></mmultiscripts><menclose notation=\"box top\">"
          "<mphantom><mi>z</mi>"
          "</mphantom></menclose></math>");
}

// One event with plausible arguments for its signature.
void PutEvent(std::string& out, uint32_t id, const rgui_wl_message& m, int& fds) {
    std::string args;
    auto u32 = [&args](uint32_t v) { args.append(reinterpret_cast<const char*>(&v), 4); };
    for (const char* s = m.signature; *s; ++s) {
        switch (*s) {
        case 'i': case 'u': u32(1); break;
        case 'f': u32(256 * 12); break;
        case 'o': u32(2); break;
        case 'n': u32(0xff000001u); break;
        case 's': {
            const char text[] = "text/plain;charset=utf-8";
            u32(sizeof text);
            args.append(text, sizeof text);
            while (args.size() % 4) args.push_back('\0');
            break;
        }
        case 'a': u32(8); u32(1); u32(4); break;
        case 'h': ++fds; break;
        default: break;
        }
    }
    const uint32_t header[2] = {id, static_cast<uint32_t>((8 + args.size()) << 16 | m.opcode)};
    out.append(reinterpret_cast<const char*>(header), 8);
    out += args;
}

void Wayland() {
    const rgui_wl_interface* const* objects = nullptr;
    const size_t count = rgui::fuzz::WlWireObjects(&objects);
    std::string all;
    int allFds = 0;
    for (size_t i = 0; i < count; ++i) {
        std::string events;
        int fds = 0;
        for (uint16_t e = 0; e < objects[i]->event_count; ++e) PutEvent(events, static_cast<uint32_t>(i + 2), objects[i]->events[e], fds);
        if (events.empty()) continue;
        fds = fds > 3 ? 3 : fds;
        Write("wl_wire", objects[i]->name, std::string(1, static_cast<char>(fds)) + events);
        all += events;
        allFds = allFds > fds ? allFds : fds;
    }
    Write("wl_wire", "all", std::string(1, static_cast<char>(allFds)) + all);
}

// A PNG whose rows, every pass of them when interlaced, are all zero but for a run of `value`.
std::string Png(uint32_t width, uint32_t height, int depth, int color, bool interlaced, char value) {
    const auto put32 = [](std::string& out, uint32_t v) {
        for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>(v >> shift & 0xFF);
    };
    const uint32_t channels = color == 2 ? 3 : color == 4 ? 2 : color == 6 ? 4 : 1;
    static constexpr uint32_t kPasses[8][4] = {{0, 0, 1, 1}, {0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8},
                                               {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
    std::string raw;
    for (int pass = interlaced ? 1 : 0; pass < (interlaced ? 8 : 1); pass++) {
        const uint32_t* const p = kPasses[pass];
        const uint32_t columns = (width + p[2] - 1 - p[0]) / p[2], rows = (height + p[3] - 1 - p[1]) / p[3];
        const size_t bytes = (static_cast<size_t>(columns) * channels * static_cast<uint32_t>(depth) + 7) / 8;
        for (uint32_t y = 0; y < rows && columns != 0; y++) {
            raw += static_cast<char>(y % 5);   // every filter
            raw.append(bytes - bytes / 2, '\0').append(bytes / 2, value);
        }
    }
    std::vector<uint8_t> packed(RayoMd::Flate::ZlibBound(raw.size()));
    RayoMd::Flate::Scratch scratch;
    packed.resize(RayoMd::Flate::ZlibCompress(raw, packed.data(), scratch));
    std::string out("\x89PNG\r\n\x1A\n", 8);
    const auto chunk = [&](const char* type, const std::string& body) {
        put32(out, static_cast<uint32_t>(body.size()));
        const size_t at = out.size();
        out += type;
        out += body;
        put32(out, RayoMd::Crc32(reinterpret_cast<const uint8_t*>(out.data()) + at, out.size() - at));
    };
    std::string header;
    put32(header, width);
    put32(header, height);
    for (const int v : {depth, color, 0, 0, interlaced ? 1 : 0}) header += static_cast<char>(v);
    chunk("IHDR", header);
    if (color == 3) {
        std::string palette;   // a colour for each index the filters can add up to
        for (int i = 0; i < 3 << depth; i++) palette += static_cast<char>(i * 85);
        chunk("PLTE", palette);
    }
    if (color == 3 || color == 0) chunk("tRNS", std::string("\0\1", 2));
    chunk("IDAT", std::string(packed.begin(), packed.end()));
    chunk("IEND", {});
    return out;
}

// A 5 x 9 frame on an 8 x 10 screen, its codes three bits: literals of the colours 0 to 3, the table
// cleared before the codes grow.
std::string Gif(bool interlaced, bool transparent) {
    std::string out("GIF89a\x08\0\x0A\0\x81\0\0\0\0\0\xFF\0\0\0\xFF\0\0\0\xFF", 25);
    if (transparent) out += std::string("\x21\xF9\x04\x01\0\0\x02\0", 8);
    out += std::string("\x2C\x01\0\x01\0\x05\0\x09\0", 9) + static_cast<char>(interlaced ? 0x40 : 0) + '\x02';
    std::string codes;
    uint32_t buffer = 0;
    unsigned count = 0;
    const auto put = [&](uint32_t code) {
        buffer |= code << count;
        for (count += 3; count >= 8; count -= 8, buffer >>= 8) codes += static_cast<char>(buffer & 0xFF);
    };
    for (uint32_t i = 0; i < 45; i++) {
        if (i % 2 == 0) put(4);
        put(i * 7 / 3 % 4);
    }
    put(5);
    codes += static_cast<char>(buffer & 0xFF);
    out += static_cast<char>(codes.size());
    return out + codes + '\0' + '\x3B';
}

// Packages the engine builds, and pictures: the JPEG test data, PNGs of every kind, GIFs, an SVG.
void Packages(const fs::path& source) {
    const std::string markdown =
        "---\ntitle: Seeds & \"parts\"\n---\n# One\n\nText *and* **bold** `code` [link](https://example.com), $x^2$.[^1]\n\n"
        "- a\n- [x] b\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n```c\nint a;\n```\n\n$$\\frac{1}{2}$$\n\n[^1]: A note.\n";
    std::string bytes;
    if (TinyPdf::BuildEpub(markdown, TinyPdf::PdfOptions(), bytes).Ok()) Write("package", "small.epub", bytes);
    if (TinyPdf::BuildDocx(markdown, TinyPdf::PdfOptions(), bytes).Ok()) Write("package", "small.docx", bytes);

    CopyDir("picture", source / "tests/data/jpeg", ".jpg");
    // A photo held on its side: an EXIF segment after the start of the image.
    const std::string photo = Read(source / "tests/data/jpeg/444.jpg");
    for (const int orientation : {3, 6}) {
        Write("picture", "turned-" + std::to_string(orientation) + ".jpg", rgui::test::WithOrientation(photo, orientation));
    }
    static constexpr int kKinds[][2] = {{0, 1}, {0, 8}, {0, 16}, {2, 8}, {2, 16}, {3, 2}, {3, 8}, {4, 8}, {6, 8}, {6, 16}};
    for (const auto& kind : kKinds) {
        for (const bool interlaced : {false, true}) {
            const std::string name = std::to_string(kind[0]) + "-" + std::to_string(kind[1]) + (interlaced ? "-adam7.png" : ".png");
            Write("picture", name, Png(19, 11, kind[1], kind[0], interlaced, kind[0] == 3 ? '\1' : '\x5A'));
        }
    }
    Write("picture", "plain.gif", Gif(false, false));
    Write("picture", "interlaced.gif", Gif(true, true));
    Write("picture", "drawing.svg", "<?xml version=\"1.0\"?><!-- a --><!DOCTYPE svg><svg xmlns=\"http://www.w3.org/2000/svg\"/>");
}

// Style sheets, and what FuzzEpub takes: a byte (even: Markdown, odd: a chapter), then the text, a chapter's
// style sheet after a NUL.
void Epubs(const fs::path& source) {
    const std::string tester = Read(source / "external/rayomd/tester.md");
    Write("epub", "tester.md", ' ' + tester);
    Write("epub", "blocks.md",
          "\"# A\n\ntext[^1] **b** `c` <u>u</u>\n\n- a\n  1. b\n- [x] c\n\n> [!NOTE]\n> q\n\n```diff\n+a\n-b\n```\n\n"
          "| a | b |\n|:-:|--:|\n| $x$ | y |\n\n$$\nx^2\n$$\n\n\\pagebreak\n\n[to](#a)\n\n[^1]: note\n");
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    TinyPdf::Internal::BuildEpubEntries(tester, TinyPdf::PdfOptions(), entries);
    std::string css;
    for (const auto& entry : entries) {
        if (entry.name == "OEBPS/style.css") css = entry.Bytes();
    }
    Write("css", "engine.css", css);
    // Text from the right, and the style sheet of such a book; formulas, tables that are too wide.
    const std::string turned = Read(source / "tests/corpus/from_right.md"), blocks = Read(source / "tests/corpus/blocks.md");
    Write("epub", "from-right.md", ' ' + turned);
    Write("epub", "corpus-blocks.md", ' ' + blocks);
    std::vector<TinyPdf::Internal::PackageEntry> others;
    TinyPdf::Internal::BuildEpubEntries(turned, TinyPdf::PdfOptions(), others);
    for (const auto& entry : others) {
        if (entry.name == "OEBPS/style.css") Write("css", "engine-turned.css", entry.Bytes());
    }
    for (const auto& entry : entries) {
        const std::string& text = entry.Bytes();
        const size_t body = text.find("<body>");
        if (entry.name.compare(0, 7, "OEBPS/c") != 0 || body == std::string::npos) continue;
        const size_t end = text.find("</body>", body);
        Write("epub", entry.name.substr(6), '!' + text.substr(body + 6, end - body - 6) + '\0' + css);
    }
    const std::string foreign =
        "@media screen{p.a,#i>td{margin:1em auto 2% -3px!important;font:italic bold 12px/1.4 \"A B\",serif}}@font-face{font-family:F;"
        "src:url(f.ttf)}table{border-collapse:collapse;border:2px solid rgb(1,2,3)}td~td,b:hover{color:red}"
        "div.m{margin:1em;width:50%}[epub|type~=note]{display:block;background:#abc8;white-space:pre-wrap}li{list-style:square}";
    Write("css", "foreign.css", foreign);
    std::string siblings;
    for (int i = 0; i < 63; i++) {
        for (int k = 0; k < 40 + i; k++) siblings += ".a";
        siblings += "+p{color:red}";
    }
    Write("css", "siblings.css", siblings);
    Write("epub", "foreign.xhtml",
          "#<div class=\"m\">a<p class=\"a\" id=\"i\">b&nbsp;<a href=\"#n\" epub:type=\"noteref\">1</a><br/></p>c</div><font size=\"+1\" color=\"red\">d</font>"
          "<table border=\"1\" cellpadding=\"2\"><caption>t</caption><tr><td rowspan=\"3\">e</td><td colspan=\"2\">f</td></tr><tr><td>g</td></tr></table>"
          "<ol start=\"3\" type=\"i\"><li>h<ul><li value=\"2\"><p>i</p></li></ul></li></ol><pre>j\n\tk</pre><hr width=\"30%\"/>"
          "<img src=\"x.png\" width=\"50%\"/><svg><image xlink:href=\"y.png\"/></svg><math><mi>z</mi></math><ruby>l<rt>m</rt></ruby>"
          "<aside id=\"n\" epub:type=\"footnote\"><p><a href=\"#i\">1</a>. note</p></aside>" +
              std::string(1, '\0') + foreign);
}

// What FuzzDocx takes: a byte (even: Markdown, odd: the content of a w:body), then the text.
void Docxs(const fs::path& source) {
    const std::string tester = Read(source / "external/rayomd/tester.md");
    Write("docx", "tester.md", ' ' + tester);
    Write("docx", "from-right.md", ' ' + Read(source / "tests/corpus/from_right.md"));
    Write("docx", "corpus-blocks.md", ' ' + Read(source / "tests/corpus/blocks.md") + "\n\nIn $$x$$ a sentence $$y$$\n");
    Write("docx", "blocks.md",
          "\"# A\n\ntext[^1] **b** `c` <u>u</u>\n\n- a\n  1. b\n- [x] c\n\n> [!NOTE]\n> q\n\n> - l\n\n```diff\n+a\n-b\n```\n\n"
          "| a | b |\n|:-:|--:|\n| $x$ | y |\n\n$$\nx^2\n$$\n\n\\pagebreak\n\n[to](#a) [TOC]\n\n[TOC]\n\n[^1]: note\n");
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    TinyPdf::Internal::BuildDocxEntries(tester.substr(0, 6000), TinyPdf::PdfOptions(), entries);
    for (const auto& entry : entries) {
        if (entry.name != "word/document.xml") continue;
        const std::string& text = entry.Bytes();
        const size_t body = text.find("<w:body>") + 8;
        Write("docx", "body.xml", '!' + text.substr(body, text.find("<w:sectPr", body) - body));
    }
    Write("docx", "word.xml",
          "#<w:p><w:pPr><w:pStyle w:val=\"H\"/></w:pPr><w:bookmarkStart w:id=\"0\" w:name=\"b\"/><w:r><w:t>Title</w:t></w:r></w:p>"
          "<w:p><w:pPr><w:pStyle w:val=\"Q\"/></w:pPr><w:r><w:rPr><w:b/><w:color w:val=\"0A69D9\"/></w:rPr><w:t>Note</w:t></w:r></w:p><w:p><w:pPr><w:pStyle w:val=\"Q\"/></w:pPr>"
          "<w:r><w:t>q</w:t></w:r></w:p><w:p><w:pPr><w:pStyle w:val=\"C\"/></w:pPr><w:r><w:t>a</w:t><w:tab/><w:t>b</w:t></w:r></w:p>"
          "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"1\"/><w:numId w:val=\"2\"/></w:numPr></w:pPr><w:hyperlink r:id=\"l\"><w:r><w:t>li</w:t></w:r></w:hyperlink>"
          "<w:hyperlink w:anchor=\"b\"><w:r><w:rPr><w:i/><w:vertAlign w:val=\"superscript\"/></w:rPr><w:t>nk</w:t></w:r></w:hyperlink></w:p>"
          "<w:tbl><w:tblPr><w:tblStyle w:val=\"T\"/></w:tblPr><w:tr><w:tc><w:tcPr><w:gridSpan w:val=\"2\"/></w:tcPr><w:p><w:r><w:t>c|</w:t></w:r></w:p></w:tc></w:tr>"
          "<w:tr><w:tc><w:tcPr><w:vMerge w:val=\"restart\"/></w:tcPr><w:p/></w:tc><w:tc><w:p><w:r><w:footnoteReference w:id=\"1\"/><w:br w:type=\"page\"/></w:r></w:p></w:tc></w:tr></w:tbl>"
          "<w:p><w:r><w:fldChar w:fldCharType=\"begin\"/><w:instrText>HYPERLINK \\l \"b\"</w:instrText><w:fldChar w:fldCharType=\"separate\"/><w:t>f</w:t><w:fldChar w:fldCharType=\"end\"/>"
          "<w:drawing><wp:inline><wp:extent cx=\"9525\" cy=\"99525\"/><wp:docPr descr=\"pie;\"/><a:blip r:embed=\"i\"/></wp:inline></w:drawing></w:r>"
          "<w:pPr><w:sectPr/></w:pPr><m:oMath><m:r><m:t>x</m:t></m:r></m:oMath></w:p>");
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: rgui-fuzz-seeds <source dir> <out dir>\n");
        return 2;
    }
    const fs::path source = argv[1];
    g_out = argv[2];
    Pdfs(source);
    CopyDir("jpeg", source / "tests/data/jpeg", ".jpg");
    CopyDir("jpeg", source / "tests/corpus", ".jpg");
    for (const char* font : {"/usr/share/fonts/TTF/DejaVuSansMono-Oblique.ttf",
                             "/usr/share/fonts/adobe-source-sans/SourceSans3-ExtraLightIt.otf"}) {
        const std::string bytes = Read(font);
        if (!bytes.empty()) Write("font", fs::path(font).filename().string(), bytes);
    }
    Colors();
    PdfFonts();
    Images(source);
    Ccitt();
    Jbig2();
    Jpx(source);
    Shadings();
    Tiles();
    Groups();
    Write("emoji", "layers", rgui::test::EmojiFontBytes(rgui::test::UseEmojiFont::Kind::Layers));
    Write("emoji", "pictures", rgui::test::EmojiFontBytes(rgui::test::UseEmojiFont::Kind::Pictures));
    Packages(source);
    Themes(source);
    CopyDir("fontconf", source / "tests/data/text", ".conf");
    Write("settings", "settings.ini",
          "# RayoMD GUI\nexport.style=1\nexport.customMarginInches=1.25\nexport.landscape=true\n"
          "export.themeFile=/home/user/Themes/company.theme\nui.theme=omarchy\nui.splitRatio=0.5\r\n"
          "ui.lastDirectory=/home/user/Documents/Notatki zażółć\n");
    Write("markdown", "tester.md", Read(source / "external/rayomd/tester.md"));
    Write("markdown", "typing.md",
          "---\ntitle: x\n---\n# One ##\n\n- a\n  - [ ] b\n    1. c\n> > [!NOTE]\n> - d\n```py\n# no\n```\n"
          "~~~~\n~~~\n## Two\n\t3) e\n- - -\n```\n[[#One]] [[\n");
    Write("markdown", "pictures.md",
          "![a](b.png \"t\") [![c](<d e.svg>)](u) <img width=\"9\" src='f.jpg'>\n![g][h] ![h]\n[h]: i.pdf#page=2 'x'\n"
          "[^1]: n\n![[j.png|300x200]] ![k](l.pdf#pages=2-)\n![[note#part|m]]\n![n](../o.png) ![](https://x.y/z.png)\n");
    Write("markdown", "names.md",
          "# M {#sec:m}\n![The *rig*, 2.1](a.png){#fig:rig width=50%}\n: Runs {#tbl:r}\n$$x$$ {#eq:x}\n```{#lst:c .c caption=\"C\"}\n```\n"
          "a@fig:rig [@fig:rig; -@tbl:r] `{#fig:no}`\n");
    // The highlighter's: a text, a NUL, then edits of five bytes (position, removed bytes,
    // inserted bytes, budget) and their inserted bytes.
    const std::string syntax =
        "---\ntitle: x\n---\n# H *a* `b` [l](u \"t\") ![i](p) [[w|x]] $m$ <https://x> www.y.z\n"
        "Title\n===\na | b\n--|--\nc | `|`\n> [!NOTE]\n> q **s** ~~t~~ _u_ \\* [^1]\n"
        "```js\nx = *1*\n```\n$$\nx^2\n$$\n\\[ y \\]\n- [ ] t\n1. o\n[r]: /u\n<!-- c -->\n"
        "@fig:a [see @Fig:b, p; -@eq:e] ![c](d){#fig:b width=5%}\n$$\ny\n$$ {#eq:e}\n```{#lst:l .c}\n```\n# S {#sec:s}\n";
    Write("highlight", "syntax.md", syntax);
    Write("highlight", "edits.md",
          syntax + std::string(1, '\0') + std::string("\x01\x00\x00\x04\x10```\n", 9) +
              std::string("\x00\x40\x05\x00\x01", 5) + std::string("\x00\x02\x00\x02\xff$$", 7) +
              std::string("\x00\x00\x00\x04\x08---\n", 9));
    Write("highlight", "tester.md", Read(source / "external/rayomd/tester.md"));
    CopyDir("xkb", source / "tests/data/xkb", ".xkb");
    Write("compose", "Compose", Read(source / "tests/data/xkb/compose/Compose"));
    Write("compose", "self.Compose", Read(source / "tests/data/xkb/compose/locale/self.Compose"));
    Epubs(source);
    Formulas();
    Docxs(source);
    Dbus();
    Wayland();
    std::printf("rgui-fuzz-seeds: %d files in %s\n", g_written, g_out.string().c_str());
    return 0;
}
