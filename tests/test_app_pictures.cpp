// SPDX-License-Identifier: Apache-2.0
// The pictures and PDF files of a document in the app: dropped and picked ones, those that change on disk, photos their
// cameras did not turn, and what the status line says of those that are not shown as asked.
#include "app_harness.h"
#include "doc_testing.h"
#include "runner.h"

#include "app/flowbuild.h"
#include "app/pdfpictures.h"
#include "app/shownfiles.h"
#include "doc/pictures.h"
#include "gfx/png_write.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using Harness = rgui::test::AppHarness;
using rgui::Key;
using rgui::PdfPictureFault;
using rgui::ShownFiles;
using rgui::StatusKind;
using Rule = TinyPdf::Internal::PdfPageRule;

fs::path TempDir(const char* name) { return rgui::test::FreshDir("test-app-pictures", name); }

std::string ReadFile(const fs::path& path) {
    std::string content;
    return RayoMd::File::ReadAll(path, 1u << 30, content) ? content : "<unreadable>";
}

void Put(const fs::path& path, const std::string& bytes) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    CHECK(RayoMd::File::WriteAll(path, bytes));
}

void PutPicture(const fs::path& path, uint32_t color) {
    std::vector<uint32_t> pixels(40 * 20, color);
    fs::create_directories(path.parent_path());
    CHECK(rgui::gfx::WritePng(path, {pixels.data(), 40, 20, 40}));
}

// A PDF of `pages` pages.
std::string PdfOf(int pages, const TinyPdf::PdfOptions& options = {}) {
    std::string markdown = "Page 1\n", pdf;
    for (int page = 2; page <= pages; page++) markdown += "\n\\pagebreak\n\nPage " + std::to_string(page) + "\n";
    CHECK(TinyPdf::BuildPdf(markdown, options, pdf).Ok());
    return pdf;
}

// A PDF of one page, with `trailer` in its trailer and `text` in a comment.
std::string PdfWith(const std::string& trailer, const std::string& text = {}) {
    return "%PDF-1.7\n1 0 obj\n<</Type/Catalog/Pages 2 0 R>>\nendobj\n2 0 obj\n<</Type/Pages/Count 1/Kids[3 0 R]>>\nendobj\n"
           "3 0 obj\n<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]>>\nendobj\n"
           "4 0 obj\n<</Filter/Standard/V 1/R 2/P -4/O()/U()>>\nendobj\n%" + text + "\ntrailer\n<</Root 1 0 R" + trailer + ">>\n%%EOF\n";
}
const char kEncrypted[] = "/Encrypt 4 0 R/ID[<00><00>]";

std::string Photo() { return ReadFile(fs::path(rgui::test::SourceDir()) / "tests" / "data" / "jpeg" / "444.jpg"); }

bool Contains(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

double MsSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// Back in the window, the files are looked at (every kFileCheckMs besides: app.notes.embed_staleness). Whether a preview was
// asked for.
bool FocusAsksForPreview(Harness& h) {
    const int built = h.Window().RequestedGeneration();
    for (const auto type : {rgui::InputEvent::Type::FocusOut, rgui::InputEvent::Type::FocusIn}) {
        rgui::InputEvent focus;
        focus.type = type;
        h.app->OnInput(focus);
        h.Frame();
    }
    return h.RunUntil([&] { return h.Window().RequestedGeneration() > built; }, 500);
}

// What a text shows, however it is written, and how it stays bounded.
RGUI_TEST("app.shown_files.found") {
    const fs::path dir = TempDir("found");
    for (const char* name : {"a.png", "b c.png", "d.svg", "e.jpg", "f.png", "sub/g.png", "h.pdf", "out/../i.png"}) Put(dir / name, "x");
    Put(dir.parent_path() / "outside.png", "x");
    TinyPdf::PdfOptions options;
    options.sourcePath = (dir / "doc.md").u8string();
    ShownFiles files;
    const auto count = [&](const std::string& text) {
        files.Update(text, options);
        return files.Count();
    };
    CHECK_EQ(count("![a](a.png)"), size_t(1));
    CHECK_EQ(count("text ![a](<b c.png> \"title\") and [![x](d.svg)](https://x.org)"), size_t(2));
    CHECK_EQ(count("<p><IMG width=\"30\" src='e.jpg'></p>\n\n![x][logo]\n\n[logo]: f.png \"T\"\n [^1]: not.png\n[link]: notes.md\n"), size_t(2));
    CHECK_EQ(count("![a](a.png) ![a](./a.png) ![h](h.pdf#page=3) ![h](h.pdf#pages=2-) ![h](h.pdf)"), size_t(2));
    // Not there yet, but a script may draw it.
    CHECK_EQ(count("![later](plots/later.png)"), size_t(1));
    CHECK_EQ(count("![](https://x.org/a.png) ![](data:image/png;base64,xx) ![](../outside.png) ![](/etc/a.png) ![] <img> []: <img src=>"), size_t(0));
    CHECK(files.Empty());
    // Obsidian's own way, also from the notes the document embeds, whose pictures lie beside them.
    options.dialect = TinyPdf::MarkdownDialect::Obsidian;
    Put(dir / "sub" / "note.md", "![g](g.png)\n");
    CHECK_EQ(count("![[a.png|300]] text ![[missing.png]]\n![[note]]\n"), size_t(4));
    options.embedsAsLinks = true;
    CHECK_EQ(count("![[a.png|300]] text\n![[note]]\n"), size_t(1));
    options.embedsAsLinks = false;
    // Without a place, relative paths lead nowhere.
    options.sourcePath.clear();
    CHECK_EQ(count("![a](a.png)"), size_t(0));

    // Bounds: files, and text made to be slow.
    options.sourcePath = (dir / "doc.md").u8string();
    std::string many;
    for (size_t i = 0; i < ShownFiles::kMaxFiles + 20; i++) many += "![p](p" + std::to_string(i) + ".png)\n";
    CHECK_EQ(count(many), ShownFiles::kMaxFiles);
    using Clock = std::chrono::steady_clock;
    double slowest = 0;
    for (const char* piece : {"![", "![a](", "<img ", "<img src=\"", "[a]:", "[", "![[", "<"}) {
        std::string hostile;
        while (hostile.size() < 4000000) hostile += piece;
        const auto start = Clock::now();
        files.Update(hostile, options);
        slowest = std::max(slowest, MsSince(start));
    }
    // One budget for the text and the notes it embeds: a note each would take over a second.
    std::string note, vault;
    while (note.size() < 8192) note += "![a](";
    for (int i = 0; i < 250; i++) {
        const std::string name = "n" + std::to_string(i);
        Put(dir / (name + ".md"), note);
        vault += "![[" + name + "]]\n";
    }
    const auto start = Clock::now();
    files.Update(vault, options);
    const double embedded = MsSince(start);
    std::printf("app.shown_files.found: made to be slow, a text %.0f ms, a vault %.0f ms\n", slowest, embedded);
    CHECK(slowest < 500);
    CHECK(embedded < 250);

    // One that was given up is no answer for the next.
    std::atomic<bool> cancel{true};
    options.cancel = &cancel;
    CHECK(count("![[note]]\n") < size_t(2));
    cancel = false;
    CHECK_EQ(count("![[note]]\n"), size_t(2));
}

// An edit that makes a text show another file, wherever it is made; and one beside a picture, which asks for none.
RGUI_TEST("app.shown_files.edits") {
    const fs::path dir = TempDir("edits");
    for (const char* name : {"a.png", "b.png", "c.png", "note.md"}) Put(dir / name, "x");
    TinyPdf::PdfOptions options;
    options.sourcePath = (dir / "doc.md").u8string();
    options.dialect = TinyPdf::MarkdownDialect::Obsidian;
    const std::string label(70, 'l');
    const struct {
        std::string before, after;
        const char* shown;   // after it
    } edits[] = {
        {"text ![[note]]\n", "text \n![[note]]\n", "note.md"},
        {" ![[note]]\n", "![[note]]\n", "note.md"},
        {"![a long caption\nof two lines](a.png)\n", "![a long caption\nof two lines](b.png)\n", "b.png"},
        {"![x][y]\n\n[^" + label + "]: b.png\n", "![x][y]\n\n[" + label + "]: b.png\n", "b.png"},
        {"![x](a.png)\n", "![x](b.png)\n", "b.png"},
    };
    int written = 0;
    for (const auto& edit : edits) {
        ShownFiles files, fresh;
        files.Update(edit.before, options);
        files.Update(edit.after, options);
        fresh.Update(edit.after, options);
        CHECK_EQ(files.Count(), fresh.Count());
        CHECK(!files.Changed());
        Put(dir / edit.shown, std::string(static_cast<size_t>(++written) + 1, 'x'));
        CHECK(files.Changed());
        CHECK(!files.Changed());
    }

    // A link that a script points at its newest plot, where there are links.
    std::error_code error;
    fs::create_symlink("a.png", dir / "latest.png", error);
    if (!error) {
        ShownFiles linked;
        linked.Update("![x](latest.png)\n", options);
        CHECK(!linked.Changed());
        fs::remove(dir / "latest.png");
        fs::create_symlink("b.png", dir / "latest.png");
        CHECK(linked.Changed());
        CHECK(!linked.Changed());
    }

    // The note shows one more picture now, which only a new search of the files would see.
    ShownFiles files;
    std::string text = "Before ![a](a.png) after\n![[note]]\n";
    files.Update(text, options);
    CHECK_EQ(files.Count(), size_t(2));
    Put(dir / "note.md", "![c](c.png)\n");
    for (const char* place : {"Before", "after"}) {
        text.insert(text.find(place), "x");
        files.Update(text, options);
        CHECK_EQ(files.Count(), size_t(2));
    }
    CHECK(files.Changed());
    files.Update(text, options);
    CHECK_EQ(files.Count(), size_t(3));
}

// A plot drawn again by a script, one that comes and one that goes: the preview follows, once a change.
RGUI_TEST("app.shown_files.preview_follows") {
    if (!rgui::test::HaveFonts()) return;
    for (const int format : {0, 1, 2}) {
        Harness h(("follows-" + std::to_string(format)).c_str(), "test-app-pictures");
        const fs::path plot = h.dir / "plots" / "loss.png";
        PutPicture(plot, 0xFF2060C0u);
        const fs::path md = h.dir / "doc.md";
        Put(md, "# Run\n\n![loss](plots/loss.png)\n\n![later](plots/later.png)\n");
        h.Start("ui.theme=tokyo-night\nexport.format=" + std::to_string(format) + "\n", md.u8string());
        CHECK(h.Settle());
        rgui::MainWindow& w = h.Window();
        const auto shows = [&](uint32_t color) {
            for (const uint32_t pixel : h.platform.lastFrame) {
                if (pixel == color) return true;
            }
            return false;
        };
        const auto follows = [&](uint32_t color) {
            CHECK(FocusAsksForPreview(h));
            CHECK(h.Settle());
            h.Frame();
            CHECK(shows(color));
        };
        h.Frame();
        CHECK(shows(0xFF2060C0u));
        CHECK(Contains(w.ShownStatus(), "; 1 image failed"));
        PutPicture(plot, 0xFFC02020u);
        follows(0xFFC02020u);
        PutPicture(h.dir / "plots" / "later.png", 0xFF20A040u);
        follows(0xFF20A040u);
        CHECK(!Contains(w.ShownStatus(), "failed"));
        CHECK(!FocusAsksForPreview(h));   // nothing changed
    }
}

// The same of PDF files: one written again with more pages, one that comes, one that goes.
RGUI_TEST("app.shown_files.preview_follows_pdf") {
    if (!rgui::test::HaveFonts()) return;
    Harness h("follows-pdf", "test-app-pictures");
    const fs::path report = h.dir / "report.pdf", md = h.dir / "doc.md";
    Put(report, PdfOf(2));
    Put(md, "![report](report.pdf#pages=1-)\n\n![later](later.pdf)\n");
    h.Start("ui.theme=tokyo-night\n", md.u8string());
    CHECK(h.Settle());
    rgui::MainWindow& w = h.Window();
    const auto follows = [&](int pages, bool failed) {
        CHECK(h.Settle());
        CHECK_EQ(w.Preview().PageCount(), pages);   // each as wide as the text: one below the other
        CHECK_EQ(Contains(w.ShownStatus(), "; 1 image failed"), failed);
    };
    follows(2, true);   // the text in place of the file that is not there has room below the last
    Put(report, PdfOf(4));
    CHECK(FocusAsksForPreview(h));
    follows(4, true);
    Put(h.dir / "later.pdf", PdfOf(1));
    CHECK(FocusAsksForPreview(h));
    follows(5, false);
    std::error_code error;
    fs::remove(h.dir / "later.pdf", error);
    CHECK(FocusAsksForPreview(h));
    follows(4, true);
    CHECK(!FocusAsksForPreview(h));
}

// Why pages of PDF files are not shown.
RGUI_TEST("app.pdf_pictures.faults") {
    const fs::path dir = TempDir("faults");
    Put(dir / "plain.pdf", PdfOf(3));
    TinyPdf::PdfOptions archive;
    archive.pdfa = true;
    std::string bytes;
    const bool embeds = TinyPdf::BuildPdf("Text\n", archive, bytes).Ok();   // needs a font
    if (embeds) Put(dir / "archive.pdf", bytes);
    Put(dir / "text.pdf", "Hello");
    Put(dir / "locked.pdf", PdfWith(kEncrypted));
    Put(dir / "about.pdf", PdfWith({}, "/Encrypt 4 0 R"));
    Put(dir / "broken.pdf", "%PDF-1.7\n1 0 obj\n<</Length 24>>stream\n(How /Encrypt works) Tj\nendstream\nendobj\n");
    const auto fault = [&](const char* source, Rule rule = Rule::Any, bool slides = false) {
        const std::string name(source);
        return PdfPictureFault(name, dir / std::string(rgui::PdfNameIn(name)), rule, slides, nullptr);
    };
    for (const char* shown : {"plain.pdf", "plain.pdf#page=3", "plain.pdf#pages=1-3", "plain.pdf#pages=2-", "about.pdf"}) {
        CHECK_EQ(fault(shown), std::string());
    }
    CHECK_EQ(fault("plain.pdf#page=4"), std::string("plain.pdf has no page 4"));
    CHECK_EQ(fault("plain.pdf#pages=2-9"), std::string("plain.pdf has no page 4"));
    CHECK_EQ(fault("plain.pdf#pages=7-"), std::string("plain.pdf has no page 7"));
    CHECK_EQ(fault("plain.pdf#pages=1-", Rule::Any, true), std::string("a slide shows one page of plain.pdf, not #pages="));
    CHECK_EQ(fault("plain.pdf#page=2", Rule::Any, true), std::string());
    CHECK_EQ(fault("plain.pdf", Rule::Archive), std::string("plain.pdf is no PDF/A file, as PDF/A needs"));
    CHECK_EQ(fault("plain.pdf", Rule::ArchiveTagged), std::string("plain.pdf is no PDF/A file of level A or U, as PDF/UA needs"));
    if (embeds) CHECK_EQ(fault("archive.pdf", Rule::Archive), std::string());
    CHECK_EQ(fault("text.pdf"), std::string("text.pdf is no PDF file"));
    CHECK_EQ(fault("locked.pdf"), std::string("locked.pdf is encrypted"));
    CHECK_EQ(fault("locked.pdf", Rule::Archive), std::string("locked.pdf is encrypted"));
    CHECK_EQ(fault("broken.pdf"), std::string("broken.pdf is damaged"));
    CHECK(Contains(fault("gone.pdf"), "gone.pdf cannot be read"));
    CHECK(rgui::PdfNameIn("a/b.png").empty() && rgui::PdfNameIn("a/b.PDF#pages=2-") == "a/b.PDF" && rgui::PdfNameIn("b.pdf") == "b.pdf");
    CHECK(rgui::IsPdfName("a.PDF") && rgui::IsPdfName("b/c.pdf") && !rgui::IsPdfName(".pdf") && !rgui::IsPdfName("a.pdfx"));
}

// The status line's words, and that a preview and an export say them.
RGUI_TEST("app.warnings") {
    TinyPdf::BuildResult result;
    CHECK_EQ(rgui::BuildWarnings(result, "never said", true), std::string());
    result.missingCharacters = 2;
    result.failedImages = 1;
    result.photosLeft = 3;
    result.lacksEmojiFont = true;
    CHECK_EQ(rgui::BuildWarnings(result, "a.pdf is encrypted", true),
             std::string("; 1 image failed: a.pdf is encrypted; 2 characters missing; 3 photos left as the file is"
                         "; no color emoji font (install Noto Color Emoji)"));
    result = {};
    result.failedImages = 2;
    CHECK_EQ(rgui::BuildWarnings(result, "", false), std::string("; 2 images failed; save the document to show its relative images"));

    if (!rgui::test::HaveFonts()) return;
    Harness h("warnings", "test-app-pictures");
    Put(h.dir / "offer.pdf", PdfOf(2));
    const fs::path md = h.dir / "doc.md";
    Put(md, "# Offer\n\n![offer](offer.pdf#page=3)\n");
    h.Start("ui.theme=tokyo-night\n", md.u8string());
    CHECK(h.Settle());
    rgui::MainWindow& w = h.Window();
    CHECK(Contains(w.ShownStatus(), "; 1 image failed: offer.pdf has no page 3"));
    const auto exports = [&](const char* name, std::string_view said) {
        const fs::path target = h.dir / name;
        h.platform.ScriptDialog({rgui::FileDialogResult::Chosen, target.u8string()});
        h.KeyDown(Key::E, rgui::kModCtrl);
        CHECK(h.RunUntil([&] { return w.ShownStatus().compare(0, 9, "Exported ") == 0; }));
        CHECK(Contains(w.ShownStatus(), said));
        h.platform.Advance(rgui::MainWindow::kStatusHoldMs);
        h.Frame();
    };
    exports("out.pdf", "; 1 image failed: offer.pdf has no page 3");
    // The other formats show the alternative text, and the reader is told.
    w.SetFormat(rgui::ExportSettings::kEpub);
    CHECK(h.RunUntil([&] { return w.ShownFormat() == rgui::ExportFormat::Epub; }));
    CHECK(h.Settle());
    CHECK(Contains(w.ShownStatus(), "; 1 image failed: only a PDF shows pages of PDF files"));
    exports("out.epub", "; 1 image failed: only a PDF shows pages of PDF files");
}

// Only the image that failed is given a reason: not a file that the text merely names, nor one that is shown.
RGUI_TEST("app.warnings_name_the_image") {
    if (!rgui::test::HaveFonts()) return;
    Harness h("warnings-name", "test-app-pictures");
    Put(h.dir / "broken.pdf", "%PDF-1.7\n");
    Put(h.dir / "good.pdf", PdfOf(1));
    Put(h.dir / "sub" / "beside.pdf", "%PDF-1.7\n");
    Put(h.dir / "sub" / "note.md", "![b](beside.pdf)\n");
    const fs::path md = h.dir / "doc.md";
    Put(md, "-\n");
    h.Start("ui.theme=tokyo-night\nexport.dialect=1\n", md.u8string());
    CHECK(h.Settle());
    rgui::MainWindow& w = h.Window();
    const auto told = [&](const std::string& text) {
        w.Editor().SelectAll();
        h.Type(text);
        CHECK(h.Settle());
        const std::string status = w.ShownStatus();
        return status.substr(std::min(status.find("; "), status.size()));
    };
    const std::string named = "Write `![b](broken.pdf)` for it.\n\n![good](good.pdf)\n\n";
    for (const int format : {rgui::ExportSettings::kPdf, rgui::ExportSettings::kEpub, rgui::ExportSettings::kDocx}) {
        w.SetFormat(format);
        const bool pdf = format == rgui::ExportSettings::kPdf;
        if (pdf) CHECK_EQ(told(named), std::string());
        CHECK_EQ(told((pdf ? named : "`![b](broken.pdf)`\n\n") + "![m](nothere.png)\n"), std::string("; 1 image failed"));
    }
    w.SetFormat(rgui::ExportSettings::kPdf);
    CHECK_EQ(told(named + "![b](broken.pdf)\n"), std::string("; 1 image failed: broken.pdf is damaged"));
    CHECK_EQ(told(named + "![b](sub/gone.pdf#page=2)\n"), std::string("; 1 image failed: gone.pdf is not in the document's folder"));
    CHECK_EQ(told("![[sub/note]]\n"), std::string("; 1 image failed: beside.pdf is damaged"));
    // What was known of a file goes with the file.
    CHECK_EQ(told("![b](broken.pdf)\n"), std::string("; 1 image failed: broken.pdf is damaged"));
    Put(h.dir / "broken.pdf", PdfWith(kEncrypted));
    CHECK(FocusAsksForPreview(h));
    CHECK(h.Settle());
    CHECK(Contains(w.ShownStatus(), "; 1 image failed: broken.pdf is encrypted"));
}

// An export asked for while the reason is sought cuts the search short: nothing is said then, and the next preview says it.
// And a document that was saved is told of a file that is not there.
RGUI_TEST("app.warnings_cut_short") {
    const fs::path dir = TempDir("cut-short");
    // A page whose operators take longer to read than the reader goes without asking whether to stop.
    std::string content;
    while (content.size() < 8000000) content += "0 0 m 1 1 l S\n";
    Put(dir / "slow.pdf",
        "%PDF-1.7\n1 0 obj\n<</Type/Catalog/Pages 2 0 R>>\nendobj\n2 0 obj\n<</Type/Pages/Count 1/Kids[3 0 R]>>\nendobj\n"
        "3 0 obj\n<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents 4 0 R/Resources<<>>>>\nendobj\n"
        "4 0 obj\n<</Length " + std::to_string(content.size()) + ">>stream\n" + content +
        "\nendstream\nendobj\ntrailer\n<</Root 1 0 R>>\n%%EOF\n");
    const std::string document = (dir / "doc.md").u8string();
    rgui::test::HeadlessPlatform platform;
    std::vector<std::string> told;
    int exported = 0;
    rgui::BuildWorker worker(platform, rgui::test::DocFonts(), [&](rgui::PreviewReady ready) { told.push_back(ready.warnings); },
                             [&](rgui::ExportFinished) { exported++; });
    // The worker's thread, between the build and the search.
    worker.SetPrefetch([&](const std::shared_ptr<const rgui::pdf::PdfFile>&, int generation) {
        if (generation == 0) worker.RequestExport("Text\n", document, {}, (dir / "out.pdf").u8string(), false);
        return std::vector<rgui::pdf::PdfPageKey>();
    });
    const auto preview = [&](const std::string& text, const std::string& path, int generation) {
        const size_t before = told.size();
        worker.RequestPreview(text, path, {}, generation);
        CHECK(platform.PumpUntil([&] { return told.size() > before; }, 30000));
        return told.empty() ? std::string() : told.back();
    };
    const std::string slow = "![s](slow.pdf#pages=1-2)\n";
    CHECK_EQ(preview(slow, document, 0), std::string("; 1 image failed"));
    CHECK(platform.PumpUntil([&] { return exported == 1; }, 30000));
    CHECK_EQ(preview(slow, document, 1), std::string("; 1 image failed: slow.pdf has no page 2"));

    const std::string gone = "![g](gone.pdf)\n";
    CHECK_EQ(preview(gone, {}, 2), std::string("; 1 image failed; save the document to show its relative images"));
    CHECK_EQ(preview(gone, document, 3), std::string("; 1 image failed: gone.pdf is not in the document's folder"));
}

// A PDF dropped on a document: one with its Markdown opens, any other goes beside the document, its pages linked.
RGUI_TEST("app.pdf_drop") {
    Harness h("pdf_drop", "test-app-pictures");
    h.Start("ui.theme=tokyo-night\n");
    h.Frame();
    rgui::MainWindow& w = h.Window();
    StatusKind kind = StatusKind::Info;
    TinyPdf::PdfOptions reversible;
    reversible.embedSource = true;
    std::string bytes;
    CHECK(TinyPdf::BuildPdf("# Source\n", reversible, bytes).Ok());
    const fs::path own = h.dir / "in" / "own.pdf", four = h.dir / "in" / "Four pages.PDF", one = h.dir / "in" / "one.pdf",
                   long_ = h.dir / "in" / "long.pdf", locked = h.dir / "in" / "locked.pdf";
    Put(own, bytes);
    Put(four, PdfOf(4));
    Put(one, PdfOf(1));
    Put(long_, PdfOf(rgui::kMaxPagesLinked + 1));
    Put(locked, PdfWith(kEncrypted));

    // Nowhere to put it yet.
    h.app->OnDropFile(four.u8string());
    CHECK(h.RunUntil([&] { return w.ShownStatus() == rgui::kSaveFirst; }));
    w.ShownStatus(&kind);
    CHECK(kind == StatusKind::Warning);
    CHECK(!fs::exists(h.dir / "images"));

    const fs::path md = h.dir / "notes.md";
    Put(md, "Text\n");
    w.Open(md.u8string());
    CHECK(h.WaitLoaded());
    CHECK(h.Settle());
    const auto drop = [&](const fs::path& file, std::string_view told) {
        w.Editor().Select(w.Editor().Buffer().Size(), w.Editor().Buffer().Size());
        h.app->OnDropFile(file.u8string());
        CHECK(h.RunUntil([&] { return Contains(w.ShownStatus(), told); }));
        CHECK(h.Settle());
    };
    drop(four, "Copied Four pages.PDF into images/ as Four-pages.pdf, its 4 pages linked");
    CHECK_EQ(w.Editor().CopyText(), std::string("Text\n![Four-pages](images/Four-pages.pdf#pages=1-)"));
    CHECK_EQ(ReadFile(h.dir / "images" / "Four-pages.pdf"), ReadFile(four));
    CHECK_EQ(w.Preview().PageCount(), 4);   // each as wide as the text: one below the other
    CHECK(w.Editor().Undo());
    drop(one, "Copied one.pdf into images/");
    CHECK_EQ(w.Editor().CopyText(), std::string("Text\n![one](images/one.pdf)"));
    CHECK(w.Editor().Undo());
    drop(long_, "Copied long.pdf into images/, page 1 of 11 linked");
    CHECK_EQ(w.Editor().CopyText(), std::string("Text\n![long](images/long.pdf)"));
    CHECK(w.Editor().Undo());
    drop(locked, "Not copied: locked.pdf is encrypted");
    CHECK_EQ(w.Editor().CopyText(), std::string("Text\n"));
    CHECK(!fs::exists(h.dir / "images" / "locked.pdf"));

    // The insert list asks for a file and takes it the same way.
    h.platform.ScriptDialog({rgui::FileDialogResult::Chosen, one.u8string()});
    w.Editor().Select(5, 5);
    h.Frame();
    h.KeyDown(Key::I, rgui::kModCtrl);
    h.Type("image");
    h.KeyDown(Key::Enter);
    CHECK(h.RunUntil([&] { return !h.platform.dialogs.empty(); }));
    if (!h.platform.dialogs.empty()) CHECK(h.platform.dialogs.back().kind == rgui::FileDialog::InsertPicture);
    CHECK(h.RunUntil([&] { return w.Editor().CopyText() == "Text\n![one](images/one-2.pdf)"; }));
    CHECK(h.Settle());
    h.platform.ScriptDialog({rgui::FileDialogResult::Chosen, md.u8string()});
    h.KeyDown(Key::I, rgui::kModCtrl);
    h.Type("image");
    h.KeyDown(Key::Enter);
    CHECK(h.RunUntil([&] { return w.ShownStatus() == "Not a PNG, JPEG, SVG or PDF file: notes.md"; }));

    // One that holds its Markdown is a document, opened as ever: edits are asked about first.
    CHECK(w.Doc().modified);
    h.app->OnDropFile(own.u8string());
    CHECK(h.RunUntil([&] { return w.UnsavedPromptOpen(); }));
    h.KeyDown(Key::D, rgui::kModAlt);
    CHECK(h.RunUntil([&] { return w.Doc().displayName == "own.md"; }));
    CHECK_EQ(w.Editor().CopyText(), std::string("# Source\n"));

    // A slide shows one page.
    rgui::ImageCopied copied;
    rgui::CopyImageBeside(four, md, copied, true);
    CHECK(copied.ok);
    CHECK_EQ(copied.markdown, std::string("![Four-pages](images/Four-pages-2.pdf)"));
}

// A photo its camera did not turn: an EPUB keeps its file, which the view turns; a DOCX's is turned by the engine.
RGUI_TEST("app.photo_upright") {
    if (!rgui::test::HaveFonts()) return;
    const fs::path dir = TempDir("upright");
    const std::string photo = Photo();
    Put(dir / "flat.jpg", photo);
    Put(dir / "turned.jpg", rgui::test::WithOrientation(photo, 6));
    int wide = 0, high = 0;
    CHECK(rgui::doc::PictureSize(photo, wide, high));
    rgui::FlowBuilder builder(rgui::test::DocFonts());
    TinyPdf::PdfOptions options;
    options.sourcePath = (dir / "doc.md").u8string();
    const auto build = [&](const std::string& text, rgui::ExportFormat format) {
        const rgui::FlowBuilder::Result result = builder.Build(text, options, format, 552);
        CHECK(result.layout != nullptr);
        return result.layout;
    };
    const auto epub = build("![p](turned.jpg)\n", rgui::ExportFormat::Epub);
    const auto docx = build("![p](turned.jpg)\n", rgui::ExportFormat::Docx);
    if (!epub || !docx) return;
    CHECK_EQ(epub->flow->media.size(), size_t(1));
    CHECK_EQ(int(epub->flow->media[0].turn), 6);
    CHECK_EQ(int(docx->flow->media[0].turn), 1);
    int across = 0, down = 0;
    CHECK(rgui::doc::PictureSize(*docx->flow->media[0].bytes, across, down));
    CHECK_EQ(across, high);
    CHECK_EQ(down, wide);
    // The same bytes shown two ways are two pictures.
    const auto flat = build("![p](flat.jpg)\n", rgui::ExportFormat::Epub);
    CHECK(flat && flat->flow->media[0].turn == 1);
    // Its room is that of the photo upright, also where only a width is given.
    const std::string sized = " alt=\"p\" width=\"60\">\n";
    const auto turnedSized = build("<img src=\"turned.jpg\"" + sized, rgui::ExportFormat::Epub);
    const auto flatSized = build("<img src=\"flat.jpg\"" + sized, rgui::ExportFormat::Epub);
    if (!turnedSized || !flatSized) return;
    const auto lineHeight = [](const rgui::doc::Layout& layout) {
        float height = 0;
        for (const auto& part : layout.parts) {
            for (const rgui::doc::Line& line : part->lines) height = std::max(height, line.height);
        }
        return height;
    };
    // The same markup and another picture: nothing of the first one's layout is kept.
    const double taller = 45.0 * wide / high - 45.0 * high / wide;   // 60 px are 45 pt
    CHECK(taller > 10);
    CHECK_NEAR(lineHeight(*turnedSized) - lineHeight(*flatSized), taller, 0.5);
}

} // namespace
