// SPDX-License-Identifier: Apache-2.0
// Fonts of PDF files: encodings, the glyphs that codes show in programs of each kind, and the
// system's faces for fonts not embedded.
#include "runner.h"

#include "font_testing.h"
#include "pdf_testing.h"

#include "common/file_io.h"
#include "pdf/cmap.h"
#include "pdf/eexec.h"
#include "pdf/encodings.h"
#include "pdf/font_parts.h"
#include "pdf/font_substitute.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace rgui::pdf;
using rgui::fonttest::Cmap;
using rgui::pdftest::PagePdf;
using rgui::pdftest::Stream;
using rgui::pdftest::TestFontIndex;

template <class Run>
double MillisecondsOf(const Run& run) {
    const auto start = std::chrono::steady_clock::now();
    run();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

struct Loaded {
    std::shared_ptr<const PdfFile> file;
    std::shared_ptr<const PdfFont> font;
    double milliseconds = 0;

    PdfGlyph Of(int code) const {
        const std::string text(1, static_cast<char>(code));
        PdfGlyph glyph;
        size_t at = 0;
        CHECK(font->Next(text, at, glyph));
        return glyph;
    }
    // The glyph `code` shows, 0 for none.
    int operator[](int code) const {
        const PdfGlyph glyph = Of(code);
        return glyph.shown ? glyph.glyph : 0;
    }
    // Where its outline ends, in thousandths of an em.
    rgui::gfx::RectF Box(int code) const {
        rgui::gfx::Path path;
        const PdfGlyph glyph = Of(code);
        if (!glyph.shown || !font->Source()->GlyphPath(glyph.glyph, path)) return {};
        return path.Transformed(font->Source()->UnitsToEm(glyph.glyph).Multiply(
            rgui::gfx::Matrix::Scale(1000, 1000))).Bounds();
    }
};

// Object 5 of a page's PDF is the font with these `entries`, 6 its descriptor, 7 its program.
Loaded Load(const std::string& entries, const std::string& descriptor = "", const std::string& program = "",
            const rgui::text::FontIndex* index = nullptr, PageWork* work = nullptr) {
    Loaded out;
    out.file = PdfFile::Parse(PagePdf("", "<< >>", 100, 100,
                                      {"<< /Type /Font " + entries +
                                           (descriptor.empty() ? "" : " /FontDescriptor 6 0 R") + " >>",
                                       "<< " + descriptor + " >>", Stream(program)}),
                              nullptr);
    CHECK(out.file != nullptr);
    PageWork own;
    out.milliseconds = MillisecondsOf([&] {
        out.font = LoadFont(*out.file, out.file->Object(5), index, work ? *work : own);
    });
    return out;
}

Loaded TrueType(const std::vector<Cmap>& maps, const std::string& entries, int flags,
                const std::vector<std::string>& names = {}) {
    return Load("/Subtype /TrueType " + entries, "/Flags " + std::to_string(flags) + " /FontFile2 7 0 R",
                rgui::fonttest::TrueType(8, maps, names));
}

constexpr int kSymbolic = 4, kNonsymbolic = 32;

} // namespace

RGUI_TEST("pdf.encodings") {
    CHECK(NameIn(BaseEncoding::WinAnsi, 0x80).text == "Euro");
    CHECK(NameIn(BaseEncoding::Standard, 0xAE).text == "fi");
    CHECK(NameIn(BaseEncoding::Symbol, 'a').text == "alpha");
    CHECK(NameIn(BaseEncoding::ZapfDingbats, 0x21).text == "a1");
    CHECK(NameIn(BaseEncoding::MacRoman, 0).text.empty());
    CHECK(MacGlyphName(36).text == "A" && MacGlyphName(258).text.empty());
    CHECK(CffStandardString(34).text == "A" && CffStandardString(390).text == "Semibold" &&
          CffStandardString(391).text.empty());
    // Every name is found by its text, under its number.
    for (int encoding = 0; encoding < 6; encoding++) {
        for (int code = 0; code < 256; code++) {
            const GlyphName name = NameIn(static_cast<BaseEncoding>(encoding), static_cast<uint8_t>(code));
            if (!name.text.empty()) CHECK_EQ(FindName(name.text).number, name.number);
        }
    }
    CHECK_EQ(FindName("nothing").number, uint16_t(0));
    CHECK(FindName("nothing").text == "nothing");
    const auto codePoint = [](const char* name) { return CodePointOf(FindName(name)); };
    CHECK_EQ(codePoint("Adieresis"), 0xC4u);
    CHECK_EQ(codePoint("afii10017"), 0x410u);
    CHECK_EQ(codePoint("a1"), 0x2701u);
    CHECK_EQ(codePoint("uni20AC"), 0x20ACu);
    CHECK_EQ(codePoint("u1F600"), 0x1F600u);
    CHECK_EQ(codePoint("A.swash"), 0x41u);
    for (const char* name : {"uniD800", "uni00G0", "uni", "u110000", "u12", ".notdef", "g17", ""}) {
        CHECK_EQ(codePoint(name), 0u);
    }

    CodeNames names;
    names[0] = FindName("Adieresis");
    names[1] = FindName("space");
    names[2] = FindName("Omega");
    names[3] = FindName("foo");
    uint8_t codes[256];
    MacCodesOf(names, codes);
    CHECK(codes[0] == 0x80 && codes[1] == 0x20 && codes[2] == 0xBD && codes[3] == 0 && codes[4] == 0);
    double widths[256];
    std::fill(std::begin(widths), std::end(widths), -1.0);
    names[5] = FindName("W");
    StandardWidths(StandardFont::TimesBold, names, widths);
    CHECK(widths[0] == 722 && widths[1] == 250 && widths[2] == -1 && widths[3] == -1 && widths[5] == 1000);
    names[5] = FindName("alpha");
    StandardWidths(StandardFont::Symbol, names, widths);
    CHECK_EQ(widths[5], 631.0);
}

RGUI_TEST("pdf.font_truetype") {
    const std::string winAnsi = "/Encoding /WinAnsiEncoding";
    {   // A Unicode cmap, by names; /Differences go before the base.
        const Loaded f = TrueType({{1, 0, 0, {{65, 7}}}, {3, 1, 4, {{0x41, 1}, {0x42, 2}, {0x20AC, 3}}}},
                                  "/Encoding << /BaseEncoding /WinAnsiEncoding /Differences [66 /A 300 /B -4 /B] >> "
                                  "/FirstChar 65 /Widths [500 (no) 700.5]", kNonsymbolic);
        CHECK(f[65] == 1 && f[66] == 1 && f[0x80] == 3 && f[67] == 0);
        CHECK(f.Of(65).width == 500 && f.Of(66).width == 0 && f.Of(67).width == 700.5 && f.Of(68).width == 0);
        CHECK_NEAR(f.Box(65).Right(), 100, 0.01);
    }
    // Without one, names go through Mac OS Roman: Adieresis is 0xC4 in WinAnsi, 0x80 there.
    const Loaded mac = TrueType({{1, 0, 6, {{0x41, 1}, {0x80, 2}}}}, winAnsi, kNonsymbolic);
    CHECK(mac[0x41] == 1 && mac[0xC4] == 2 && mac[0x80] == 0);
    // A symbolic font has its codes in the symbol cmap, or in the Macintosh one.
    const Loaded symbol = TrueType({{1, 0, 0, {{65, 7}}}, {3, 0, 4, {{0xF041, 1}, {0xF042, 2}}}}, winAnsi, kSymbolic);
    CHECK(symbol[65] == 1 && symbol[66] == 2);
    const Loaded low = TrueType({{3, 0, 4, {{0x41, 1}}}}, "", kSymbolic);
    CHECK_EQ(low[65], 1);
    const Loaded codes = TrueType({{1, 0, 0, {{1, 3}, {65, 7}}}}, "", kSymbolic);
    CHECK(codes[1] == 3 && codes[65] == 7);
    // Names that no cmap knows are the 'post' table's.
    const Loaded post = TrueType({{3, 1, 12, {{0x41, 1}}}}, "/Encoding << /Differences [1 /foo /bar /A] >>", kNonsymbolic,
                                 {"x", "foo", "bar"});
    CHECK(post[1] == 2 && post[2] == 3 && post[3] == 1);
    // Only a Unicode cmap and no encoding: the codes are WinAnsi's, here with the program's own advances.
    const Loaded unicode = TrueType({{3, 1, 4, {{0x20AC, 3}}}}, "", kNonsymbolic);
    CHECK(unicode[0x80] == 3 && unicode.Of(0x80).width == 300 && unicode.Of(65).width == 0);
    // No cmap at all: the codes are the glyphs.
    const Loaded none = TrueType({}, winAnsi, kNonsymbolic);
    CHECK(none[3] == 3 && none[8] == 0);
    // A program is what its bytes say.
    const Loaded cff = Load("/Subtype /TrueType /Encoding /WinAnsiEncoding", "/Flags 32 /FontFile2 7 0 R",
                            rgui::fonttest::Type1C());
    CHECK_EQ(cff[65], 3);
}

RGUI_TEST("pdf.font_type1c") {
    const std::string descriptor = "/Flags 4 /FontFile3 7 0 R", program = rgui::fonttest::Type1C();
    const Loaded own = Load("/Subtype /Type1", descriptor, program);
    CHECK(own.font->Unsupported().empty());
    CHECK(own[1] == 1 && own[2] == 2 && own[65] == 3 && own[194] == 4 && own[66] == 0);
    // An encoding moves the glyphs by their names, the font's own strings among them.
    const Loaded named = Load("/Subtype /Type1 /Encoding << /BaseEncoding /WinAnsiEncoding /Differences [7 /foo /bar /A] >>",
                              descriptor, program);
    CHECK(named[7] == 1 && named[8] == 2 && named[9] == 3 && named[65] == 3 && named[1] == 0 && named[0xB4] == 4 &&
          named[194] == 0);
    // Differences alone leave the other codes as the font has them, but for those they take away.
    const Loaded some = Load("/Subtype /Type1 /Encoding << /Differences [1 /A /.notdef] >>", descriptor, program);
    CHECK(some[1] == 3 && some[2] == 0 && some[65] == 3 && some[194] == 4);
    // An accented letter: 'A', 100 wide, and the accent from (300, 800) to (500, 1500).
    CHECK_NEAR(own.Box(2).Right(), 500, 0.01);
    CHECK_NEAR(own.Box(2).Bottom(), 1500, 0.01);
    CHECK_NEAR(own.Box(65).Right(), 100, 0.01);

    const std::string openType = rgui::fonttest::Sfnt("OTTO", {{"CFF ", program}});
    const Loaded wrapped = Load("/Subtype /Type1", "/FontFile3 7 0 R", openType);
    CHECK(wrapped[65] == 3 && wrapped[1] == 1);
    CHECK(Load("/Subtype /Type1", descriptor, "nothing of a font").font->Unsupported() == "font:unreadable");
    CHECK(Load("/Subtype /Type1", "/FontFile3 9 0 R", "").font->Unsupported() == "font:no-substitute:?");
}

RGUI_TEST("pdf.font_substitutes") {
    using Family = FontStyle::Family;
    const auto is = [](const char* name, int64_t flags, Family family, bool bold, bool italic, bool standard) {
        const FontStyle style = StyleOf(name, flags);
        const bool right = style.family == family && style.bold == bold && style.italic == italic &&
            style.standard == standard;
        if (!right) std::printf("the style of %s\n", name);
        CHECK(right);
    };
    is("Helvetica", 0, Family::Sans, false, false, true);
    is("Arial,Bold", 32, Family::Sans, true, false, true);
    is("Arial-BoldItalicMT", 32, Family::Sans, true, true, true);
    is("Times New Roman,Italic", 32, Family::Serif, false, true, true);
    is("TimesNewRomanPSMT", 32, Family::Serif, false, false, true);
    is("CourierNewPS-BoldMT", 32, Family::Mono, true, false, true);
    is("Symbol", 4, Family::Symbol, false, false, true);
    is("ArialNarrow", 32, Family::Sans, false, false, false);
    is("Novarese-Bold", 262178, Family::Serif, true, false, false);
    is("CenturyGothic", 34, Family::Sans, false, false, false);
    is("", 0, Family::Sans, false, false, false);

    const auto load = [](const std::string& entries) {
        return Load("/Subtype /Type1 " + entries, "", "", &TestFontIndex());
    };
    const Loaded arial = load("/BaseFont /ArialMT /Encoding /WinAnsiEncoding");
    if (!arial.font->Unsupported().empty()) {
        std::printf("skip pdf.font_substitutes: no face for Arial\n");
        return;
    }
    // Adobe's advances where the file gives none.
    CHECK(arial.Of('H').width == 722 && arial.Of(' ').width == 278 && arial.Of(' ').wordSpace);
    CHECK(load("/BaseFont /Times-Bold").Of('W').width == 1000);
    // Letters are as wide as the file says, between half and one and a half of the face's own.
    const double own = arial.Box('H').Right();
    CHECK(own > 500);
    const Loaded narrow = load("/BaseFont /NoSuchFont-Narrow /FirstChar 72 /Widths [361 60 3000]");
    CHECK_NEAR(narrow.Box('H').Right(), own / 2, 1);
    CHECK_NEAR(narrow.Box('I').Right(), arial.Box('I').Right() / 2, 1);
    CHECK_NEAR(narrow.Box('J').Right(), arial.Box('J').Right() * 1.5, 2);
    CHECK(narrow.Of('H').width == 361);
    // Fonts that need no other shape show the face itself, so glyph caches hold it once.
    CHECK_EQ(arial.font->Source()->SourceId(), load("/BaseFont /Helvetica").font->Source()->SourceId());
    CHECK(narrow.font->Source()->SourceId() != arial.font->Source()->SourceId());
    // Code 0 shows a letter like any other, in a shape of its own too.
    CHECK(load("/BaseFont /NoSuchFont /Encoding << /Differences [0 /H] >> /FirstChar 0 /Widths [361]")[0] != 0);
    // Symbol's letters are Greek ones by their code points.
    const Loaded symbol = load("/BaseFont /Symbol");
    if (symbol.font->Unsupported().empty()) {
        CHECK(symbol.Of('a').width == 631 && symbol[0x61] != 0);
        CHECK(symbol.Box('a').Right() > 300);
    }
    CHECK(Load("/Subtype /Type1 /BaseFont /Helvetica").font->Unsupported() == "font:no-substitute:Helvetica");
}

RGUI_TEST("pdf.font_type1") {
    using rgui::fonttest::Type1Form;
    const std::string descriptor = "/Flags 4 /FontFile 7 0 R";
    for (const Type1Form form : {Type1Form::Binary, Type1Form::Hex, Type1Form::Pfb}) {
        const Loaded own = Load("/Subtype /Type1", descriptor, rgui::fonttest::Type1(form));
        CHECK(own.font->Unsupported().empty());
        CHECK(own[65] != 0 && own[1] != 0 && own[2] != 0 && own[3] != 0 && own[66] == 0 && own[194] == 0);
        CHECK_NEAR(own.Box(65).Right(), 100, 0.01);
        CHECK_NEAR(own.Box(65).Bottom(), 700, 0.01);
        // Subroutines, and the program's own advances.
        CHECK_NEAR(own.Box(1).Right(), 300, 0.01);
        CHECK(own.Of(65).width == 100 && own.Of(1).width == 300 && own.Of(2).width == 100 && own.Of(66).width == 0);
        // The accent begins at the bearing of the glyph, 50, and 300 - 10.
        CHECK_NEAR(own.Box(2).Right(), 540, 0.01);
        CHECK_NEAR(own.Box(2).Bottom(), 1500, 0.01);
        CHECK_NEAR(own.Box(2).x, 0, 0.01);
        // Flex: its points are measured from one 100 to the right, and the path goes on from its end.
        CHECK_NEAR(own.Box(3).Right(), 200, 0.01);
        CHECK_NEAR(own.Box(3).x, 0, 0.01);
        CHECK_NEAR(own.Box(3).Bottom(), 300, 0.01);
    }
    const Loaded named = Load("/Subtype /Type1 /Encoding << /BaseEncoding /WinAnsiEncoding /Differences [7 /foo "
                              "/flex] >> /FirstChar 7 "
                              "/Widths [444]", descriptor, rgui::fonttest::Type1());
    CHECK(named[7] != 0 && named[8] != 0 && named[65] != 0 && named[0xB4] != 0 && named[1] == 0 && named.Of(7).width == 444);
    // The font's own matrix gives the size of its units.
    std::string wide = rgui::fonttest::Type1();
    wide.replace(wide.find("0.001"), 5, "0.002");
    const Loaded twice = Load("/Subtype /Type1", descriptor, wide);
    CHECK_NEAR(twice.Box(65).Right(), 200, 0.01);
    CHECK_EQ(twice.Of(65).width, 200.0);
    // /Differences go before the program's own encoding, which may be the Standard one.
    const Loaded other = Load("/Subtype /Type1 /Encoding << /Differences [1 /flex] >>", descriptor, rgui::fonttest::Type1());
    CHECK_NEAR(other.Box(1).Right(), 200, 0.01);
    std::string standard = rgui::fonttest::Type1();
    const size_t encoding = standard.find("256 array");
    standard.replace(encoding, standard.find("readonly def\ncurrentfile") - encoding, "StandardEncoding ");
    const Loaded byStandard = Load("/Subtype /Type1", descriptor, standard);
    CHECK(byStandard[65] != 0 && byStandard[194] != 0 && byStandard[1] == 0);
    // Cut anywhere it is a font with fewer glyphs or none.
    const std::string whole = rgui::fonttest::Type1();
    for (size_t size = 0; size < whole.size(); size += 7) {
        const Loaded cut = Load("/Subtype /Type1", descriptor, whole.substr(0, size));
        for (int code = 0; code < 4 && cut.font->Source(); code++) cut.Box(code);
    }
}

RGUI_TEST("pdf.cmap") {
    const auto read = [](CMap& map, std::string_view text) {
        PageWork work;
        std::string_view base;
        CHECK(map.Read(text, work, base));
        return std::string(base);
    };
    const auto codes = [](const CMap& map, std::string_view bytes) {
        std::vector<uint32_t> out;
        uint32_t code = 0;
        for (size_t at = 0; map.Next(bytes, at, code);) out.push_back(code);
        return out;
    };
    using Codes = std::vector<uint32_t>;
    CMap mixed;
    CHECK_EQ(read(mixed, "/CMapName /X def /WMode 1 def 2 begincodespacerange <00> <80> <8140> <9FFC> endcodespacerange "
                         "1 begincidchar <41> 7 endcidchar 2 begincidrange <8140> <8142> 100 % a comment\n<20> <22> "
                         "1 endcidrange"),
             std::string());
    CHECK(mixed.vertical);
    CHECK(codes(mixed, "\x41\x81\x41\x20\xFF\x9F\xFC\x81") == (Codes{0x41, 0x8141, 0x20, 0xFF, 0x9FFC}));
    CHECK(mixed.Of(0x41) == 7 && mixed.Of(0x8141) == 101 && mixed.Of(0x8143) == 0 && mixed.Of(0x22) == 3 &&
          mixed.Of(0xFFFFFFFF) == 0);
    // What a /ToUnicode map says: strings, arrays of them, pairs; not several letters for one code.
    CMap unicode;
    read(unicode, "1 begincodespacerange <0000> <FFFF> endcodespacerange 3 beginbfchar <0001> <0041> <0002> "
                  "<D83DDE00> <0003> "
                  "<00660069> <0004> <0041DE00> endbfchar 2 beginbfrange <0010> <0012> <0061> "
                  "<0020> <0021> [<0078> <0079> <007A>] "
                  "endbfrange");
    CHECK(unicode.Of(1) == 0x41 && unicode.Of(2) == 0x1F600 && unicode.Of(3) == 0 && unicode.Of(4) == 0);
    CHECK_EQ(unicode.Of(0x12), 0x63u);
    CHECK(unicode.Of(0x20) == 0x78 && unicode.Of(0x21) == 0x79 && unicode.Of(0x22) == 0);
    // Of codes that begin alike the shorter ones are read.
    CMap both;
    read(both, "2 begincodespacerange <0000> <FFFF> <00> <7F> endcodespacerange");
    CHECK(codes(both, "\x41\x81\x41") == (Codes{0x41, 0x8141}));
    // A first byte that begins no code is passed over with as many more as the shortest code has.
    CMap kanji;
    read(kanji, "/WMode 0 def 1 begincodespacerange <8140> <9FFC> endcodespacerange 1 begincidchar <8140> 70000 endcidchar");
    CHECK(codes(kanji, "\x20\x41") == (Codes{0x2041}) && !kanji.vertical && kanji.Of(0x8140) == 0);
    CMap based;
    CHECK_EQ(read(based, "/Identity-H usecmap 1 begincidchar <0005> 9 endcidchar"), std::string("Identity-H"));
    PageWork identity;
    CHECK(based.AddIdentity(identity) && identity.decode < PageWork::kUnlimited);
    CHECK(based.Of(5) == 9 && based.Of(6) == 6);
    CHECK(codes(*CMap::Unicode(true), std::string_view("\0A\xD8\x3D\xDE\x00\xD8", 7)) == (Codes{0x41, 0x1F600}));
    CHECK(codes(*CMap::Unicode(false), std::string_view("\xD8\x3D\xDE\x00", 4)) == (Codes{0xD83D, 0xDE00}));
    CHECK(codes(*CMap::ShiftJis(), "A\x88\x9F\xB1") == (Codes{0x41, 0x889F, 0xB1}));
    CHECK(rgui::pdf::ShiftJisCodePoint(0x889F) == 0x4E9C && rgui::pdf::ShiftJisCodePoint(0xB1) == 0xFF71);
    CHECK(rgui::pdf::ShiftJisCodePoint(0xFC4B) == 0x9ED1 && rgui::pdf::ShiftJisCodePoint(0xFCFC) == 0);
    for (const uint32_t none : {0x80u, 0xA0u, 0xFFu, 0x8100u, 0x813Fu, 0x8540u, 0xFD40u, 0xFFFFu}) {
        CHECK_EQ(rgui::pdf::ShiftJisCodePoint(none), 0u);
    }
    // What has no end is read once.
    for (const char* open : {"(", "[", "[1", "<</a", "[("}) {
        std::string text;
        while (text.size() < 40000) text += open;
        CMap endless;
        CHECK(MillisecondsOf([&] { read(endless, text); }) < 200);
    }
    // Ranges are paid by their length.
    std::string ranges = "9 begincidrange ";
    for (int i = 0; i < 2000; i++) ranges += "<00000000> <FFFFFFFF> 0 ";
    CMap huge;
    PageWork work;
    work.decode = uint64_t(1) << 26;
    std::string_view base;
    CHECK(!huge.Read(ranges, work, base));
}

namespace {

// A composite font: object 6 is its CIDFont, 7 its program, 8 a stream for `entries` or `cidFont` to name.
Loaded LoadComposite(const std::string& entries, const std::string& cidFont, const std::string& program,
                     const std::string& stream = "", PageWork* work = nullptr,
                     const rgui::text::FontIndex* index = nullptr) {
    Loaded out;
    out.file = PdfFile::Parse(PagePdf("", "<< >>", 100, 100,
                                      {"<< /Type /Font /Subtype /Type0 /DescendantFonts [6 0 R] " + entries + " >>",
                                       "<< /Type /Font " + cidFont +
                                           (program.empty() ? "" : " /FontDescriptor << /FontFile2 7 0 R >>") + " >>",
                                       Stream(program), Stream(stream)}),
                              nullptr);
    CHECK(out.file != nullptr);
    PageWork own;
    out.font = LoadFont(*out.file, out.file->Object(5), index ? index : &TestFontIndex(), work ? *work : own);
    return out;
}

PdfGlyph First(const Loaded& font, std::string_view bytes) {
    PdfGlyph glyph;
    size_t at = 0;
    CHECK(font.font->Next(bytes, at, glyph));
    return glyph;
}

} // namespace

RGUI_TEST("pdf.font_cid_widths") {
    const std::string program = rgui::fonttest::TrueType(4, {});
    const auto load = [&](const std::string& widths, PageWork* work) {
        return LoadComposite("/Encoding /Identity-H", "/Subtype /CIDFontType2 " + widths, program, "", work);
    };
    const auto width = [](const Loaded& f, int cid) { return First(f, rgui::fonttest::Be16(cid)).width; };
    // Both forms, over the borders of pages and up to the last CID; the last of two counts.
    const Loaded f = load("/DW 250 /W [254 [1 2.5 (no) 4] 300 600 7 400 [8] 65534 [5 6 7]]", nullptr);
    CHECK(width(f, 0) == 250 && width(f, 253) == 250 && width(f, 254) == 1 && width(f, 255) == 2.5 && width(f, 256) == 250);
    CHECK(width(f, 257) == 4 && width(f, 299) == 250 && width(f, 300) == 7 && width(f, 600) == 7 && width(f, 601) == 250);
    CHECK(width(f, 399) == 7 && width(f, 400) == 8 && width(f, 65534) == 5 && width(f, 65535) == 6);
    CHECK_EQ(width(load("", nullptr), 9), 1000.0);
    // Ranges over all CIDs again and again end with the budget.
    std::string all = "/W [";
    for (int i = 0; i < 20000; i++) all += "0 65535 1 ";
    PageWork work;
    work.decode = uint64_t(1) << 28;
    CHECK(load(all + "]", &work).font != nullptr);
    CHECK(work.Stopped());
}

RGUI_TEST("pdf.font_cmaps") {
    const std::string program = rgui::fonttest::TrueType(4, {});
    const Loaded bytes = LoadComposite("/Encoding 8 0 R", "/Subtype /CIDFontType2 /W [2 [222]]", program,
                                       "1 begincodespacerange <00> <FF> endcodespacerange 1 begincidrange <20> <22> "
                                       "1 endcidrange");
    CHECK(First(bytes, " ").glyph == 1 && First(bytes, " ").wordSpace && First(bytes, "!").glyph == 2 &&
          First(bytes, "!").width == 222);
    // On Identity, from which it takes the direction too.
    const Loaded based = LoadComposite("/Encoding 8 0 R", "/Subtype /CIDFontType2", program,
                                       "/Identity-V usecmap 1 begincidchar <0002> 3 endcidchar");
    CHECK(based.font->Vertical() && First(based, rgui::fonttest::Be16(2)).glyph == 3);
    CHECK_EQ(First(based, rgui::fonttest::Be16(1)).glyph, uint16_t(1));
    // A word space is a code of one byte.
    const Loaded two = LoadComposite("/Encoding 8 0 R", "/Subtype /CIDFontType2", program,
                                     "1 begincidchar <0020> 3 endcidchar");
    CHECK(First(two, rgui::fonttest::Be16(32)).glyph == 3 && !First(two, rgui::fonttest::Be16(32)).wordSpace);
    // One that is not drawn keeps its codes and advances.
    const Loaded undrawn = LoadComposite("/Encoding 8 0 R", "/W [7 [345]]", program,
                                         "/90ms-RKSJ-H usecmap 1 begincodespacerange <00> <80> endcodespacerange "
                                         "1 begincidchar <41> 7 endcidchar");
    CHECK(undrawn.font->Unsupported() == "font:cmap" && !undrawn.font->Source() && First(undrawn, "A").width == 345);
    PageWork little;
    little.decode = 500000;
    CHECK(LoadComposite("/Encoding 8 0 R", "", program, "/Identity-H usecmap", &little).font->Unsupported() == "font:budget");
    CHECK(LoadComposite("/Encoding /UniJIS-UCS2-H", "", program).font->Unsupported() == "font:cmap");
    CHECK(LoadComposite("/Encoding /GBK-EUC-H", "", "").font->Unsupported() == "font:cmap");
    // Downwards: the origin is half the advance to the right and 880 up unless /W2 says otherwise.
    const Loaded down = LoadComposite("/Encoding /Identity-V",
                                      "/Subtype /CIDFontType2 /DW 600 /DW2 [800 -900] /W2 [2 [-500 1 2] 3 9 -7 8 9]",
                                          program);
    CHECK(down.font->Vertical());
    const PdfGlyph other = First(down, rgui::fonttest::Be16(1)), own = First(down, rgui::fonttest::Be16(2)),
        range = First(down, rgui::fonttest::Be16(9));
    CHECK(other.width == -900 && other.originX == 300 && other.originY == 800 && own.width == -500 && own.originX == 1 &&
          own.originY == 2);
    CHECK(range.width == -7 && range.originX == 8 && range.originY == 9);

    // Not embedded: through /ToUnicode, else by the glyph numbers TrueType fonts share, where 36 is A.
    const Loaded mapped = LoadComposite("/Encoding /Identity-H /ToUnicode 8 0 R",
                                        "/BaseFont /Arial /Subtype /CIDFontType2 /W [5 [200]]", "",
                                        "2 beginbfchar <0005> <0048> <FFFE> <0049> endbfchar");
    if (!mapped.font->Unsupported().empty()) {
        std::printf("skip pdf.font_cmaps: no face for Arial\n");
        return;
    }
    const Loaded shared = LoadComposite("/Encoding /Identity-H", "/BaseFont /Arial /Subtype /CIDFontType2 /DW 722", "");
    const Loaded latin = LoadComposite("/Encoding /UniGB-UTF16-H",
                                       "/BaseFont /Arial /Subtype /CIDFontType0 /W [1 95 500]", "");
    CHECK(First(mapped, rgui::fonttest::Be16(5)).shown && !First(mapped, rgui::fonttest::Be16(6)).shown);
    CHECK(First(mapped, rgui::fonttest::Be16(0xFFFE)).shown);
    CHECK(First(shared, rgui::fonttest::Be16(36)).shown && !First(shared, rgui::fonttest::Be16(300)).shown);
    CHECK_EQ(First(shared, rgui::fonttest::Be16(43)).glyph, First(mapped, rgui::fonttest::Be16(5)).glyph);   // H
    CHECK(First(latin, rgui::fonttest::Be16('H')).width == 500 && First(latin, rgui::fonttest::Be16(0x4E00)).width == 1000);
    const auto right = [](const Loaded& f, int code) {
        rgui::gfx::Path path;
        const uint16_t glyph = First(f, rgui::fonttest::Be16(code)).glyph;
        CHECK(f.font->Source()->GlyphPath(glyph, path));
        return static_cast<double>(path.Transformed(f.font->Source()->UnitsToEm(glyph)).Bounds().Right());
    };
    // As wide as the file says, within bounds.
    CHECK_NEAR(right(mapped, 5), right(shared, 43) / 2, 0.001);
    for (const char* kind : {"CIDFontType0", "CIDFontType2"}) {
        CHECK(LoadComposite("/Encoding /Identity-H",
                            std::string("/BaseFont /Arial /CIDSystemInfo << /Ordering (GB1) >> /Subtype /") + kind, "")
                  .font->Unsupported() == "font:not-embedded");
    }
    // Widths are by CID where a CMap in the file gives them, here the same one that says what the codes are.
    const Loaded both = LoadComposite("/Encoding 8 0 R /ToUnicode 8 0 R",
                                      "/BaseFont /Arial /Subtype /CIDFontType2 /DW 722 /W [72 [200]]", "",
                                      "1 beginbfchar <0005> <0048> endbfchar");
    CHECK_EQ(First(both, rgui::fonttest::Be16(5)).width, 200.0);
    CHECK_NEAR(right(both, 5), right(mapped, 5), 0.001);
    // Adobe-Japan1's letters: A is 34, and 264 half as wide.
    const Loaded japan = LoadComposite("/Encoding /Identity-H",
                                       "/Subtype /CIDFontType0 /BaseFont /Arial /CIDSystemInfo << /Ordering (Japan1) >>",
                                           "");
    CHECK(First(japan, rgui::fonttest::Be16(34)).glyph == First(shared, rgui::fonttest::Be16(36)).glyph);
    CHECK(First(japan, rgui::fonttest::Be16(264)).glyph == First(shared, rgui::fonttest::Be16(36)).glyph);
}

RGUI_TEST("pdf.font_far_eastern") {
    // A face of the system with a letter, half-wide katakana, two kanji, the first character of JIS X 0208 and one
    // beyond U+FFFF, glyph i being 100 i wide.
    const std::filesystem::path folder = std::filesystem::u8path(rgui::test::BuildDir()) / "test-far-eastern";
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    const Cmap map = {3, 10, 12, {{'A', 5}, {0x3000, 9}, {0x4E9C, 7}, {0x5516, 4}, {0xFF71, 6}, {0x20000, 8}}};
    CHECK(RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "face.ttf").u8string()),
                                 rgui::fonttest::TrueType(10, {map}, {}, "Noto Sans CJK JP")));
    CHECK(RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "own.ttf").u8string()),
                                 rgui::fonttest::TrueType(4, {{3, 1, 4, {{0x4E9C, 3}}}}, {}, "Ryumin Own")));
    rgui::text::FontIndex index;
    index.SetDirectories({folder.u8string()});
    const auto load = [&](const char* encoding, const char* entries, const std::string& cmap = "") {
        return LoadComposite(std::string("/Encoding ") + encoding,
                             std::string("/Subtype /CIDFontType0 /CIDSystemInfo << /Ordering (Japan1) >> ") + entries, "",
                             cmap, nullptr, &index);
    };
    // Shift-JIS: the widths are those of the CIDs, 231 on for letters and 327 on for katakana.
    const Loaded shift = load("/90ms-RKSJ-H", "/BaseFont /Ryumin-Light /W [263 [111 250 112] 342 [113 333 114]]");
    CHECK(shift.font->Unsupported().empty() && !shift.font->Vertical());
    CHECK(First(shift, "A").glyph == 5 && First(shift, "A").width == 250 && First(shift, "\xB1").glyph == 6);
    CHECK(First(shift, "\xB1").width == 333 && First(shift, "\x88\x9F").glyph == 7 &&
          First(shift, "\x88\x9F").width == 1000);
    CHECK(First(shift, " ").wordSpace && !First(shift, " ").shown);
    CHECK_NEAR(shift.font->Source()->UnitsToEm(5).a, 0.0005, 1e-9);   // 250 for its 500
    CHECK_NEAR(shift.font->Source()->UnitsToEm(7).a, 0.001, 1e-9);
    // Letters half an em wide.
    const Loaded half = load("/UniJIS-UCS2-HW-H", "/BaseFont /X /W [34 [111] 264 [222]]");
    CHECK_EQ(First(half, rgui::fonttest::Be16('A')).width, 222.0);
    // The font's own face goes before all others.
    CHECK_EQ(First(load("/90ms-RKSJ-H", "/BaseFont /RyuminOwn"), "\x88\x9F").glyph, uint16_t(3));
    // Unicode, with pairs and without; downwards; slanted where the face is not.
    const Loaded pairs = load("/UniJIS-UTF16-V", "/BaseFont /KozMinPro-Regular,Italic /W [33 [111 250 112]]");
    CHECK(pairs.font->Vertical() && First(pairs, "\xD8\x40\xDC\x01").glyph == 0);
    CHECK_EQ(First(pairs, std::string_view("\xD8\x40\xDC\x00", 4)).glyph, uint16_t(8));
    CHECK(First(pairs, rgui::fonttest::Be16('A')).originX == 125 && !First(pairs, rgui::fonttest::Be16(' ')).wordSpace);
    CHECK(pairs.font->Source()->UnitsToEm(7).c > 0 && shift.font->Source()->UnitsToEm(7).c == 0);
    // /W2 is by CIDs too, 34 being A's.
    const Loaded down = load("/UniJIS-UTF16-V", "/BaseFont /Ryumin-Light /W2 [34 [-500 1 2] 65 [-600 3 4]]");
    CHECK(First(down, rgui::fonttest::Be16('A')).width == -500 && First(down, rgui::fonttest::Be16('B')).width == -1000);
    CHECK_EQ(First(load("/90ms-RKSJ-V", "/BaseFont /Ryumin-Light /W2 [343 [-450 1 2]]"), "\xB1").width, -450.0);
    // The CIDs of Adobe-Japan1: 633 and 1125 begin JIS X 0208 and its kanji, 1126 follows.
    const Loaded cids = load("/Identity-H", "");
    CHECK(First(cids, rgui::fonttest::Be16(34)).glyph == 5 && First(cids, rgui::fonttest::Be16(264)).glyph == 5);
    CHECK(First(cids, rgui::fonttest::Be16(343)).glyph == 6 && First(cids, rgui::fonttest::Be16(633)).glyph == 9);
    CHECK(First(cids, rgui::fonttest::Be16(1125)).glyph == 7 && First(cids, rgui::fonttest::Be16(1126)).glyph == 4);
}

RGUI_TEST("pdf.font_orderings") {
    // A face for each ordering, one with serifs for names that say so: glyph i of the i-th has the character.
    const std::filesystem::path folder = std::filesystem::u8path(rgui::test::BuildDir()) / "test-orderings";
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    int number = 0;
    for (const char* family : {"Noto Sans CJK JP", "Noto Serif CJK JP", "Noto Sans CJK SC", "Noto Sans CJK TC",
         "Noto Sans CJK KR"}) {
        const std::filesystem::path file = folder / (std::to_string(++number) + ".ttf");
        CHECK(RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8(file.u8string()),
                                     rgui::fonttest::TrueType(8, {{3, 1, 4, {{0x4E9C, number}}}}, {}, family)));
    }
    rgui::text::FontIndex index;
    index.SetDirectories({folder.u8string()});
    const auto shown = [&](const std::string& encoding, const std::string& name) {
        const Loaded font = LoadComposite("/Encoding /" + encoding, "/Subtype /CIDFontType0 /BaseFont /" + name, "", "",
                                          nullptr, &index);
        return First(font, rgui::fonttest::Be16(0x4E9C)).glyph;
    };
    CHECK(shown("UniJIS-UCS2-H", "X") == 1 && shown("UniJIS2004-UTF16-V", "X") == 1);
    CHECK_EQ(shown("UniJIS-UTF16-H", "XMincho"), uint16_t(2));
    CHECK(shown("UniGB-UTF16-H", "X") == 3 && shown("UniCNS-UTF16-H", "X") == 4 && shown("UniKS-UCS2-H", "X") == 5);
}

RGUI_TEST("pdf.font_type3") {
    const auto file = PdfFile::Parse(PagePdf("", "<< >>", 100, 100,
                                             {"<< /Type /Font /Subtype /Type3 /FontMatrix [0.01 0 0 0.01 0 0] "
                                              "/FirstChar 65 /Widths [50 60] "
                                              "/Encoding << /Differences [65 /a /b /c] >> /CharProcs << /b 6 0 R /a "
                                              "7 0 R >> /Resources << /X 1 >> >>",
                                              Stream("b"), Stream("a")}),
                                     nullptr);
    CHECK(file != nullptr);
    PageWork work;
    rgui::pdf::FontCache cache;
    const auto font = cache.Load(*file, file->Object(5), nullptr, work);
    const auto again = cache.Load(*file, file->Object(5), nullptr, work);
    const rgui::pdf::Type3Font* const data = font->Type3();
    CHECK(data != nullptr && again.get() != font.get() && cache.Count() == 0);
    CHECK(data->id != 0 && again->Type3()->id == data->id && data->matrix.a == 0.01);
    CHECK(data->procs[65] && file->Resolve(*data->procs[65]).IsStream() && data->procs[65]->refNum == 7 &&
          data->procs[66]->refNum == 6);
    CHECK(!data->procs[67] && !data->procs[0] && data->resources && data->resources->Find("X"));
    PdfGlyph glyph;
    size_t at = 0;
    CHECK(font->Next("B", at, glyph) && glyph.glyph == 66 && glyph.shown);
    CHECK_NEAR(glyph.width, 600, 1e-9);
    // The id of a font in use stays however many others there are.
    for (int i = 0; i < 1000; i++) {
        const Loaded other = Load("/Subtype /Type3 /Name /F" + std::to_string(i));
        CHECK(other.font->Type3()->id != data->id);
        const auto still = i % 100 == 0 ? cache.Load(*file, file->Object(5), nullptr, work) : font;
        CHECK_EQ(still->Type3()->id, data->id);
    }
    const auto bare = PdfFile::Parse(PagePdf("", "<< >>", 100, 100, {"<< /Type /Font /Subtype /Type3 >>"}), nullptr);
    CHECK(cache.Load(*bare, bare->Object(5), nullptr, work)->Type3()->resources == nullptr);
}

RGUI_TEST("pdf.font_limits") {
    // 65,535 glyphs all of one long name that no code has: names are looked up at a price, and a
    // page of such fonts ends with its budget.
    const std::string name(120, 'n');
    std::string post = rgui::fonttest::Be32(0x00020000) + std::string(28, '\0') + rgui::fonttest::Be16(0xFFFF);
    for (int i = 0; i < 0xFFFF; i++) post += rgui::fonttest::Be16(258);
    std::string head(54, '\0');
    head.replace(18, 2, rgui::fonttest::Be16(1000));
    const std::string font = rgui::fonttest::Sfnt(
        std::string("\0\1\0\0", 4), {{"head", head}, {"maxp", rgui::fonttest::Be32(0x10000) + rgui::fonttest::Be16(0xFFFF)},
                                     {"glyf", "x"}, {"loca", "x"}, {"post", post + static_cast<char>(name.size()) + name}});
    PageWork work;
    work.decode = uint64_t(1) << 30;
    int fonts = 0;
    double milliseconds = 0;
    while (!work.Stopped() && fonts < 1000) {
        milliseconds += Load("/Subtype /TrueType", "/Flags 4 /FontFile2 7 0 R", font, nullptr, &work).milliseconds;
        fonts++;
    }
    std::printf("fonts of 65,535 names: %d in %.0f ms, then out of budget\n", fonts, milliseconds);
    CHECK(work.Stopped());
    CHECK(milliseconds < 6000);   // about one is meant, several times that for a loaded machine

    // The names of a CFF font's glyphs are paid for as well.
    const std::string glyphs = rgui::fonttest::CffOfSubroutines(std::vector<std::string>(0xFFFF, "\x0E"), {}, {});
    PageWork names;
    names.decode = uint64_t(1) << 24;
    Load("/Subtype /Type1 /Encoding << /Differences [0 /none] >> /Widths [1]", "/Flags 4 /FontFile3 7 0 R", glyphs,
         nullptr, &names);
    CHECK(names.decode < (uint64_t(1) << 24) - 0xFFFF * 100);
}

RGUI_TEST("pdf.font_subroutines") {
    using rgui::fonttest::Box;
    using rgui::fonttest::Number;
    // Boxes: one by a global subroutine that ends the glyph, one by a local subroutine that returns, one by a
    // subroutine that calls itself.
    const auto call = [](int subroutine, char op) { return Number(subroutine - 107) + op; };
    const std::string open = Box(200, 700).substr(0, Box(200, 700).size() - 1);
    const std::string font = rgui::fonttest::CffOfSubroutines(
        {"\x0E", call(0, '\x1D'), call(0, '\x0A') + "\x0E", call(1, '\x0A') + "\x0E"}, {Box(100, 700)},
        {open + "\x0B", call(1, '\x0A')});
    const Loaded f = Load("/Subtype /Type1", "/Flags 4 /FontFile3 7 0 R", font);
    CHECK_NEAR(f.Box(32).Right(), 100, 0.01);
    CHECK_NEAR(f.Box(33).Right(), 200, 0.01);
    CHECK_EQ(f.Box(34).Right(), 0.0f);
    // 65,000 operators of 48 operands each out of 60 KB: refused at once, at opening too (no /Widths).
    std::string hints;
    while (hints.size() < 60000) hints += std::string(47, '\x8B') + "\x01";
    std::string glyph, names;
    for (int i = 0; i < 50; i++) glyph += call(0, '\x0A');
    for (int i = 0; i < 256; i++) names += " /space";
    const Loaded slow = Load("/Subtype /Type1 /Encoding << /Differences [0" + names + "] >>", "/Flags 4 /FontFile3 7 0 R",
                             rgui::fonttest::CffOfSubroutines({"\x0E", glyph + "\x0E"}, {}, {hints}));
    CHECK(slow.milliseconds < 200);
    CHECK_EQ(slow.Box(32).Right(), 0.0f);
}

RGUI_TEST("pdf.font_last_resorts") {
    const std::string winAnsi = "/Encoding /WinAnsiEncoding";
    // A name that the Unicode cmap has no glyph for: its code in the symbol cmap, at U+F000 or U+F100.
    const Loaded both = TrueType({{3, 1, 4, {{0x41, 1}}}, {3, 0, 4, {{0xF042, 2}, {0xF143, 3}}}}, winAnsi, kNonsymbolic);
    CHECK(both[0x41] == 1 && both[0x42] == 2 && both[0x43] == 3);
    // A Unicode cmap of platform 0.
    CHECK_EQ(TrueType({{0, 3, 4, {{0x41, 5}}}}, winAnsi, kNonsymbolic)[0x41], 5);
    // The first glyph of a name counts.
    const Loaded twice = TrueType({{3, 1, 4, {{0x41, 4}}}}, "/Encoding << /Differences [1 /foo] >>", kNonsymbolic,
                                  {"foo", "foo"});
    CHECK_EQ(twice[1], 1);
    // A cmap of format 6 ends with its last code, whatever bytes follow.
    const Loaded dense = TrueType({{1, 0, 6, {{0x41, 1}}}, {1, 9, 6, {{0x41, 1}}}}, "", kSymbolic);
    CHECK(dense[0x41] == 1 && dense[0x42] == 0);
    // /MissingWidth is the advance of codes that /Widths leaves out.
    const Loaded missing = Load("/Subtype /TrueType /FirstChar 65 /Widths [500]",
                                "/Flags 32 /MissingWidth 333 /FontFile2 7 0 R", rgui::fonttest::TrueType(4, {}));
    CHECK(missing.Of(65).width == 500 && missing.Of(70).width == 333);
}

RGUI_TEST("pdf.font_cid_charset") {
    // The CIDs of a CIDFontType0 are those of its program's charset.
    namespace Cff = TinyPdf::Internal::Cff;
    const std::string simple = rgui::fonttest::Type1C();
    Cff::CffFont source;
    std::string program;
    CHECK(Cff::ParseCff(reinterpret_cast<const uint8_t*>(simple.data()), simple.size(), 5, source));
    CHECK(Cff::WriteCidKeyedSubset(source, "Subset", {{0x41, 3}, {0x6F, 1}}, program));
    const std::vector<std::string> objects = {
        "<< /Type /Font /Subtype /Type0 /Encoding /Identity-H /DescendantFonts [6 0 R] >>",
        "<< /Type /Font /Subtype /CIDFontType0 /FontDescriptor << /FontFile3 7 0 R >> >>", Stream(program)};
    const auto file = PdfFile::Parse(PagePdf("", "<< >>", 100, 100, objects), nullptr);
    PageWork work;
    const auto font = LoadFont(*file, file->Object(5), nullptr, work);
    PdfGlyph glyph;
    size_t at = 0;
    CHECK(font->Next(rgui::fonttest::Be16(0x6F), at, glyph));
    CHECK_EQ(glyph.glyph, uint16_t(2));
}

RGUI_TEST("pdf.font_standard_shapes") {
    const auto load = [](const std::string& entries) {
        return Load("/Subtype /Type1 " + entries, "", "", &TestFontIndex());
    };
    const Loaded helvetica = load("/BaseFont /Helvetica /Encoding /WinAnsiEncoding");
    if (!helvetica.font->Unsupported().empty()) return;
    // The system's letters stand for the font's as they are: none is stretched to Adobe's advance, which only moves
    // the pen. The engine's own pages show these.
    const double em = helvetica.font->Source()->UnitsToEm(helvetica.Of('H').glyph).a;
    for (int code = 32; code < 256; code++) {
        if (helvetica[code] != 0) CHECK_NEAR(helvetica.font->Source()->UnitsToEm(helvetica[code]).a, em, 1e-12);
    }
    CHECK(helvetica.Of(0xB1).width == 584 && helvetica.Of('H').glyph != 'H' + 1);
    CHECK_EQ(load("/BaseFont /Times-BoldItalic").Of('A').width, 667.0);
    const Loaded dingbats = load("/BaseFont /ZapfDingbats,Oblique");
    if (dingbats.font->Unsupported().empty()) {
        CHECK_EQ(dingbats.Of(0x21).width, 974.0);
        // Slanted to the right, by the face or by us.
        CHECK(dingbats[0x21] == 0 || dingbats.font->Source()->UnitsToEm(dingbats[0x21]).c >= 0);
    }
    // A font the system has is drawn with it.
    if (TestFontIndex().HasFamily("DejaVu Serif") && TestFontIndex().HasFamily("Liberation Serif")) {
        const Loaded own = load("/BaseFont /DejaVuSerif"), other = load("/BaseFont /NoSuchSerif");
        CHECK(own.font->Source()->SourceId() != other.font->Source()->SourceId());
    }
}

RGUI_TEST("pdf.font_type1_operators") {
    // What an operator draws: the box of a glyph of the charstring alone, whose advance is 700.
    constexpr int kHsbw = 1013, kMove = 1021, kH = 1006, kV = 1007, kClose = 1009, kEnd = 1014, kCall = 1010, kReturn = 1011;
    constexpr int kDiv = 1212, kOther = 1216, kPop = 1217, kSbw = 1207;
    const auto box = [&](std::vector<int> items, const std::vector<std::vector<int>>& subrs = {}, int skip = 4) {
        std::vector<int> whole = {10, 700, kHsbw};
        if (!items.empty() && items.back() == kSbw) {
            whole = {};
        } else {
            items.insert(items.end(), {kClose, kEnd});
        }
        whole.insert(whole.end(), items.begin(), items.end());
        if (items.back() == kSbw) whole.insert(whole.end(), {0, 0, kMove, 30, kH, 40, kV, kClose, kEnd});
        const Loaded f = Load("/Subtype /Type1", "/FontFile 7 0 R", rgui::fonttest::Type1Of(whole, subrs, skip));
        CHECK(f.font->Unsupported().empty());
        const rgui::gfx::RectF b = f.Box(1);
        return std::vector<double>{b.x, b.y, b.Right(), b.Bottom(), f.Of(1).width};
    };
    // The same of a multiple master font whose clear text has `head`.
    const auto blended = [&](const std::string& head, const std::vector<int>& items,
                             std::vector<int> whole = {10, 700, 1013}) {
        whole.insert(whole.end(), items.begin(), items.end());
        whole.insert(whole.end(), {kClose, kEnd});
        std::string program = rgui::fonttest::Type1Of(whole, {}, 4);
        program.insert(3, head);
        const Loaded f = Load("/Subtype /MMType1", "/FontFile 7 0 R", program);
        const rgui::gfx::RectF b = f.Box(1);
        return std::vector<double>{b.x, b.y, b.Right(), b.Bottom(), f.Of(1).width};
    };
    const auto is = [](const std::vector<double>& got, std::initializer_list<double> wanted) {
        size_t i = 0;
        for (const double v : wanted) CHECK_NEAR(got[i++], v, 0.01);
    };
    // Moves and lines from the bearing on.
    is(box({5, 6, kMove, 100, kH, 50, kV}), {15, 6, 115, 56, 700});
    is(box({6, 1004, 5, 1022, 100, 50, 1005}), {15, 6, 115, 56, 700});
    // Numbers in all their forms.
    is(box({107, -107, kMove, 108, kH, 363, kV}), {117, -107, 225, 256, 700});
    is(box({364, -108, kMove, 999, kH, -363, kV, -900, kH}), {374, -471, 1373, -108, 700});
    // Curves: the control points count in the box.
    is(box({0, 0, kMove, 1, 2, 30, 40, 5, 6, 1008}), {10, 0, 46, 48});
    is(box({0, 0, kMove, 20, 30, 40, 50, 1030}), {10, 0, 90, 60});
    is(box({0, 0, kMove, 20, 30, 40, 50, 1031}), {10, 0, 60, 90});
    is(box({0, 0, kMove, 100, 4, kDiv, kH, 50, kV}), {10, 0, 35, 50});
    // Hints draw nothing. New ones come by an OtherSubr that gives the subroutine back.
    is(box({0, 9, 1001, 0, 9, 1003, 1, 2, 3, 4, 5, 6, 1201, 0, 0, kMove, 1, 1, 3, kOther, kPop, kCall, 30, kH, 40, kV},
           {{99, kH, kReturn}, {0, 9, 1001, kReturn}}), {10, 0, 40, 40});
    // Multiple masters: of what they blend the first is the font's own shape.
    is(box({0, 0, kMove, 30, 40, 7, 7, 4, 15, kOther, kPop, kPop, 1005, 5, kH}), {10, 0, 45, 40});
    // With weights every master counts: 30 + 0.5 x 8 - 0.25 x 4 to the right, 40 + 0.5 x 20 + 0.25 x 40 up.
    const std::vector<int> blend = {0, 0, kMove, 30, 40, 8, -4, 20, 40, 6, 15, kOther, kPop, kPop, 1005, 5, kH};
    is(blended("/WeightVector {pop} def /WeightVector [0.25 0.5 0.25] def\n", blend), {10, 0, 48, 60});
    // One value, the advance among them, of two masters.
    is(blended("/WeightVector [0.5 0.5] def\n", {30, 20, 2, 14, kOther, kPop, kH, 7, kV},
               {10, 700, 100, 2, 14, kOther, kPop, kHsbw}),
       {10, 0, 50, 7, 750});
    // Not as many values as the masters have, or more masters than fonts have.
    is(blended("/WeightVector [0.5 0.5] def\n", blend), {0, 0, 0, 0});
    is(blended("/WeightVector [1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1] def\n", blend), {10, 0, 45, 40});
    // sbw: a bearing in both directions.
    is(box({3, 4, 600, 0, kSbw}), {3, 4, 33, 44, 600});
    // The random bytes before charstrings: another number of them, and none that are not enciphered.
    is(box({5, 6, kMove, 100, kH, 50, kV}, {}, 0), {15, 6, 115, 56, 700});
    is(box({5, 6, kMove, 100, kH, 50, kV}, {}, -1), {15, 6, 115, 56, 700});
    // Contours: each closed, each begun by its move, the points of flex being no moves.
    const std::string counters = rgui::fonttest::Type1Of(
        {0, 700, kHsbw, 0, 0, kMove, 90, kH, 90, kV, -90, kH, kClose, 20, -70, kMove, 50, kV, 50, kH, -50, kV, kClose, kEnd},
        {}, 4);
    using rgui::gfx::Verb;
    const auto verbs = [](const std::string& program, int code) {
        const Loaded f = Load("/Subtype /Type1", "/FontFile 7 0 R", program);
        rgui::gfx::Path path;
        CHECK(f.font->Source()->GlyphPath(f.Of(code).glyph, path));
        return path.Verbs();
    };
    const std::vector<Verb> box3 = {Verb::MoveTo, Verb::LineTo, Verb::LineTo, Verb::LineTo, Verb::Close};
    std::vector<Verb> boxes = box3;
    boxes.insert(boxes.end(), box3.begin(), box3.end());
    CHECK(verbs(counters, 1) == boxes);
    CHECK(verbs(rgui::fonttest::Type1(), 3) ==
          (std::vector<Verb>{Verb::MoveTo, Verb::CubicTo, Verb::CubicTo, Verb::LineTo, Verb::LineTo, Verb::Close}));
    is(box({0, 1, kOther, 1, 1, kMove, 0, 2, kOther, 50, 9, 9, 3, 0, kOther, 40, kH}), {0, 0, 0, 0});
    // Glyphs that are none: too few operands, a subroutine that is not there or calls itself, a division by 0.
    is(box({0, 0, kMove, 100, kH, 50, 1005}), {0, 0, 0, 0});
    is(box({0, 0, kMove, 100, kH, 50, kV, 7, kCall}), {0, 0, 0, 0});
    is(box({0, 0, kMove, 100, kH, 50, kV, 0, kCall}, {{0, kCall}}), {0, 0, 0, 0});
    is(box({0, 0, kMove, 100, kH, 50, 0, kDiv, kV}), {0, 0, 0, 0});
    // A glyph of 48 operands an operator out of a long subroutine is refused by its length, and paid for.
    std::vector<int> hints, calls = {0, 700, kHsbw};
    for (int i = 0; i < 400; i++) hints.insert(hints.end(), {1, 2, 3, 4, 5, 1001});
    for (int i = 0; i < 40; i++) calls.insert(calls.end(), {0, kCall});
    calls.push_back(kEnd);
    hints.push_back(kReturn);
    const Loaded slow = Load("/Subtype /Type1", "/FontFile 7 0 R", rgui::fonttest::Type1Of(calls, {hints}, 4));
    rgui::gfx::Path path;
    rgui::gfx::WorkBudget work;
    work.geometry = 100000;
    CHECK(!slow.font->Source()->GlyphPath(slow.Of(1).glyph, path, &work));
    CHECK(work.geometry < 100000 - 65535 / 80 && !work.Stopped());
    work.geometry = 10;
    CHECK(!slow.font->Source()->GlyphPath(slow.Of(1).glyph, path, &work) && work.Stopped());
}

RGUI_TEST("pdf.font_type1_cipher") {
    // Every form of the cipher gives what the C++ one does, at every length and from any place.
    std::vector<uint8_t> text(300);
    uint32_t state = 1;
    for (uint8_t& byte : text) byte = static_cast<uint8_t>((state = state * 1103515245u + 12345u) >> 16);
    for (const auto undo : {rgui::pdf::UndoCipherSse2, rgui::pdf::UndoCipherAvx2, rgui::pdf::UndoCipher}) {
        if (undo == rgui::pdf::UndoCipherAvx2 && !__builtin_cpu_supports("avx2")) continue;
        for (size_t n = 0; n < text.size() - 3; n++) {
            std::vector<uint8_t> wanted = text, got = text;
            const uint16_t key = static_cast<uint16_t>(n * 40503u);
            rgui::pdf::UndoCipherScalar(wanted.data() + n % 3, n, key);
            undo(got.data() + n % 3, n, key);
            CHECK(got == wanted);
        }
    }
    // Programs of every length modulo eight, the last byte of which ends the glyph; and any first encrypted byte but
    // a blank, zero and form feed among them.
    const std::vector<int> box = {0, 500, 1013, 0, 0, 1021, 100, 1006, 700, 1007, 1009, 1014};
    const auto right = [&](const std::string& blanks, char random) {
        const std::string code = rgui::fonttest::Charstring(box);
        const std::string hidden = "/lenIV -1 def" + blanks + "/CharStrings 1 dict dup begin /g " +
                                   std::to_string(code.size()) + " RD " + code;
        const Loaded f = Load("/Subtype /Type1", "/FontFile 7 0 R",
                              "%!\n/Encoding 256 array dup 1 /g put def\neexec\n" +
                                  rgui::fonttest::Encrypted(hidden, 55665, 4, random));
        return f.Box(1).Right();
    };
    for (size_t blanks = 1; blanks < 18; blanks++) CHECK_EQ(right(std::string(blanks, ' '), 'x'), 100.0f);
    for (const int first : {0x00, 0x0C, 0x41, 0xFF}) CHECK_EQ(right(" ", static_cast<char>(first ^ 55665 >> 8)), 100.0f);
}

RGUI_TEST("pdf.font_hidden_widths") {
    // Charstrings of 60 KB before their width, for each of the 256 codes of a font without /Widths: paid for.
    std::string names;
    for (int i = 0; i < 256; i++) names += " /g";
    std::vector<int> long1;
    for (int i = 0; i < 10000; i++) long1.insert(long1.end(), {1, 2, 3, 4, 5, 1001});
    std::string calls;
    while (calls.size() < 60000) calls += rgui::fonttest::Number(-107) + "\x0A";
    const std::string type1 = rgui::fonttest::Type1Of({0, 1010}, {long1}, -1);
    const std::string cff = rgui::fonttest::CffOfSubroutines({"\x0E", calls + "\x0E"}, {}, {"\x0B"});
    for (const bool isCff : {false, true}) {
        PageWork work;
        work.geometry = 50000;
        const Loaded f = Load("/Subtype /Type1 /Encoding << /Differences [0" + (isCff ? std::string() : names) + "] >>",
                              isCff ? "/FontFile3 7 0 R" : "/FontFile 7 0 R", isCff ? cff : type1, nullptr, &work);
        CHECK(isCff ? work.geometry < 50000 - 900 : work.Stopped());
        CHECK(f.milliseconds < 200);
    }
}

RGUI_TEST("pdf.font_shared") {
    // A simple and a composite font over one program hold it once, as long as either lives.
    const std::string program = rgui::fonttest::TrueType(4, {{1, 0, 0, {{65, 1}}}});
    const auto file = PdfFile::Parse(PagePdf("", "<< >>", 100, 100,
                                             {"<< /Type /Font /Subtype /TrueType /FontDescriptor << /FontFile2 7 0 R >> >>",
                                              "<< /Type /Font /Subtype /Type0 /Encoding /Identity-H /DescendantFonts "
                                              "[<< /Subtype "
                                              "/CIDFontType2 /FontDescriptor << /FontFile2 7 0 R >> >>] >>",
                                                  Stream(program)}),
                                     nullptr);
    CHECK(file != nullptr);
    PageWork work;
    rgui::pdf::FontCache cache;
    const auto simple = cache.Load(*file, file->Object(5), nullptr, work);
    const auto composite = cache.Load(*file, file->Object(6), nullptr, work);
    CHECK_EQ(simple->Source()->SourceId(), composite->Source()->SourceId());
    CHECK(rgui::pdf::LoadFont(*file, file->Object(6), nullptr, work)->Source()->SourceId() != simple->Source()->SourceId());
    // What a page's end cut short is not kept, programs in use are.
    PageWork none;
    none.decode = 100001;   // what a font costs before its program is read, and a little
    rgui::pdf::FontCache other;
    other.Load(*file, file->Object(5), nullptr, none);
    CHECK(none.Stopped() && other.Count() == 0);
    const auto kept = std::make_shared<const rgui::pdf::FontProgram>();
    for (uint64_t i = 0; i < 1000; i++) {
        other.KeepProgram({i, i}, i == 0 ? kept : std::make_shared<const rgui::pdf::FontProgram>());
    }
    CHECK(other.FindProgram({0, 0}) == kept && !other.FindProgram({5, 5}));
    // Outlines are paid for, by their points and by the bytes of their charstrings.
    const std::string cff = rgui::fonttest::CffOfSubroutines({"\x0E", rgui::fonttest::Box(100, 700)}, {}, {});
    for (const Loaded& f : {Load("/Subtype /TrueType", "/FontFile2 7 0 R", program),
         Load("/Subtype /Type1", "/FontFile3 7 0 R", cff)}) {
        rgui::gfx::Path path;
        rgui::gfx::WorkBudget budget;
        budget.geometry = 1;
        CHECK(f.font->Source()->GlyphPath(1, path, &budget) && budget.geometry == 0);
        CHECK(!f.font->Source()->GlyphPath(1, path, &budget) && budget.Stopped());
    }
}

RGUI_TEST("pdf.font_work") {
    // Lists that say nothing are paid for by their length, as each font of a page may name the same one.
    std::string differences = "/Encoding << /Differences [", widths = "/W [";
    for (int i = 0; i < 50000; i++) {
        differences += "0/z";
        widths += "1 0 0 ";
    }
    const auto spent = [](const auto& load) {
        PageWork work;
        work.decode = uint64_t(1) << 30;
        load(work);
        return (uint64_t(1) << 30) - work.decode;
    };
    CHECK(spent([&](PageWork& work) { Load("/Subtype /Type1 " + differences + "] >>", "", "", nullptr, &work); }) > 5000000);
    CHECK(spent([&](PageWork& work) { Load("/Subtype /Type3 " + differences + "] >>", "", "", nullptr, &work); }) > 5000000);
    CHECK(spent([&](PageWork& work) {
              LoadComposite("/Encoding /Identity-H", "/Subtype /CIDFontType2 " + widths + "]",
                            rgui::fonttest::TrueType(4, {}), "", &work);
          }) > 500000);
    // Long dictionaries are looked through for every key, by each font that has them.
    std::string entries;
    for (int i = 0; i < 20000; i++) entries += "/a 1";
    for (const std::string& of : {std::string("/Subtype /TrueType "), std::string("/Subtype /Type3 ")}) {
        CHECK(spent([&](PageWork& work) { Load(of + entries, "", "", nullptr, &work); }) > 1000000);
    }
    CHECK(spent([&](PageWork& work) { Load("/Subtype /TrueType", entries, "", nullptr, &work); }) > 1000000);
    CHECK(spent([&](PageWork& work) {
              Load("/Subtype /TrueType /Encoding << " + entries + " >>", "", "", nullptr, &work);
          }) > 1000000);
    const auto composite = [&](const std::string& of) {
        return spent([&](PageWork& work) {
            LoadComposite("/Encoding /Identity-H", "/Subtype /CIDFontType2 " + of, "", "", &work);
        });
    };
    const uint64_t bare = composite("");
    CHECK(composite(entries) > bare + 1000000);
    CHECK(composite("/FontDescriptor << " + entries + " >>") > bare + 1000000);
    CHECK(composite("/CIDSystemInfo << " + entries + " >>") > bare + 1000000);
    // The names of a 'post' table are found whatever the number of glyphs.
    const std::string names = rgui::fonttest::TrueType(2, {}, std::vector<std::string>(60000, "x"));
    CHECK(spent([&](PageWork& work) {
              Load("/Subtype /TrueType /Widths [1]", "/FontFile2 7 0 R", names, nullptr, &work);
          }) > names.size() + 100000 + 60000 * 8);
    // Subtables of a cmap are looked through for each kind wanted, but not thousands of them.
    std::vector<Cmap> maps(300, Cmap{9, 9, 0, {{65, 1}}});
    maps[200] = {1, 0, 0, {{65, 2}}};
    maps[299] = {3, 0, 4, {{0xF041, 3}}};
    CHECK_EQ(TrueType(maps, "", kSymbolic)[65], 2);
    // A name longer than any glyph has is not looked at letter by letter for each code.
    std::string longNames = "/Encoding << /Differences [0";
    for (int i = 0; i < 256; i++) longNames += " 8 0 R";
    const auto file = PdfFile::Parse(PagePdf("", "<< >>", 100, 100,
                                             {"<< /Type /Font /Subtype /TrueType /BaseFont /X " + longNames + "] >> >>",
                                                 "<< >>",
                                              "<< >>", "/" + std::string(1 << 24, 'n')}),
                                     nullptr);
    CHECK(MillisecondsOf([&] {
              PageWork work;
              LoadFont(*file, file->Object(5), &TestFontIndex(), work);
          }) < 60 * rgui::test::kSlow);
    // A name of a megabyte is not folded.
    const Loaded named = Load("/Subtype /Type1 /BaseFont /" + std::string(1 << 20, 'n'), "", "", &TestFontIndex());
    CHECK(named.milliseconds < 20 * rgui::test::kSlow);
    // Text after a font that is not drawn keeps its place.
    const Loaded undrawn = LoadComposite("/Encoding /Identity-H",
                                         "/Subtype /CIDFontType0 /CIDSystemInfo << /Ordering (GB1) >> /W [7 [345]]", "");
    CHECK(undrawn.font->Unsupported() == "font:not-embedded" && !undrawn.font->Source());
    CHECK_EQ(First(undrawn, rgui::fonttest::Be16(7)).width, 345.0);
}
