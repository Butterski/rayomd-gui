// SPDX-License-Identifier: Apache-2.0
// Fonts of PDF files: encodings, the glyphs that codes show in programs of each kind, and the
// system's faces for fonts not embedded.
#include "runner.h"

#include "font_testing.h"
#include "pdf_testing.h"

#include "pdf/cmap.h"
#include "pdf/encodings.h"
#include "pdf/font_substitute.h"

#include <chrono>
#include <cstdio>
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
        return path.Transformed(font->Source()->UnitsToEm(glyph.glyph).Multiply(rgui::gfx::Matrix::Scale(1000, 1000))).Bounds();
    }
};

// Object 5 of a page's PDF is the font with these `entries`, 6 its descriptor, 7 its program.
Loaded Load(const std::string& entries, const std::string& descriptor = "", const std::string& program = "",
            const rgui::text::FontIndex* index = nullptr, PageWork* work = nullptr) {
    Loaded out;
    out.file = PdfFile::Parse(PagePdf("", "<< >>", 100, 100,
                                      {"<< /Type /Font " + entries + (descriptor.empty() ? "" : " /FontDescriptor 6 0 R") + " >>",
                                       "<< " + descriptor + " >>", Stream(program)}),
                              nullptr);
    CHECK(out.file != nullptr);
    PageWork own;
    const auto start = std::chrono::steady_clock::now();
    out.font = LoadFont(*out.file, out.file->Object(5), index, work ? *work : own);
    out.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return out;
}

Loaded TrueType(const std::vector<Cmap>& maps, const std::string& entries, int flags, const std::vector<std::string>& names = {}) {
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
    CHECK(CffStandardString(34).text == "A" && CffStandardString(390).text == "Semibold" && CffStandardString(391).text.empty());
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
    for (const char* name : {"uniD800", "uni00G0", "uni", "u110000", "u12", ".notdef", "g17", ""}) CHECK_EQ(codePoint(name), 0u);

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
    const Loaded cff = Load("/Subtype /TrueType /Encoding /WinAnsiEncoding", "/Flags 32 /FontFile2 7 0 R", rgui::fonttest::Type1C());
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
    CHECK(named[7] == 1 && named[8] == 2 && named[9] == 3 && named[65] == 3 && named[1] == 0 && named[0xB4] == 4 && named[194] == 0);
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
        const bool right = style.family == family && style.bold == bold && style.italic == italic && style.standard == standard;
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

    const auto load = [](const std::string& entries) { return Load("/Subtype /Type1 " + entries, "", "", &TestFontIndex()); };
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
    if (arial.Of('H').glyph != 'H' + 1) {
        CHECK_EQ(arial.font->Source()->SourceId(), load("/BaseFont /Helvetica").font->Source()->SourceId());
    }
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
    const Loaded named = Load("/Subtype /Type1 /Encoding << /BaseEncoding /WinAnsiEncoding /Differences [7 /foo /flex] >> /FirstChar 7 "
                              "/Widths [444]", descriptor, rgui::fonttest::Type1());
    CHECK(named[7] != 0 && named[8] != 0 && named[65] != 0 && named[0xB4] != 0 && named[1] == 0 && named.Of(7).width == 444);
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
                         "1 begincidchar <41> 7 endcidchar 2 begincidrange <8140> <8142> 100 % a comment\n<20> <22> 1 endcidrange"),
             std::string());
    CHECK(mixed.vertical);
    CHECK(codes(mixed, "\x41\x81\x41\x20\xFF\x81") == (Codes{0x41, 0x8141, 0x20, 0xFF}));
    CHECK(mixed.Of(0x41) == 7 && mixed.Of(0x8141) == 101 && mixed.Of(0x8143) == 0 && mixed.Of(0x22) == 3 && mixed.Of(0xFFFFFFFF) == 0);
    // What a /ToUnicode map says: strings, arrays of them, pairs; not several letters for one code.
    CMap unicode;
    read(unicode, "1 begincodespacerange <0000> <FFFF> endcodespacerange 3 beginbfchar <0001> <0041> <0002> <D83DDE00> <0003> "
                  "<00660069> endbfchar 2 beginbfrange <0010> <0012> <0061> <0020> <0021> [<0078> <0079> <007A>] endbfrange");
    CHECK(unicode.Of(1) == 0x41 && unicode.Of(2) == 0x1F600 && unicode.Of(3) == 0 && unicode.Of(0x12) == 0x63);
    CHECK(unicode.Of(0x20) == 0x78 && unicode.Of(0x21) == 0x79 && unicode.Of(0x22) == 0);
    CMap based;
    CHECK_EQ(read(based, "/Identity-H usecmap 1 begincidchar <0005> 9 endcidchar"), std::string("Identity-H"));
    based.AddIdentity();
    CHECK(based.Of(5) == 9 && based.Of(6) == 6);
    CHECK(codes(*CMap::Unicode(true), std::string_view("\0A\xD8\x3D\xDE\x00\xD8", 7)) == (Codes{0x41, 0x1F600}));
    CHECK(codes(*CMap::Unicode(false), std::string_view("\xD8\x3D\xDE\x00", 4)) == (Codes{0xD83D, 0xDE00}));
    CHECK(codes(*CMap::ShiftJis(), "A\x88\x9F\xB1") == (Codes{0x41, 0x889F, 0xB1}));
    CHECK(rgui::pdf::ShiftJisCodePoint(0x889F) == 0x4E9C && rgui::pdf::ShiftJisCodePoint(0xB1) == 0xFF71);
    CHECK(rgui::pdf::ShiftJisCodePoint(0xFC4B) == 0x9ED1 && rgui::pdf::ShiftJisCodePoint(0xFCFC) == 0);
    for (const uint32_t none : {0x80u, 0xA0u, 0xFFu, 0x8100u, 0x813Fu, 0x8540u, 0xFD40u, 0xFFFFu}) CHECK_EQ(rgui::pdf::ShiftJisCodePoint(none), 0u);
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
Loaded LoadComposite(const std::string& entries, const std::string& cidFont, const std::string& program, const std::string& stream = "",
                     PageWork* work = nullptr) {
    Loaded out;
    out.file = PdfFile::Parse(PagePdf("", "<< >>", 100, 100,
                                      {"<< /Type /Font /Subtype /Type0 /DescendantFonts [6 0 R] " + entries + " >>",
                                       "<< /Type /Font " + cidFont + (program.empty() ? "" : " /FontDescriptor << /FontFile2 7 0 R >>") + " >>",
                                       Stream(program), Stream(stream)}),
                              nullptr);
    CHECK(out.file != nullptr);
    PageWork own;
    out.font = LoadFont(*out.file, out.file->Object(5), &TestFontIndex(), work ? *work : own);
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
                                       "1 begincodespacerange <00> <FF> endcodespacerange 1 begincidrange <20> <22> 1 endcidrange");
    CHECK(First(bytes, " ").glyph == 1 && First(bytes, " ").wordSpace && First(bytes, "!").glyph == 2 && First(bytes, "!").width == 222);
    CHECK(LoadComposite("/Encoding 8 0 R", "", program, "/90ms-RKSJ-H usecmap").font->Unsupported() == "font:cmap");
    CHECK(LoadComposite("/Encoding /UniJIS-UCS2-H", "", program).font->Unsupported() == "font:cmap");
    CHECK(LoadComposite("/Encoding /GBK-EUC-H", "", "").font->Unsupported() == "font:cmap");
    // Downwards: the origin is half the advance to the right and 880 up unless /W2 says otherwise.
    const Loaded down = LoadComposite("/Encoding /Identity-V", "/Subtype /CIDFontType2 /DW 600 /DW2 [800 -900] /W2 [2 [-500 1 2] 3 9 -7 8 9]", program);
    CHECK(down.font->Vertical());
    const PdfGlyph other = First(down, rgui::fonttest::Be16(1)), own = First(down, rgui::fonttest::Be16(2)), range = First(down, rgui::fonttest::Be16(9));
    CHECK(other.width == -900 && other.originX == 300 && other.originY == 800 && own.width == -500 && own.originX == 1 && own.originY == 2);
    CHECK(range.width == -7 && range.originX == 8 && range.originY == 9);

    // Not embedded: through /ToUnicode, else by the glyph numbers TrueType fonts share, where 36 is A.
    const Loaded mapped = LoadComposite("/Encoding /Identity-H /ToUnicode 8 0 R", "/BaseFont /Arial /Subtype /CIDFontType2 /W [5 [200]]", "",
                                        "1 beginbfchar <0005> <0048> endbfchar");
    if (!mapped.font->Unsupported().empty()) {
        std::printf("skip pdf.font_cmaps: no face for Arial\n");
        return;
    }
    const Loaded shared = LoadComposite("/Encoding /Identity-H", "/BaseFont /Arial /Subtype /CIDFontType2 /DW 722", "");
    const Loaded latin = LoadComposite("/Encoding /UniGB-UTF16-H", "/BaseFont /Arial /Subtype /CIDFontType0 /W [1 95 500]", "");
    CHECK(First(mapped, rgui::fonttest::Be16(5)).shown && !First(mapped, rgui::fonttest::Be16(6)).shown);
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
    CHECK(LoadComposite("/Encoding /Identity-H", "/Subtype /CIDFontType0 /BaseFont /Arial /CIDSystemInfo << /Ordering (GB1) >>", "")
              .font->Unsupported() == "font:not-embedded");
    // Adobe-Japan1's letters: A is 34, and 264 half as wide.
    const Loaded japan = LoadComposite("/Encoding /Identity-H", "/Subtype /CIDFontType0 /BaseFont /Arial /CIDSystemInfo << /Ordering (Japan1) >>", "");
    CHECK(First(japan, rgui::fonttest::Be16(34)).glyph == First(shared, rgui::fonttest::Be16(36)).glyph);
    CHECK(First(japan, rgui::fonttest::Be16(264)).glyph == First(shared, rgui::fonttest::Be16(36)).glyph);
}

RGUI_TEST("pdf.font_type3") {
    const auto file = PdfFile::Parse(PagePdf("", "<< >>", 100, 100,
                                             {"<< /Type /Font /Subtype /Type3 /FontMatrix [0.01 0 0 0.01 0 0] /FirstChar 65 /Widths [50 60] "
                                              "/Encoding << /Differences [65 /a /b /c] >> /CharProcs << /b 6 0 R /a 7 0 R >> /Resources << /X 1 >> >>",
                                              Stream("b"), Stream("a")}),
                                     nullptr);
    CHECK(file != nullptr);
    PageWork work;
    rgui::pdf::FontCache cache;
    const auto font = cache.Load(*file, file->Object(5), nullptr, work), again = cache.Load(*file, file->Object(5), nullptr, work);
    const rgui::pdf::Type3Font* const data = font->Type3();
    CHECK(data != nullptr && again.get() != font.get() && cache.Count() == 0);
    CHECK(data->id != 0 && again->Type3()->id == data->id && data->matrix.a == 0.01);
    CHECK(data->procs[65] && file->Resolve(*data->procs[65]).IsStream() && data->procs[65]->refNum == 7 && data->procs[66]->refNum == 6);
    CHECK(!data->procs[67] && !data->procs[0] && data->resources && data->resources->Find("X"));
    PdfGlyph glyph;
    size_t at = 0;
    CHECK(font->Next("B", at, glyph) && glyph.glyph == 66 && glyph.shown);
    CHECK_NEAR(glyph.width, 600, 1e-9);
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
}
