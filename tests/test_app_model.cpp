// SPDX-License-Identifier: Apache-2.0
// The app's model: export settings, the document, the build worker and the arguments.
#include "app_harness.h"
#include "headless_platform.h"
#include "runner.h"

#include "app/args.h"
#include "app/buildworker.h"
#include "app/document.h"
#include "app/exportsettings.h"
#include "app/notes.h"
#include "common/file_io.h"
#include "core/rayomd_pdf_source.h"
#include "pdf/reader.h"
#include "ui/settingsfile.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using rgui::Document;
using rgui::ExportSettings;

// An empty directory of its own for a test, under the build directory.
fs::path TempDir(const char* name) {
    const fs::path dir = fs::u8path(rgui::test::BuildDir()) / "test-app" / name;
    std::error_code error;
    fs::remove_all(dir, error);
    fs::create_directories(dir, error);
    return dir;
}

std::string Utf8(const fs::path& path) {
    return path.u8string();
}

std::string ReadFile(const fs::path& path) {
    std::string content;
    if (!RayoMd::File::ReadAll(path, 1u << 30, content)) return "<unreadable>";
    return content;
}

bool StartsWith(const std::string& text, const std::string& prefix) {
    return text.compare(0, prefix.size(), prefix) == 0;
}

// ---------------------------------------------------------------------------------------------
// Export settings

RGUI_TEST("app.exportsettings.defaults") {
    ExportSettings settings;
    const TinyPdf::PdfOptions options = settings.ToPdfOptions("/doc/a.md", false);
    const TinyPdf::PdfOptions engine;  // the CLI's defaults
    CHECK(options.style == engine.style);
    CHECK(options.margin.preset == TinyPdf::MarginPreset::Normal);
    CHECK_EQ(options.pageSize.width, engine.pageSize.width);
    CHECK_EQ(options.pageSize.height, engine.pageSize.height);
    CHECK_EQ(options.sourcePath, std::string("/doc/a.md"));
    CHECK_EQ(options.enableUrlImages, false);
    CHECK_EQ(options.embedSource, false);
    CHECK_EQ(options.pageNumbers, false);
    CHECK_EQ(options.compress, false);
    CHECK_EQ(options.fastImages, false);
    CHECK_EQ(options.pdfa, false);
    CHECK_EQ(options.pdfua, false);
    CHECK_EQ(options.pdfua2, false);
    CHECK_EQ(options.imageDpi, 0);
    CHECK(options.emoji == TinyPdf::EmojiStyle::Text);
    CHECK_EQ(options.highlightCode, true);
    CHECK_EQ(options.diagrams, engine.diagrams);
    CHECK_EQ(options.toc, false);
    CHECK_EQ(options.tocDepth, 3);
    CHECK_EQ(options.numberHeadings, engine.numberHeadings);
    CHECK_EQ(options.pageBreakBeforeLevel, engine.pageBreakBeforeLevel);
    CHECK(options.dialect == engine.dialect);
    CHECK(options.imageCacheDirectory.empty());
    CHECK(options.theme.fontPath.empty());
    CHECK_EQ(settings.openAfterExport, true);
    CHECK_EQ(settings.format, static_cast<int>(ExportSettings::kPdf));
    CHECK_EQ(std::string(settings.Extension()), std::string(".pdf"));
    CHECK_EQ(options.embedFonts, false);
}

RGUI_TEST("app.exportsettings.mapping") {
    ExportSettings settings;
    settings.imageCacheDirectory = "/cache/images";
    CHECK_EQ(settings.ToPdfOptions("", false).imageCacheDirectory, std::string("/cache/images"));

    settings.style = ExportSettings::kModern;
    CHECK(settings.ToPdfOptions("", false).style == TinyPdf::PdfStyle::Modern);
    settings.style = ExportSettings::kTech;
    CHECK(settings.ToPdfOptions("", false).style == TinyPdf::PdfStyle::Tech);

    settings.margin = ExportSettings::kCompact;
    CHECK(settings.ToPdfOptions("", false).margin.preset == TinyPdf::MarginPreset::Compact);
    settings.margin = ExportSettings::kWide;
    CHECK(settings.ToPdfOptions("", false).margin.preset == TinyPdf::MarginPreset::Wide);
    settings.margin = ExportSettings::kCustomMargin;
    settings.customMarginInches = 1.5;
    const TinyPdf::PdfMargin custom = settings.ToPdfOptions("", false).margin;
    CHECK(custom.preset == TinyPdf::MarginPreset::Custom);
    CHECK_NEAR(custom.customPoints, 108.0, 1e-9);

    struct Size {
        int index;
        double width, height;
    };
    const Size sizes[] = {{ExportSettings::kA4, 595, 842}, {ExportSettings::kA3, 842, 1191},
                          {ExportSettings::kA5, 420, 595}, {ExportSettings::kLetter, 612, 792},
                          {ExportSettings::kLegal, 612, 1008}};
    for (const Size& size : sizes) {
        settings.pageSize = size.index;
        settings.landscape = false;
        CHECK_EQ(settings.ToPdfOptions("", false).pageSize.width, size.width);
        CHECK_EQ(settings.ToPdfOptions("", false).pageSize.height, size.height);
        settings.landscape = true;
        CHECK_EQ(settings.ToPdfOptions("", false).pageSize.width, size.height);
        CHECK_EQ(settings.ToPdfOptions("", false).pageSize.height, size.width);
    }
    settings.pageSize = ExportSettings::kLetter;
    settings.landscape = true;
    CHECK_EQ(settings.ToPdfOptions("", false).pageSize.width, 792.0);
    CHECK_EQ(settings.ToPdfOptions("", false).pageSize.height, 612.0);
    settings.pageSize = ExportSettings::kCustomPage;
    settings.landscape = false;
    settings.customWidthMm = 100;
    settings.customHeightMm = 200;
    CHECK_NEAR(settings.ToPdfOptions("", false).pageSize.width, 283.46, 0.005);
    CHECK_NEAR(settings.ToPdfOptions("", false).pageSize.height, 566.93, 0.005);

    settings.toc = true;
    settings.tocDepth = 5;
    settings.pageNumbers = true;
    settings.compress = true;
    settings.fastImages = true;
    settings.pdfa = true;
    settings.pdfua = ExportSettings::kUa1;
    settings.photos = ExportSettings::kPhotos220;
    settings.embedSource = true;
    settings.highlightCode = false;
    settings.diagrams = false;
    settings.urlImages = true;
    TinyPdf::PdfOptions options = settings.ToPdfOptions("/doc/a.md", false);
    CHECK_EQ(options.toc, true);
    CHECK_EQ(options.tocDepth, 5);
    // Numbering is off until checked, whatever its depth; the page-break index is the level.
    settings.numberDepth = 4;
    CHECK_EQ(settings.ToPdfOptions("", false).numberHeadings, 0);
    settings.numberHeadings = true;
    CHECK_EQ(settings.ToPdfOptions("", false).numberHeadings, 4);
    settings.pageBreakBefore = ExportSettings::kBreakBeforeH2;
    CHECK_EQ(settings.ToPdfOptions("", false).pageBreakBeforeLevel, 2);
    settings.dialect = ExportSettings::kObsidian;
    CHECK(settings.ToPdfOptions("", true).dialect == TinyPdf::MarkdownDialect::Obsidian);
    CHECK_EQ(options.pageNumbers, true);
    CHECK_EQ(options.compress, true);
    CHECK_EQ(options.fastImages, true);
    CHECK_EQ(options.pdfa, true);
    CHECK_EQ(options.pdfua, true);
    CHECK_EQ(options.pdfua2, false);
    CHECK_EQ(options.imageDpi, 220);
    CHECK(options.emoji == TinyPdf::EmojiStyle::Text);
    CHECK_EQ(options.embedSource, true);
    CHECK_EQ(options.highlightCode, false);
    CHECK_EQ(options.diagrams, false);
#ifdef _WIN32
    CHECK_EQ(options.enableUrlImages, true);
#else
    CHECK_EQ(options.enableUrlImages, false);  // the Linux engine has no URL images
#endif

    // A preview never compresses and never embeds the source; the rest stays.
    options = settings.ToPdfOptions("/doc/a.md", true);
    CHECK_EQ(options.compress, false);
    CHECK_EQ(options.embedSource, false);
    CHECK_EQ(options.pdfa, true);
    CHECK_EQ(options.toc, true);
    // Nor does it reduce photos: each build would read their files again.
    CHECK_EQ(options.imageDpi, 0);
    settings.pdfua = ExportSettings::kUa2;
    settings.colorEmoji = true;
    options = settings.ToPdfOptions("/doc/a.md", true);
    CHECK_EQ(options.pdfua, true);
    CHECK_EQ(options.pdfua2, true);
    CHECK(options.emoji == TinyPdf::EmojiStyle::Color);
    CHECK_EQ(options.sourcePath, std::string("/doc/a.md"));

    // The options of notes and long pages.
    CHECK(options.footnotes == TinyPdf::FootnotePlacement::End);
    CHECK_EQ(options.embedsAsLinks, false);
    CHECK(options.vaultRoot.empty());
    CHECK_EQ(options.backlinks, false);
    CHECK_EQ(options.blackText, false);
    CHECK_EQ(options.hideTags, false);
    CHECK_EQ(settings.LinkDepth(), 0);
    settings.footnotes = ExportSettings::kFootnotesPage;
    settings.embeds = ExportSettings::kEmbedLink;
    settings.vaultFolder = "/vault";
    settings.backlinks = true;
    settings.blackText = true;
    settings.hideTags = true;
    CHECK_EQ(settings.ToPdfOptions("/doc/a.md", true).blackText, true);   // the preview shows the print too
    CHECK_EQ(settings.ToPdfOptions("/doc/a.md", true).hideTags, true);
    options = settings.ToPdfOptions("/doc/a.md", false);
    CHECK(options.footnotes == TinyPdf::FootnotePlacement::Page);
    CHECK_EQ(options.embedsAsLinks, true);
    CHECK_EQ(options.vaultRoot, std::string("/vault"));
    CHECK_EQ(options.backlinks, false);   // only with linked notes
    settings.linkedNotes = ExportSettings::kLinked2;
    CHECK_EQ(settings.LinkDepth(), 2);
    CHECK_EQ(settings.ToPdfOptions("/doc/a.md", false).backlinks, true);
    CHECK_EQ(settings.ToPdfOptions("/doc/a.md", true).backlinks, false);   // never in a preview
    settings.embedFonts = true;
    CHECK_EQ(settings.ToPdfOptions("/doc/a.md", false).embedFonts, true);
    CHECK_EQ(settings.ToPdfOptions("/doc/a.md", true).embedFonts, false);  // never in a preview
    settings.format = ExportSettings::kEpub;
    CHECK_EQ(std::string(settings.Extension()), std::string(".epub"));
    settings.format = ExportSettings::kDocx;
    CHECK_EQ(std::string(settings.Extension()), std::string(".docx"));

    // Auto height: the custom width, a nominal height of width x sqrt(2), no landscape swap.
    settings.pageSize = ExportSettings::kCustomPage;
    settings.customWidthMm = 210;
    settings.customHeightMm = 100;
    settings.landscape = true;
    settings.autoHeight = true;
    TinyPdf::PdfPageSize page = settings.ToPdfOptions("", true).pageSize;
    CHECK(page.autoHeight);
    CHECK_NEAR(page.width, 595.28, 0.005);
    CHECK_NEAR(page.height, 595.28 * 1.41421356, 0.01);
    // Only the custom size has it.
    settings.pageSize = ExportSettings::kA4;
    page = settings.ToPdfOptions("", true).pageSize;
    CHECK(!page.autoHeight);
    CHECK_EQ(page.width, 842.0);
}

RGUI_TEST("app.exportsettings.theme") {
    const fs::path dir = TempDir("theme");
    ExportSettings settings;

    settings.themeFile = Utf8(dir / "missing.theme");
    CHECK(!settings.ReloadTheme());
    CHECK_EQ(settings.themeError, "cannot read " + settings.themeFile);

    CHECK(RayoMd::File::WriteAll(dir / "good.theme", "heading-color = #112233\nfont = fonts/Body.ttf\n"));
    settings.themeFile = Utf8(dir / "good.theme");
    CHECK(settings.ReloadTheme());
    CHECK(settings.themeError.empty());
    TinyPdf::PdfOptions options = settings.ToPdfOptions("", false);
    CHECK_EQ(options.theme.headingColor, 0x112233);
    // Relative paths are the theme file's.
    CHECK_EQ(options.theme.fontPath, Utf8(dir) + "/fonts/Body.ttf");

    CHECK(RayoMd::File::WriteAll(dir / "bad.theme", "heading-color = #112233\nwobble = 3\n"));
    settings.themeFile = Utf8(dir / "bad.theme");
    CHECK(!settings.ReloadTheme());
    CHECK(settings.themeError.find("line 2") != std::string::npos);
    CHECK(settings.themeError.find("wobble") != std::string::npos);
    // A bad file leaves no half-read theme behind.
    CHECK_EQ(settings.ToPdfOptions("", false).theme.headingColor, TinyPdf::PdfTheme::kStyleColor);

    settings.themeFile.clear();
    CHECK(settings.ReloadTheme());
    CHECK(settings.themeError.empty());
}

RGUI_TEST("app.exportsettings.persist") {
    const fs::path dir = TempDir("persist");
    ExportSettings settings;
    settings.style = ExportSettings::kTech;
    settings.margin = ExportSettings::kCustomMargin;
    settings.customMarginInches = 0.35;
    settings.pageSize = ExportSettings::kCustomPage;
    settings.landscape = true;
    settings.customWidthMm = 123.4;
    settings.customHeightMm = 432.1;
    settings.autoHeight = true;
    settings.footnotes = ExportSettings::kFootnotesPage;
    settings.embeds = ExportSettings::kEmbedLink;
    settings.vaultFolder = Utf8(dir / "Vault ż");
    settings.linkedNotes = ExportSettings::kLinked3;
    settings.backlinks = true;
    settings.blackText = true;
    settings.hideTags = true;
    settings.toc = true;
    settings.tocDepth = 6;
    settings.numberHeadings = true;
    settings.numberDepth = 2;
    settings.pageBreakBefore = ExportSettings::kBreakBeforeH3;
    settings.dialect = ExportSettings::kObsidian;
    settings.pageNumbers = true;
    settings.compress = true;
    settings.fastImages = true;
    settings.pdfa = true;
    settings.pdfua = ExportSettings::kUa2;
    settings.photos = ExportSettings::kPhotos150;
    settings.colorEmoji = true;
    settings.embedSource = true;
    settings.highlightCode = false;
    settings.diagrams = false;
    settings.urlImages = true;
    settings.themeFile = Utf8(dir / "zażółć.theme");
    settings.openAfterExport = false;
    settings.format = ExportSettings::kDocx;
    settings.embedFonts = true;

    rgui::ui::SettingsFile file;
    settings.Store(file);
    CHECK(file.Has("export.customMarginInches"));
    CHECK(file.Save(dir / "settings.ini"));
    rgui::ui::SettingsFile reread;
    CHECK(reread.Load(dir / "settings.ini"));
    ExportSettings loaded;
    loaded.Load(reread);
    CHECK_EQ(loaded.style, settings.style);
    CHECK_EQ(loaded.margin, settings.margin);
    CHECK_EQ(loaded.customMarginInches, settings.customMarginInches);
    CHECK_EQ(loaded.pageSize, settings.pageSize);
    CHECK_EQ(loaded.landscape, true);
    CHECK_EQ(loaded.customWidthMm, settings.customWidthMm);
    CHECK_EQ(loaded.customHeightMm, settings.customHeightMm);
    CHECK_EQ(loaded.autoHeight, true);
    CHECK_EQ(loaded.footnotes, ExportSettings::kFootnotesPage);
    CHECK_EQ(loaded.embeds, ExportSettings::kEmbedLink);
    CHECK_EQ(loaded.vaultFolder, settings.vaultFolder);
    CHECK_EQ(loaded.linkedNotes, ExportSettings::kLinked3);
    CHECK_EQ(loaded.backlinks, true);
    CHECK_EQ(loaded.blackText, true);
    CHECK_EQ(loaded.hideTags, true);
    CHECK_EQ(loaded.toc, true);
    CHECK_EQ(loaded.tocDepth, 6);
    CHECK_EQ(loaded.numberHeadings, true);
    CHECK_EQ(loaded.numberDepth, 2);
    CHECK_EQ(loaded.pageBreakBefore, ExportSettings::kBreakBeforeH3);
    CHECK_EQ(loaded.dialect, ExportSettings::kObsidian);
    CHECK_EQ(loaded.pageNumbers, true);
    CHECK_EQ(loaded.compress, true);
    CHECK_EQ(loaded.fastImages, true);
    CHECK_EQ(loaded.pdfa, true);
    CHECK_EQ(loaded.pdfua, ExportSettings::kUa2);
    CHECK_EQ(loaded.photos, ExportSettings::kPhotos150);
    CHECK_EQ(loaded.colorEmoji, true);
    CHECK_EQ(loaded.embedSource, true);
    CHECK_EQ(loaded.highlightCode, false);
    CHECK_EQ(loaded.diagrams, false);
    CHECK_EQ(loaded.urlImages, true);
    CHECK_EQ(loaded.themeFile, settings.themeFile);
    CHECK_EQ(loaded.openAfterExport, false);
    CHECK_EQ(loaded.format, static_cast<int>(ExportSettings::kDocx));
    CHECK_EQ(loaded.embedFonts, true);
    // Loading read the (missing) theme file.
    CHECK_EQ(loaded.themeError, "cannot read " + settings.themeFile);

    // Hand edits out of range are clamped, unknown indices and junk get the defaults.
    rgui::ui::SettingsFile edited;
    edited.SetInt("export.style", 7);
    edited.SetInt("export.margin", -1);
    edited.SetDouble("export.customMarginInches", 9);
    edited.SetInt("export.pageSize", 6);
    edited.SetDouble("export.customWidthMm", 1);
    edited.SetDouble("export.customHeightMm", 99999);
    edited.SetInt("export.tocDepth", 0);
    edited.SetInt("export.numberDepth", 9);
    edited.SetInt("export.pageBreakBefore", 4);
    edited.SetInt("export.dialect", -1);
    edited.SetInt("export.footnotes", 2);
    edited.SetInt("export.embeds", 5);
    edited.SetInt("export.linkedNotes", 4);
    edited.SetInt("export.pdfua", 3);
    edited.SetInt("export.photos", 5);
    edited.SetString("export.highlightCode", "maybe");
    loaded.Load(edited);
    CHECK_EQ(loaded.style, ExportSettings::kElegant);
    CHECK_EQ(loaded.margin, ExportSettings::kNormal);
    CHECK_EQ(loaded.customMarginInches, 2.0);
    CHECK_EQ(loaded.pageSize, ExportSettings::kA4);
    CHECK_EQ(loaded.customWidthMm, 50.8);
    CHECK_EQ(loaded.customHeightMm, 5080.0);
    CHECK_EQ(loaded.tocDepth, 1);
    CHECK_EQ(loaded.numberDepth, 6);
    CHECK_EQ(loaded.pageBreakBefore, ExportSettings::kNoPageBreak);
    CHECK_EQ(loaded.dialect, ExportSettings::kGitHub);
    CHECK_EQ(loaded.highlightCode, true);
    CHECK_EQ(loaded.landscape, false);
    CHECK(loaded.themeFile.empty());
    CHECK_EQ(loaded.footnotes, ExportSettings::kFootnotesEnd);
    CHECK_EQ(loaded.embeds, ExportSettings::kEmbedContent);
    CHECK_EQ(loaded.linkedNotes, ExportSettings::kLinkedOff);
    CHECK(loaded.vaultFolder.empty());
    CHECK_EQ(loaded.autoHeight, false);
    CHECK_EQ(loaded.backlinks, false);
    CHECK_EQ(loaded.blackText, false);
    CHECK_EQ(loaded.hideTags, false);
    CHECK_EQ(loaded.pdfua, ExportSettings::kUaOff);
    CHECK_EQ(loaded.photos, ExportSettings::kPhotosWhole);
    CHECK_EQ(loaded.colorEmoji, false);
    CHECK(loaded.themeError.empty());
    // Until 2.0.0 PDF/UA was a switch.
    for (const auto& [stored, meant] : {std::pair("true", ExportSettings::kUa1), std::pair("false", ExportSettings::kUaOff)}) {
        rgui::ui::SettingsFile older;
        older.SetString("export.pdfua", stored);
        loaded.Load(older);
        CHECK_EQ(loaded.pdfua, static_cast<int>(meant));
    }
}

// ---------------------------------------------------------------------------------------------
// Document

RGUI_TEST("app.document.crlf") {
    const fs::path dir = TempDir("crlf");
    CHECK(RayoMd::File::WriteAll(dir / "win.md", "# Title\r\n\r\nText\r\n"));
    Document doc;
    std::string status;
    CHECK(doc.Open(Utf8(dir / "win.md"), status));
    CHECK(status.empty());
    CHECK_EQ(doc.text, std::string("# Title\n\nText\n"));
    CHECK_EQ(doc.crlf, true);
    CHECK_EQ(doc.filePath, Utf8(dir / "win.md"));
    CHECK_EQ(doc.displayName, std::string("win.md"));
    CHECK_EQ(doc.modified, false);

    doc.text += "More\n";
    doc.modified = true;
    CHECK(doc.Save(Utf8(dir / "copy.md"), status));
    CHECK_EQ(status, std::string("Saved copy.md"));
    CHECK_EQ(ReadFile(dir / "copy.md"), std::string("# Title\r\n\r\nText\r\nMore\r\n"));
    CHECK(!fs::exists(dir / "copy.md.tmp"));
    CHECK_EQ(doc.filePath, Utf8(dir / "copy.md"));
    CHECK_EQ(doc.displayName, std::string("copy.md"));
    CHECK_EQ(doc.modified, false);

    // A CR run before LF never survives into the text, so it stays LF-only; a lone CR does.
    CHECK(RayoMd::File::WriteAll(dir / "odd.md", "a\r\r\nb\rc"));
    CHECK(doc.Open(Utf8(dir / "odd.md"), status));
    CHECK_EQ(doc.text, std::string("a\nb\rc"));
    CHECK_EQ(doc.crlf, true);

    // A run of lone CRs is read once: read again from each of its CRs, these 256 KiB were 3 * 10^10
    // steps on the loader thread.
    const std::string crs(size_t(256) << 10, '\r');
    CHECK(RayoMd::File::WriteAll(dir / "crs.md", crs + "x\r\r\ny"));
    const auto opening = std::chrono::steady_clock::now();
    CHECK(doc.Open(Utf8(dir / "crs.md"), status));
    CHECK(std::chrono::steady_clock::now() - opening < std::chrono::seconds(5));
    CHECK_EQ(doc.text, crs + "x\ny");

    // LF files stay LF, and saving over the file itself works.
    CHECK(RayoMd::File::WriteAll(dir / "unix.md", "one\ntwo\n"));
    CHECK(doc.Open(Utf8(dir / "unix.md"), status));
    CHECK_EQ(doc.crlf, false);
    doc.text = "one\ntwo\nthree\n";
    CHECK(doc.Save(doc.filePath, status));
    CHECK_EQ(ReadFile(dir / "unix.md"), std::string("one\ntwo\nthree\n"));

    // A save that cannot be written leaves the document as it was.
    CHECK(!doc.Save(Utf8(dir / "no-such-dir" / "x.md"), status));
    CHECK_EQ(status, std::string("Cannot save x.md"));
    CHECK_EQ(doc.filePath, Utf8(dir / "unix.md"));
    CHECK(!fs::exists(dir / "no-such-dir"));
}

RGUI_TEST("app.document.refuse") {
    const fs::path dir = TempDir("refuse");
    CHECK(RayoMd::File::WriteAll(dir / "good.md", "kept\n"));
    CHECK(RayoMd::File::WriteAll(dir / "bad.md", std::string("abc\xff\xfe def", 9)));
    Document doc;
    std::string status;
    CHECK(doc.Open(Utf8(dir / "good.md"), status));
    doc.text = "kept, edited\n";
    doc.modified = true;

    CHECK(!doc.Open(Utf8(dir / "bad.md"), status));
    CHECK_EQ(status, std::string("Not a UTF-8 text file: bad.md"));
    CHECK_EQ(doc.text, std::string("kept, edited\n"));
    CHECK_EQ(doc.filePath, Utf8(dir / "good.md"));
    CHECK_EQ(doc.modified, true);

    CHECK(!doc.Open(Utf8(dir / "missing.md"), status));
    CHECK_EQ(status, std::string("Cannot read missing.md"));
    CHECK_EQ(doc.text, std::string("kept, edited\n"));

    // A PDF without an embedded source is refused with the engine's reason.
    std::string pdf;
    CHECK(TinyPdf::BuildPdf("# Plain\n", TinyPdf::PdfOptions(), pdf).Ok());
    CHECK(RayoMd::File::WriteAll(dir / "plain.pdf", pdf));
    CHECK(!doc.Open(Utf8(dir / "plain.pdf"), status));
    CHECK_EQ(status, std::string(RayoMd::PdfSource::StatusMessage(RayoMd::PdfSource::Status::NotReversible)));
    CHECK_EQ(doc.text, std::string("kept, edited\n"));
    CHECK_EQ(doc.filePath, Utf8(dir / "good.md"));
}

RGUI_TEST("app.document.recover") {
    const fs::path dir = TempDir("recover");
    const std::string source = "---\ntitle: Kept\n---\n\n# Zażółć\n\n<!-- hidden -->\nText with `code`.\n";
    TinyPdf::PdfOptions options;
    options.embedSource = true;
    std::string pdf;
    CHECK(TinyPdf::BuildPdf(source, options, pdf).Ok());
    CHECK(RayoMd::File::WriteAll(dir / "Report.PDF", pdf));

    Document doc;
    std::string status;
    CHECK(doc.Open(Utf8(dir / "Report.PDF"), status));
    CHECK_EQ(doc.text, source);
    CHECK(doc.filePath.empty());
    CHECK_EQ(doc.displayName, std::string("Report.md"));
    CHECK_EQ(doc.modified, false);
    CHECK_EQ(doc.crlf, false);
    CHECK_EQ(status, "Recovered " + std::to_string(source.size()) +
                         " validated bytes (SHA-256 valid) from Report.PDF. Ctrl+S saves the Markdown.");

    // A damaged reversible PDF is refused, the recovered document kept.
    std::string damaged = pdf;
    size_t changed = 0;
    for (size_t at = damaged.find("hidden"); at != std::string::npos; at = damaged.find("hidden", at)) {
        damaged[at] = 'H';
        changed++;
    }
    CHECK(changed > 0);
    CHECK(RayoMd::File::WriteAll(dir / "damaged.pdf", damaged));
    CHECK(!doc.Open(Utf8(dir / "damaged.pdf"), status));
    CHECK(!status.empty());
    CHECK_EQ(doc.text, source);
    CHECK_EQ(doc.displayName, std::string("Report.md"));
}

RGUI_TEST("app.document.stats") {
    CHECK_EQ(Document::ComputeStats("").lines, size_t(1));
    CHECK_EQ(Document::ComputeStats("").words, size_t(0));
    CHECK_EQ(Document::ComputeStats("Hello  world\n\tfoo\r\nbar").lines, size_t(3));
    CHECK_EQ(Document::ComputeStats("Hello  world\n\tfoo\r\nbar").words, size_t(4));
    CHECK_EQ(Document::ComputeStats("a\n\n").lines, size_t(3));
    CHECK_EQ(Document::ComputeStats("a\n\n").words, size_t(1));
    // Only space, tab, LF and CR separate words: punctuation and non-ASCII letters do not.
    CHECK_EQ(Document::ComputeStats("zażółć gęślą-jaźń, 中文").words, size_t(3));
    // The 16-byte blocks agree with a byte at a time: every length and alignment around block and
    // count-flush (255 blocks) edges, separators dense and sparse.
    const auto reference = [](std::string_view text) {
        rgui::DocumentStats s;
        bool inWord = false;
        for (char c : text) {
            if (c == '\n') s.lines++;
            const bool sep = c == ' ' || c == '\t' || c == '\n' || c == '\r';
            if (!sep && !inWord) s.words++;
            inWord = !sep;
        }
        return s;
    };
    uint32_t seed = 12345;
    const auto next = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return seed >> 8;
    };
    const char alphabet[] = {' ', '\t', '\n', '\r', 'a', 'Z', '\x80', '\xff', '-', '\0'};
    std::string big;
    for (int i = 0; i < 16 * 255 * 2 + 77; i++) {
        big.push_back(alphabet[next() % (i % 3 == 0 ? 10 : 5)]);
    }
    for (size_t length : {size_t(1), size_t(15), size_t(16), size_t(17), size_t(31), size_t(32), size_t(33),
                          size_t(16 * 255 - 1), size_t(16 * 255), size_t(16 * 255 + 1), size_t(16 * 255 + 16),
                          big.size() - 3}) {
        for (size_t offset = 0; offset < 3; offset++) {
            const std::string text = big.substr(offset, length);
            const rgui::DocumentStats want = reference(text);
            CHECK_EQ(Document::ComputeStats(text).lines, want.lines);
            CHECK_EQ(Document::ComputeStats(text).words, want.words);
        }
    }
    CHECK_EQ(Document::ComputeStats(std::string(16 * 255 * 3, 'x')).words, size_t(1));
    CHECK_EQ(Document::ComputeStats(std::string(16 * 255 * 3, '\n')).lines, size_t(16 * 255 * 3 + 1));
    CHECK_EQ(Document::ComputeStats(std::string(16 * 255 * 3 + 5, ' ') + "x").words, size_t(1));
    Document doc;
    doc.New();
    CHECK_EQ(doc.displayName, std::string("untitled.md"));
    doc.text = "one two";
    CHECK_EQ(doc.Stats().words, size_t(2));
}

// ---------------------------------------------------------------------------------------------
// Arguments

RGUI_TEST("app.args") {
    using Mode = rgui::Args::Mode;
    rgui::Args args = rgui::ParseArgs({});
    CHECK(args.mode == Mode::Run);
    CHECK(args.file.empty());
    args = rgui::ParseArgs({"notes.md"});
    CHECK(args.mode == Mode::Run);
    CHECK_EQ(args.file, std::string("notes.md"));
    CHECK(rgui::ParseArgs({"--version"}).mode == Mode::Version);
    args = rgui::ParseArgs({"--snapshot", "out.png", "doc.md"});
    CHECK(args.mode == Mode::Snapshot);
    CHECK_EQ(args.snapshotPath, std::string("out.png"));
    CHECK_EQ(args.file, std::string("doc.md"));
    args = rgui::ParseArgs({"--snapshot", "out.png"});
    CHECK(args.mode == Mode::Snapshot);
    CHECK(args.file.empty());

    const std::vector<std::vector<std::string>> bad = {
        {"--help"}, {"-x"}, {"--version", "a.md"}, {"a.md", "--version"}, {"--snapshot"},
        {"--snapshot", "--version"}, {"a.md", "b.md"}, {"--snapshot", "o.png", "a.md", "b.md"},
        {"a.md", "--snapshot", "o.png"}, {""},
    };
    for (const auto& arguments : bad) CHECK(rgui::ParseArgs(arguments).mode == Mode::Usage);
    CHECK_EQ(std::string(rgui::Args::kUsage), std::string("Usage: rayomd-gui [--version | --snapshot <out.png>] [file]"));
    CHECK_EQ(rgui::Args::kUsageExitCode, 2);
}

// ---------------------------------------------------------------------------------------------
// The headless platform the app tests run on: its fake clock must order timers exactly.

RGUI_TEST("app.headless.timers") {
    rgui::test::HeadlessPlatform platform;
    std::string fired;
    platform.StartTimer(30, [&] { fired += "c"; });
    const uint64_t cancelled = platform.StartTimer(10, [&] { fired += "x"; });
    platform.StartTimer(20, [&] { fired += "a"; });
    platform.StartTimer(20, [&] {
        fired += "b";
        // Started at t = 20 for 0 ms: due at once, within the same Advance.
        platform.StartTimer(0, [&] { fired += "d" + std::to_string(platform.Now()); });
        platform.PostToUi([&] { fired += "p"; });
    });
    platform.CancelTimer(cancelled);
    platform.CancelTimer(cancelled);  // twice is harmless
    CHECK_EQ(platform.Pump(), 0);      // nothing is due at t = 0
    CHECK_EQ(platform.Advance(25), 4);
    CHECK_EQ(fired, std::string("abpd20"));
    CHECK_EQ(platform.Now(), int64_t(25));
    CHECK_EQ(platform.PendingTimers(), size_t(1));
    platform.Advance(5);
    CHECK_EQ(fired, std::string("abpd20c"));
    CHECK_EQ(platform.PendingTimers(), size_t(0));

    // A worker thread's post wakes PumpUntil.
    bool done = false;
    std::thread poster([&platform, &done] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        platform.PostToUi([&done] { done = true; });
    });
    CHECK(platform.PumpUntil([&] { return done; }, 5000));
    poster.join();
    CHECK(!platform.PumpUntil([] { return false; }, 10));

    // Scripted dialogs answer in order, then cancel.
    platform.ScriptDialog({rgui::FileDialogResult::Chosen, "/tmp/a.md"});
    std::vector<rgui::FileDialogResult> answers;
    platform.ShowFileDialog(rgui::FileDialog::OpenDocument, "/docs/x.md",
                            [&](rgui::FileDialogResult r) { answers.push_back(std::move(r)); });
    platform.ShowFileDialog(rgui::FileDialog::ExportPdf, "",
                            [&](rgui::FileDialogResult r) { answers.push_back(std::move(r)); });
    CHECK(answers.empty());  // callbacks run on the next pump, as on a real platform
    platform.Pump();
    CHECK_EQ(answers.size(), size_t(2));
    if (answers.size() == 2) {
        CHECK(answers[0].kind == rgui::FileDialogResult::Chosen);
        CHECK_EQ(answers[0].path, std::string("/tmp/a.md"));
        CHECK(answers[1].kind == rgui::FileDialogResult::Cancelled);
    }
    CHECK_EQ(platform.dialogs.size(), size_t(2));
    if (!platform.dialogs.empty()) CHECK_EQ(platform.dialogs[0].suggestedPath, std::string("/docs/x.md"));
}

// ---------------------------------------------------------------------------------------------
// Build worker

// A build function that records what it builds and, while closed, holds the build that comes in;
// a build cancelled meanwhile then ends as the engine's would.
struct Gate {
    std::mutex mutex;
    std::condition_variable changed;
    bool open = true;
    int waiting = 0;
    std::vector<std::string> built;

    rgui::BuildWorker::BuildFunction Function() {
        return [this](const std::string& md, const TinyPdf::PdfOptions& options, std::string& out) {
            {
                std::unique_lock<std::mutex> lock(mutex);
                built.push_back(md);
                waiting++;
                changed.notify_all();
                changed.wait(lock, [this] { return open; });
                waiting--;
            }
            if (options.cancel != nullptr && options.cancel->load()) {
                TinyPdf::BuildResult cancelled;
                cancelled.error = TinyPdf::BuildError::Cancelled;
                return cancelled;
            }
            return TinyPdf::BuildPdf(md, options, out);
        };
    }
    void Close() {
        std::lock_guard<std::mutex> lock(mutex);
        open = false;
    }
    void Open() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            open = true;
        }
        changed.notify_all();
    }
    void WaitForBuild() {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [this] { return waiting > 0; });
    }
};

RGUI_TEST("app.buildworker.order") {
    const fs::path dir = TempDir("order");
    rgui::test::HeadlessPlatform platform;
    Gate gate;
    std::vector<rgui::PreviewReady> previews;
    std::vector<rgui::ExportFinished> exports;
    {
        rgui::BuildWorker worker(
            platform, rgui::test::DocFonts(), [&](rgui::PreviewReady ready) { previews.push_back(std::move(ready)); },
            [&](rgui::ExportFinished finished) { exports.push_back(std::move(finished)); }, gate.Function());
        gate.Close();
        worker.RequestPreview("# p1\n", "", TinyPdf::PdfOptions(), 1);
        gate.WaitForBuild();
        // While p1 builds: newer previews replace each other, exports queue up before them, and
        // the first export cancels p1 (p4, newer, replaces it rather than p1 building again).
        worker.RequestPreview("# p2\n", "", TinyPdf::PdfOptions(), 2);
        worker.RequestPreview("# p3\n", "", TinyPdf::PdfOptions(), 3);
        worker.RequestExport("# e1\n", "", TinyPdf::PdfOptions(), Utf8(dir / "e1.pdf"), false);
        worker.RequestPreview("# p4\n", "", TinyPdf::PdfOptions(), 4);
        worker.RequestExport("# e2\n", "", TinyPdf::PdfOptions(), Utf8(dir / "e2.pdf"), true);
        gate.Open();
        CHECK(platform.PumpUntil([&] { return previews.size() == 1 && exports.size() == 2; }, 20000));
    }
    const std::vector<std::string> order = {"# p1\n", "# e1\n", "# e2\n"};
    CHECK_EQ(gate.built.size(), size_t(4));
    for (size_t i = 0; i < order.size() && i < gate.built.size(); i++) CHECK_EQ(gate.built[i], order[i]);
    if (gate.built.size() == 4) CHECK_EQ(gate.built[3], std::string("# p4\n"));

    CHECK_EQ(previews.size(), size_t(1));
    if (previews.size() == 1) {
        const rgui::PreviewReady& ready = previews[0];
        CHECK_EQ(ready.generation, 4);
        CHECK(ready.error.empty());
        CHECK(ready.pdf != nullptr);
        if (ready.pdf) CHECK_EQ(static_cast<uint32_t>(ready.pdf->PageCount()), ready.pages);
        CHECK(ready.pages >= 1);
    }
    CHECK_EQ(exports.size(), size_t(2));
    if (exports.size() == 2) {
        CHECK_EQ(exports[0].path, Utf8(dir / "e1.pdf"));
        CHECK_EQ(exports[1].path, Utf8(dir / "e2.pdf"));
        for (const rgui::ExportFinished& finished : exports) {
            CHECK(finished.ok);
            CHECK_EQ(finished.pages, 1u);
            CHECK(StartsWith(ReadFile(fs::u8path(finished.path)), "%PDF-"));
            CHECK(!fs::exists(fs::u8path(finished.path + ".tmp")));
        }
        CHECK(StartsWith(exports[0].message, "Exported e1.pdf (1 page, "));
    }
    // Only the export that asked for it is opened.
    CHECK_EQ(platform.openedExternally.size(), size_t(1));
    if (platform.openedExternally.size() == 1) CHECK_EQ(platform.openedExternally[0], Utf8(dir / "e2.pdf"));
}

// An EPUB export is the engine's BuildEpub, never the BuildFunction given, and counts chapters.
RGUI_TEST("app.buildworker.export_epub") {
    const fs::path dir = TempDir("export_epub");
    rgui::test::HeadlessPlatform platform;
    std::vector<rgui::ExportFinished> exports;
    {
        rgui::BuildWorker worker(
            platform, rgui::test::DocFonts(), [](rgui::PreviewReady) {},
            [&](rgui::ExportFinished finished) { exports.push_back(std::move(finished)); },
            [](const std::string&, const TinyPdf::PdfOptions&, std::string& out) {
                out = "not an EPUB";  // what a PDF export would write
                return TinyPdf::BuildResult();
            });
        worker.RequestExport("# One\n\nText.\n\n\\pagebreak\n\n# Two\n", "", TinyPdf::PdfOptions(),
                             Utf8(dir / "book.epub"), false, {}, 0, rgui::ExportFormat::Epub);
        CHECK(platform.PumpUntil([&] { return exports.size() == 1; }, 20000));
    }
    CHECK_EQ(exports.size(), size_t(1));
    if (exports.size() == 1) {
        CHECK(exports[0].ok);
        CHECK_EQ(exports[0].pages, 2u);
        CHECK(StartsWith(exports[0].message, "Exported book.epub (2 chapters, "));
        const std::string bytes = ReadFile(dir / "book.epub");
        // A ZIP whose first entry is the mimetype, stored (the EPUB container's rule).
        CHECK(StartsWith(bytes, std::string("PK\x03\x04", 4)));
        CHECK(bytes.size() > 58 && bytes.compare(30, 28, "mimetypeapplication/epub+zip") == 0);
    }
}

// A DOCX export is the engine's BuildDocx, never the BuildFunction given; Word decides its pages,
// so the message counts none.
RGUI_TEST("app.buildworker.export_docx") {
    const fs::path dir = TempDir("export_docx");
    rgui::test::HeadlessPlatform platform;
    std::vector<rgui::ExportFinished> exports;
    {
        rgui::BuildWorker worker(
            platform, rgui::test::DocFonts(), [](rgui::PreviewReady) {},
            [&](rgui::ExportFinished finished) { exports.push_back(std::move(finished)); },
            [](const std::string&, const TinyPdf::PdfOptions&, std::string& out) {
                out = "not a DOCX";  // what a PDF export would write
                return TinyPdf::BuildResult();
            });
        worker.RequestExport("# One\n\nText and $x^2$.\n", "", TinyPdf::PdfOptions(), Utf8(dir / "note.docx"), false,
                             {}, 0, rgui::ExportFormat::Docx);
        CHECK(platform.PumpUntil([&] { return exports.size() == 1; }, 20000));
    }
    CHECK_EQ(exports.size(), size_t(1));
    if (exports.size() == 1) {
        CHECK(exports[0].ok);
        CHECK_EQ(exports[0].pages, 0u);
        CHECK(StartsWith(exports[0].message, "Exported note.docx ("));
        CHECK(exports[0].message.find("page") == std::string::npos);
        const std::string bytes = ReadFile(dir / "note.docx");
        // A ZIP whose first entry is [Content_Types].xml, as Word writes it.
        CHECK(StartsWith(bytes, std::string("PK\x03\x04", 4)));
        CHECK(bytes.size() > 49 && bytes.compare(30, 19, "[Content_Types].xml") == 0);
        CHECK(bytes.find("word/document.xml") != std::string::npos);
    }
}

RGUI_TEST("app.buildworker.errors") {
    const fs::path dir = TempDir("errors");
    struct Case {
        TinyPdf::BuildError error;
        const char* text;
    };
    const Case cases[] = {
        {TinyPdf::BuildError::SourceTooLarge, "the document is larger than the embedded-source limit (10 MiB)"},
        {TinyPdf::BuildError::InvalidSourceUtf8, "the document is not valid UTF-8"},
        {TinyPdf::BuildError::ReversiblePdfTooLarge, "the PDF would pass the reversible-profile limit (256 MiB)"},
        {TinyPdf::BuildError::ThemeFontUnavailable, "the PDF theme's font cannot be read"},
        {TinyPdf::BuildError::PdfaFontUnavailable, "PDF/A and PDF/UA need a TrueType or OpenType font; none was found"},
        {TinyPdf::BuildError::FontUnavailable, "no font is available"},
        {TinyPdf::BuildError::OutputTooLarge, "the EPUB would pass 1 GiB"},
    };
    rgui::test::HeadlessPlatform platform;
    TinyPdf::BuildError next = TinyPdf::BuildError::None;
    std::vector<rgui::PreviewReady> previews;
    std::vector<rgui::ExportFinished> exports;
    rgui::BuildWorker worker(
        platform, rgui::test::DocFonts(), [&](rgui::PreviewReady ready) { previews.push_back(std::move(ready)); },
        [&](rgui::ExportFinished finished) { exports.push_back(std::move(finished)); },
        [&next](const std::string&, const TinyPdf::PdfOptions&, std::string& out) {
            TinyPdf::BuildResult result;
            result.error = next;
            out = "not a PDF";
            return result;
        });
    int generation = 0;
    for (const Case& c : cases) {
        CHECK_EQ(std::string(rgui::BuildErrorText(c.error)), std::string(c.text));
        next = c.error;  // read by the worker only after the request below
        previews.clear();
        exports.clear();
        worker.RequestPreview("x", "", TinyPdf::PdfOptions(), ++generation);
        CHECK(platform.PumpUntil([&] { return !previews.empty(); }, 10000));
        worker.RequestExport("x", "", TinyPdf::PdfOptions(), Utf8(dir / "out.pdf"), true);
        CHECK(platform.PumpUntil([&] { return !exports.empty(); }, 10000));
        if (previews.empty() || exports.empty()) break;
        CHECK(previews[0].buildError == c.error);
        CHECK_EQ(previews[0].error, std::string(c.text));
        CHECK(previews[0].pdf == nullptr);
        CHECK_EQ(exports[0].ok, false);
        CHECK_EQ(exports[0].message, "Export failed: " + std::string(c.text));
        CHECK(!fs::exists(dir / "out.pdf"));
        CHECK(!fs::exists(dir / "out.pdf.tmp"));
    }
    CHECK(platform.openedExternally.empty());

    // Bytes the preview reader cannot read.
    next = TinyPdf::BuildError::None;
    previews.clear();
    worker.RequestPreview("x", "", TinyPdf::PdfOptions(), ++generation);
    CHECK(platform.PumpUntil([&] { return !previews.empty(); }, 10000));
    if (!previews.empty()) {
        CHECK(previews[0].pdf == nullptr);
        CHECK(StartsWith(previews[0].error, "the preview PDF cannot be read ("));
    }
}

RGUI_TEST("app.buildworker.engine_errors") {
    const fs::path dir = TempDir("engine-errors");
    rgui::test::HeadlessPlatform platform;
    std::vector<rgui::ExportFinished> exports;
    rgui::BuildWorker worker(platform, rgui::test::DocFonts(), nullptr,
                             [&](rgui::ExportFinished finished) { exports.push_back(std::move(finished)); });

    // The real engine: an embedded source must be UTF-8; a theme font must exist; the output
    // must be writable.
    TinyPdf::PdfOptions options;
    options.embedSource = true;
    worker.RequestExport("bad \xff byte", "", options, Utf8(dir / "a.pdf"), false);
    TinyPdf::PdfOptions themed;
    themed.theme.fontPath = Utf8(dir / "missing.ttf");
    worker.RequestExport("# Themed\n", "", themed, Utf8(dir / "b.pdf"), false);
    worker.RequestExport("# Nowhere\n", "", TinyPdf::PdfOptions(), Utf8(dir / "no-dir" / "c.pdf"), true);
    CHECK(platform.PumpUntil([&] { return exports.size() == 3; }, 20000));
    if (exports.size() == 3) {
        CHECK_EQ(exports[0].message, std::string("Export failed: the document is not valid UTF-8"));
        CHECK_EQ(exports[1].message, std::string("Export failed: the PDF theme's font cannot be read"));
        CHECK_EQ(exports[2].message, "Export failed: cannot write " + Utf8(dir / "no-dir" / "c.pdf"));
        for (const auto& finished : exports) CHECK(!finished.ok);
    }
    CHECK(platform.openedExternally.empty());
    CHECK(!fs::exists(dir / "no-dir"));
}

RGUI_TEST("app.buildworker.shutdown") {
    rgui::test::HeadlessPlatform platform;
    Gate gate;
    int callbacks = 0;
    std::thread opener;
    {
        rgui::BuildWorker worker(
            platform, rgui::test::DocFonts(), [&](rgui::PreviewReady) { callbacks++; }, [&](rgui::ExportFinished) { callbacks++; },
            gate.Function());
        gate.Close();
        worker.RequestPreview("# p1\n", "", TinyPdf::PdfOptions(), 1);
        gate.WaitForBuild();
        worker.RequestPreview("# p2\n", "", TinyPdf::PdfOptions(), 2);
        worker.RequestExport("# e1\n", "", TinyPdf::PdfOptions(), Utf8(TempDir("shutdown") / "e.pdf"), true);
        // The destructor drops the pending requests and waits for the running build, which
        // the gate lets finish only while the destructor waits.
        opener = std::thread([&gate] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            gate.Open();
        });
    }
    opener.join();
    // p1's result may have been posted before the worker went away: it is never delivered.
    platform.Pump();
    CHECK_EQ(callbacks, 0);
    CHECK_EQ(gate.built.size(), size_t(1));
    CHECK(platform.openedExternally.empty());
}

RGUI_TEST("app.buildworker.cancel") {
    const fs::path dir = TempDir("cancel");
    rgui::test::HeadlessPlatform platform;
    rgui::test::CancellableBuild engine;
    std::vector<rgui::PreviewReady> previews;
    std::vector<rgui::ExportFinished> exports;
    std::string order;
    auto worker = std::make_unique<rgui::BuildWorker>(
        platform, rgui::test::DocFonts(),
        [&](rgui::PreviewReady ready) {
            order += "p" + std::to_string(ready.generation);
            previews.push_back(std::move(ready));
        },
        [&](rgui::ExportFinished finished) {
            order += "e";
            exports.push_back(std::move(finished));
        },
        engine.Function());

    // The preview being built stops; one still waiting is dropped; both are answered.
    engine.shots = 1;
    worker->RequestPreview("# p1\n", "", TinyPdf::PdfOptions(), 1);
    CHECK(engine.WaitBlocked());
    worker->CancelPreview();
    CHECK(platform.PumpUntil([&] { return previews.size() == 1; }, 10000));
    engine.hold = true;
    worker->RequestExport("# e1\n", "", TinyPdf::PdfOptions(), Utf8(dir / "e1.pdf"), false);
    worker->RequestPreview("# p2\n", "", TinyPdf::PdfOptions(), 2);
    worker->CancelPreview();
    CHECK(platform.PumpUntil([&] { return previews.size() == 2; }, 10000));
    engine.hold = false;
    CHECK(platform.PumpUntil([&] { return exports.size() == 1; }, 10000));
    if (previews.size() != 2 || exports.size() != 1) return;
    for (const rgui::PreviewReady& ready : previews) {
        CHECK(ready.buildError == TinyPdf::BuildError::Cancelled);
        CHECK(ready.pdf == nullptr);
        CHECK(ready.error.empty());
    }
    CHECK(exports[0].ok);   // CancelPreview leaves exports alone

    // An export stops the preview being built, which is built again after it.
    engine.shots = 1;
    worker->RequestPreview("# p3\n", "", TinyPdf::PdfOptions(), 3);
    CHECK(engine.WaitBlocked());
    worker->RequestExport("# e2\n", "", TinyPdf::PdfOptions(), Utf8(dir / "e2.pdf"), false);
    CHECK(platform.PumpUntil([&] { return previews.size() == 3 && exports.size() == 2; }, 20000));
    CHECK_EQ(order, std::string("p1p2eep3"));
    if (previews.size() == 3) {
        CHECK(previews[2].buildError == TinyPdf::BuildError::None);
        CHECK(previews[2].pdf != nullptr);
        CHECK_EQ(previews[2].stats.words, size_t(2));
    }

    // Quitting: a build that ends only when cancelled does not hold the destructor up.
    engine.shots = 1;
    worker->RequestPreview("# p4\n", "", TinyPdf::PdfOptions(), 4);
    CHECK(engine.WaitBlocked());
    const auto start = std::chrono::steady_clock::now();
    worker.reset();
    const double quitMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    CHECK(quitMs < 1000);
    platform.Pump();
    CHECK_EQ(previews.size(), size_t(3));
    CHECK_EQ(engine.cancelled.load(), 3);   // p1, p3 (built again) and p4; p2 never started
}

// The worker reads the PDF theme file, again only when its size or time changed.
RGUI_TEST("app.buildworker.theme") {
    const fs::path dir = TempDir("worker-theme");
    rgui::test::HeadlessPlatform platform;
    std::vector<int32_t> headings;   // options.theme.headingColor per build (worker thread)
    std::mutex mutex;
    std::vector<rgui::PreviewReady> previews;
    std::vector<rgui::ExportFinished> exports;
    rgui::BuildWorker worker(
        platform, rgui::test::DocFonts(), [&](rgui::PreviewReady ready) { previews.push_back(std::move(ready)); },
        [&](rgui::ExportFinished finished) { exports.push_back(std::move(finished)); },
        [&](const std::string& md, const TinyPdf::PdfOptions& options, std::string& out) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                headings.push_back(options.theme.headingColor);
            }
            return TinyPdf::BuildPdf(md, options, out);
        });
    const fs::path theme = dir / "a.theme";
    const std::string themeFile = Utf8(theme);
    auto preview = [&](int generation, const std::string& file) {
        previews.clear();
        worker.RequestPreview("# T\n", "", TinyPdf::PdfOptions(), generation, file);
        CHECK(platform.PumpUntil([&] { return !previews.empty(); }, 10000));
        std::lock_guard<std::mutex> lock(mutex);
        return headings.empty() ? 0 : headings.back();
    };

    CHECK(RayoMd::File::WriteAll(theme, "heading-color = #112233\n"));
    CHECK_EQ(preview(1, themeFile), 0x112233);
    if (previews.empty()) return;
    CHECK_EQ(previews[0].themeFile, themeFile);
    CHECK(previews[0].themeError.empty());

    // Changed (same size, a later time): read again.
    const fs::file_time_type first = fs::last_write_time(theme);
    CHECK(RayoMd::File::WriteAll(theme, "heading-color = #445566\n"));
    fs::last_write_time(theme, first + std::chrono::seconds(2));
    CHECK_EQ(preview(2, themeFile), 0x445566);
    // Same size and time: not read again.
    CHECK(RayoMd::File::WriteAll(theme, "heading-color = #778899\n"));
    fs::last_write_time(theme, first + std::chrono::seconds(2));
    CHECK_EQ(preview(3, themeFile), 0x445566);

    // A bad file: the default theme, and the error.
    CHECK(RayoMd::File::WriteAll(theme, "wobble = 3\n"));
    CHECK_EQ(preview(4, themeFile), TinyPdf::PdfTheme::kStyleColor);
    if (!previews.empty()) CHECK(previews[0].themeError.find("wobble") != std::string::npos);
    const std::string missing = Utf8(dir / "missing.theme");
    CHECK_EQ(preview(5, missing), TinyPdf::PdfTheme::kStyleColor);
    if (!previews.empty()) CHECK_EQ(previews[0].themeError, "cannot read " + missing);

    // Exports too.
    CHECK(RayoMd::File::WriteAll(theme, "heading-color = #0a0b0c\n"));
    worker.RequestExport("# T\n", "", TinyPdf::PdfOptions(), Utf8(dir / "t.pdf"), false, missing);
    CHECK(platform.PumpUntil([&] { return !exports.empty(); }, 10000));
    if (!exports.empty()) {
        CHECK(exports[0].ok);
        CHECK_EQ(exports[0].themeFile, missing);
        CHECK_EQ(exports[0].themeError, "cannot read " + missing);
    }

    // Without a theme file, the options' theme is used as given.
    TinyPdf::PdfOptions given;
    given.theme.headingColor = 0x010203;
    previews.clear();
    worker.RequestPreview("# T\n", "", given, 6);
    CHECK(platform.PumpUntil([&] { return !previews.empty(); }, 10000));
    std::lock_guard<std::mutex> lock(mutex);
    if (!headings.empty()) CHECK_EQ(headings.back(), 0x010203);
}

// ---------------------------------------------------------------------------------------------
// Export through the worker, as the app does: these bytes must equal the CLI's
// (`rayomd --export tester.md --no-image-cache`, with the same RAYOMD_FONT).

RGUI_TEST("app.export_bytes") {
    rgui::test::HeadlessPlatform platform;
    Document doc;
    std::string status;
    const std::string tester = Utf8(fs::u8path(rgui::test::SourceDir()) / "external" / "rayomd" / "tester.md");
    CHECK(doc.Open(tester, status));
    ExportSettings settings;
    settings.imageCacheDirectory = Utf8(platform.ImageCacheDir());
    settings.ReloadTheme();
    const std::string output = Utf8(fs::u8path(rgui::test::BuildDir()) / "gui.pdf");

    std::vector<rgui::ExportFinished> exports;
    rgui::BuildWorker worker(platform, rgui::test::DocFonts(), nullptr,
                             [&](rgui::ExportFinished finished) { exports.push_back(std::move(finished)); });
    worker.RequestExport(doc.text, doc.filePath, settings.ToPdfOptions(doc.filePath, false), output,
                         settings.openAfterExport);
    CHECK(platform.PumpUntil([&] { return !exports.empty(); }, 60000));
    if (exports.empty()) return;
    CHECK(exports[0].ok);
    CHECK(StartsWith(exports[0].message, "Exported gui.pdf ("));
    CHECK(exports[0].pages > 1);
    CHECK(StartsWith(ReadFile(fs::u8path(output)), "%PDF-"));
    CHECK_EQ(platform.openedExternally.size(), size_t(1));
    std::printf("  %s\n", exports[0].message.c_str());
}

// ---------------------------------------------------------------------------------------------
// Notes: linked notes in an export, the names `[[` completes, embedded notes that change on disk.

bool WriteNote(const fs::path& path, const std::string& text) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    return RayoMd::File::WriteAll(path, text);
}

// Rewrites a note so its stamp surely changes: other bytes, a later time.
void TouchNote(const fs::path& path, const std::string& text, int seconds) {
    const fs::file_time_type before = fs::last_write_time(path);
    CHECK(RayoMd::File::WriteAll(path, text));
    fs::last_write_time(path, before + std::chrono::seconds(seconds));
}

RGUI_TEST("app.notes.linked_export") {
    const fs::path dir = TempDir("linked-notes");
    const fs::path a = dir / "a.md";
    const std::string aText = "# Alpha\n\nSee [[b]].\n";
    CHECK(WriteNote(a, aText));
    CHECK(WriteNote(dir / "notes" / "b.md", "# Beta\n\nBack to [[a]], on to [c](../c.md).\n"));
    CHECK(WriteNote(dir / "c.md", "# Gamma\n\nThe end.\n"));
    rgui::test::HeadlessPlatform platform;
    std::vector<rgui::ExportFinished> exports;
    rgui::BuildWorker worker(platform, rgui::test::DocFonts(), nullptr,
                             [&](rgui::ExportFinished finished) { exports.push_back(std::move(finished)); });
    ExportSettings settings;
    settings.dialect = ExportSettings::kObsidian;
    settings.backlinks = true;
    auto exportWith = [&](int depth, const std::string& source, const char* name) {
        settings.linkedNotes = depth;
        exports.clear();
        worker.RequestExport(aText, source, settings.ToPdfOptions(source, false), Utf8(dir / name), false, {},
                             settings.LinkDepth());
        CHECK(platform.PumpUntil([&] { return !exports.empty(); }, 30000));
        return exports.empty() ? rgui::ExportFinished() : exports[0];
    };

    // One link deep: a and b (found by name in a subfolder), each from a new page.
    rgui::ExportFinished one = exportWith(ExportSettings::kLinked1, Utf8(a), "one.pdf");
    CHECK(one.ok);
    CHECK_EQ(one.linkedNotes, size_t(1));
    CHECK_EQ(one.leftOut, size_t(0));
    CHECK(one.pages >= 2);
    CHECK(one.message.find(") with 1 linked note") != std::string::npos);
    const auto pdf = rgui::pdf::PdfFile::Parse(ReadFile(dir / "one.pdf"), nullptr);
    CHECK(pdf != nullptr);
    if (pdf) CHECK_EQ(static_cast<uint32_t>(pdf->PageCount()), one.pages);

    // Two deep: c too, once, though both a and b lead to it or back.
    rgui::ExportFinished two = exportWith(ExportSettings::kLinked2, Utf8(a), "two.pdf");
    CHECK(two.ok);
    CHECK_EQ(two.linkedNotes, size_t(2));
    CHECK(two.pages > one.pages);
    CHECK(two.message.find(") with 2 linked notes") != std::string::npos);

    // Off: the note alone, as BuildPdf makes it.
    rgui::ExportFinished alone = exportWith(ExportSettings::kLinkedOff, Utf8(a), "alone.pdf");
    CHECK(alone.ok);
    CHECK_EQ(alone.linkedNotes, size_t(0));
    CHECK_EQ(alone.pages, 1u);
    CHECK(alone.message.find("linked") == std::string::npos);

    // An unsaved note has no links to follow.
    rgui::ExportFinished unsaved = exportWith(ExportSettings::kLinked1, "", "unsaved.pdf");
    CHECK(unsaved.ok);
    CHECK(unsaved.message.find("; save the document to add its linked notes") != std::string::npos);

    // A note that cannot be read.
    rgui::ExportFinished missing = exportWith(ExportSettings::kLinked1, Utf8(dir / "gone.md"), "gone.pdf");
    CHECK(!missing.ok);
    CHECK(StartsWith(missing.message, "Export failed: could not read"));
}

RGUI_TEST("app.notes.names") {
    const fs::path dir = TempDir("note-names");
    CHECK(WriteNote(dir / "Alpha.md", "a"));
    CHECK(WriteNote(dir / "beta.MD", "b"));
    CHECK(WriteNote(dir / "sub" / "Gamma note.md", "c"));
    CHECK(WriteNote(dir / "sub" / "alpha.md", "a again"));
    CHECK(WriteNote(dir / ".obsidian" / "hidden.md", "no"));
    CHECK(WriteNote(dir / ".secret.md", "no"));
    CHECK(WriteNote(dir / "notes.txt", "no"));
    CHECK(WriteNote(dir / "bad#name.md", "no"));
    CHECK(WriteNote(dir / "x.markdown", "no"));
    // kMaxNoteDepth folders down is listed, one more is not.
    fs::path deep = dir;
    for (int i = 0; i < rgui::kMaxNoteDepth; i++) deep /= "d";
    CHECK(WriteNote(deep / "Deepest.md", "yes"));
    CHECK(WriteNote(deep / "d" / "Too deep.md", "no"));
    const std::vector<std::string> names = rgui::ListNoteNames(dir);
    const std::vector<std::string> expected = {"Alpha", "alpha", "beta", "Deepest", "Gamma note"};
    CHECK_EQ(names.size(), expected.size());
    for (size_t i = 0; i < names.size() && i < expected.size(); i++) CHECK_EQ(names[i], expected[i]);
    CHECK(rgui::ListNoteNames(dir / "missing").empty());

    // Bounded: at most the names asked for (kMaxNoteNames in the app; 50 here, as 5,000 files are
    // slow to make on Windows).
    constexpr size_t kNames = 50;
    const fs::path many = TempDir("note-names-many");
    for (size_t i = 0; i < kNames + 20; i++) {
        CHECK(RayoMd::File::WriteAll(many / ("n" + std::to_string(i) + ".md"), ""));
    }
    CHECK_EQ(rgui::ListNoteNames(many, kNames).size(), kNames);
}

// The notes a preview embeds are stamped; a change on disk, also of a nested embed, asks for a
// new preview: on CheckFiles, on gaining the focus, and every kFileCheckMs while focused.
RGUI_TEST("app.notes.embed_staleness") {
    const fs::path dir = TempDir("embed-staleness");
    const fs::path note = dir / "note.md";
    const fs::path inner = dir / "parts" / "inner.md";
    CHECK(WriteNote(note, "Note text.\n\n![[inner]]\n"));
    CHECK(WriteNote(inner, "Inner text.\n"));
    const std::string text = "# Doc\n\n![[note]]\n\n```\n![[not a note.png]]\n```\n";
    const std::string source = Utf8(dir / "doc.md");
    rgui::test::HeadlessPlatform platform;
    std::vector<rgui::PreviewReady> previews;
    int changed = 0;
    rgui::BuildWorker worker(platform, rgui::test::DocFonts(), [&](rgui::PreviewReady ready) { previews.push_back(std::move(ready)); }, nullptr);
    worker.SetOnFilesChanged([&changed] { changed++; });
    worker.SetFocused(false);
    ExportSettings settings;
    settings.dialect = ExportSettings::kObsidian;
    int generation = 0;
    auto preview = [&](const ExportSettings& with) {
        previews.clear();
        worker.RequestPreview(text, source, with.ToPdfOptions(source, true), ++generation);
        CHECK(platform.PumpUntil([&] { return !previews.empty(); }, 20000));
        if (!previews.empty()) CHECK(previews[0].pdf != nullptr);
    };

    preview(settings);
    worker.CheckFiles();
    CHECK(!platform.PumpUntil([&] { return changed > 0; }, 300));
    // The embedded note changes: one request, until the next preview.
    TouchNote(note, "Note text, edited.\n\n![[inner]]\n", 2);
    worker.CheckFiles();
    CHECK(platform.PumpUntil([&] { return changed == 1; }, 5000));
    worker.CheckFiles();
    CHECK(!platform.PumpUntil([&] { return changed > 1; }, 300));

    // Built again: the new stamps hold. The nested note changes; gaining the focus checks.
    preview(settings);
    worker.CheckFiles();
    CHECK(!platform.PumpUntil([&] { return changed > 1; }, 300));
    TouchNote(inner, "Inner text, edited.\n", 2);
    worker.SetFocused(true);
    CHECK(platform.PumpUntil([&] { return changed == 2; }, 5000));

    // While focused, the worker looks by itself.
    preview(settings);
    TouchNote(inner, "Inner text, edited again.\n", 4);
    CHECK(platform.PumpUntil([&] { return changed == 3; }, rgui::BuildWorker::kFileCheckMs * 3));

    // Embeds as links, or GitHub's dialect: nothing is watched.
    ExportSettings links = settings;
    links.embeds = ExportSettings::kEmbedLink;
    preview(links);
    TouchNote(note, "Note text, edited twice.\n", 6);
    worker.CheckFiles();
    CHECK(!platform.PumpUntil([&] { return changed > 3; }, 300));
    ExportSettings github;
    preview(github);
    TouchNote(note, "Note text, edited thrice.\n", 8);
    worker.CheckFiles();
    CHECK(!platform.PumpUntil([&] { return changed > 3; }, 300));
}

// The watch alone: what it finds and how it stays bounded.
RGUI_TEST("app.notes.embed_watch") {
    const fs::path dir = TempDir("embed-watch");
    CHECK(WriteNote(dir / "a.md", "![[b]]\n![[a]]\n"));   // b, and a cycle back
    CHECK(WriteNote(dir / "sub" / "b.md", "![[c#Part]]\n"));
    CHECK(WriteNote(dir / "c.md", "# Part\n"));
    TinyPdf::PdfOptions options;
    options.dialect = TinyPdf::MarkdownDialect::Obsidian;
    options.sourcePath = Utf8(dir / "doc.md");
    rgui::ShownFiles watch;
    watch.Update("![[a|alias]]\n ![[indented]]\ntext ![[inline]]\n![[img.png]]\n![[missing]]\n", options);
    CHECK_EQ(watch.Count(), size_t(4));   // a, b, c and the picture, which is not there
    CHECK(!watch.Changed());
    // What a preview build of a large note with embeds pays once they are known: a scan of its
    // `![[` lines and a stat a note.
    std::string large;
    for (int i = 0; i < 40000; i++) large += "Some words of a paragraph, written to fill a page of notes.\n\n";
    large += "![[a]]\n";
    watch.Update(large, options);
    CHECK_EQ(watch.Count(), size_t(3));
    const auto start = std::chrono::steady_clock::now();
    constexpr int kRounds = 50;
    for (int i = 0; i < kRounds; i++) watch.Update(large, options);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("app.notes.embed_watch: %zu bytes, 3 notes: %.3f ms an update\n", large.size(), ms / kRounds);
    // Many embed lines: kMaxWatched notes at most.
    std::string many;
    for (size_t i = 0; i < rgui::ShownFiles::kMaxFiles + 10; i++) {
        const std::string name = "n" + std::to_string(i);
        CHECK(RayoMd::File::WriteAll(dir / (name + ".md"), "x"));
        many += "![[" + name + "]]\n";
    }
    watch.Update(many, options);
    CHECK_EQ(watch.Count(), rgui::ShownFiles::kMaxFiles);
    // No source path: nothing.
    options.sourcePath.clear();
    watch.Update(many, options);
    CHECK(watch.Empty());
}

// The open document's file: every stamp that differs from the last seen is told once, focused or
// not, within kDocumentCheckMs: a rewrite, a replace by rename (same size and time, another
// inode), a delete, a directory in its place, the file back; focus-in looks at once; the newest
// WatchDocument's generation comes with it; an empty path stops the watch.
RGUI_TEST("app.buildworker.document_watch") {
    using Kind = rgui::DocumentChange::Kind;
    const fs::path dir = TempDir("document-watch");
    const fs::path doc = dir / "doc.md";
    CHECK(WriteNote(doc, "# Doc\n"));
    rgui::test::HeadlessPlatform platform;
    std::vector<rgui::DocumentChange> changes;
    rgui::BuildWorker worker(platform, rgui::test::DocFonts(), nullptr, nullptr);
    worker.SetOnDocumentChanged([&changes](rgui::DocumentChange change) { changes.push_back(change); });
    worker.SetFocused(false);
    constexpr int kPeriod = rgui::BuildWorker::kDocumentCheckMs;
    // The next change told, within `timeoutMs`.
    auto expect = [&](Kind kind, uint64_t generation, int timeoutMs = rgui::BuildWorker::kDocumentCheckMs * 3) {
        CHECK(platform.PumpUntil([&] { return !changes.empty(); }, timeoutMs));
        if (changes.empty()) return;
        CHECK(changes[0].kind == kind);
        CHECK_EQ(changes[0].generation, generation);
        changes.erase(changes.begin());
    };
    // Nothing told for a while: a period and more, so at least one look came after the last change.
    auto quiet = [&] { return !platform.PumpUntil([&] { return !changes.empty(); }, kPeriod + 300); };

    worker.WatchDocument(Utf8(doc), RayoMd::File::StampOf(doc), 1);
    CHECK(quiet());
    // Rewritten in place, the window unfocused: told once.
    CHECK(RayoMd::File::WriteAll(doc, "# Doc\n\nAn agent's paragraph.\n"));
    expect(Kind::Changed, 1);
    CHECK(quiet());

    // Replaced the way agents and editors save: a temporary file renamed over it, of the same size
    // and modification time; the identity tells. Windows' stamp has no file identity, and
    // last_write_time sets whole seconds there (MinGW's _wutime): the replacement differs in its
    // write time, which tells.
    const RayoMd::File::Stamp before = RayoMd::File::StampOf(doc);
    const fs::path temp = dir / ".doc.md.tmp";
    CHECK(RayoMd::File::WriteAll(temp, "# Doc\n\nAn agent's sentence.\n\n"));
    fs::last_write_time(temp, fs::last_write_time(doc));
    fs::rename(temp, doc);
    const RayoMd::File::Stamp after = RayoMd::File::StampOf(doc);
    CHECK_EQ(after.size, before.size);
#ifndef _WIN32
    CHECK_EQ(after.modified, before.modified);
#endif
    expect(Kind::Changed, 1);

    // A newer watch: its generation. Deleted: told once; a directory in its place; the file back.
    worker.WatchDocument(Utf8(doc), RayoMd::File::StampOf(doc), 2);
    fs::remove(doc);
    expect(Kind::Gone, 2);
    CHECK(quiet());
    fs::create_directory(doc);
    expect(Kind::NotRegular, 2);
    fs::remove(doc);
    expect(Kind::Gone, 2);
    CHECK(WriteNote(doc, "# Back\n"));
    expect(Kind::Changed, 2);

    // Gaining the focus looks at once, before the period.
    worker.WatchDocument(Utf8(doc), RayoMd::File::StampOf(doc), 3);
    CHECK(RayoMd::File::WriteAll(doc, "# Back again\n"));
    worker.SetFocused(true);
    expect(Kind::Changed, 3, kPeriod / 2);

    // No path: no watch.
    worker.WatchDocument({}, {}, 4);
    CHECK(RayoMd::File::WriteAll(doc, "# Unwatched\n"));
    CHECK(quiet());

    // What a periodic check costs: one stat.
    const RayoMd::File::Path native = RayoMd::File::PathFromUtf8(Utf8(doc));
    constexpr int kRounds = 10000;
    uint64_t sizes = 0;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < kRounds; i++) sizes += RayoMd::File::StampOf(native).size;
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
    CHECK(sizes > 0);
    std::printf("app.buildworker.document_watch: %.2f us a check\n", us / kRounds);
}

} // namespace
