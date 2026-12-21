// SPDX-License-Identifier: Apache-2.0
// The DOCX preview as an editor in the window: focus, the caret and typing on the page, the keyboard, the
// clipboard, the toolbar, links; and EPUB and DOCX files opened, edited and saved with their pictures.
#include "app_harness.h"
#include "runner.h"

#include "app/app.h"
#include "common/file_io.h"
#include "gfx/png_write.h"
#include "rayomd/tiny_pdf.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using rgui::InputEvent;
using rgui::Key;
using rgui::StatusKind;
using Harness = rgui::test::AppHarness;

constexpr uint8_t kCtrl = rgui::kModCtrl;
constexpr uint8_t kShift = rgui::kModShift;

// A window with `markdown` opened and its DOCX pages shown.
struct Page : Harness {
    Page(const char* name, const std::string& markdown, const std::string& settings = {}) : Harness(name, "test-app-docx") {
        const fs::path file = dir / "doc.md";
        RayoMd::File::WriteAll(file, markdown);
        Start("ui.theme=tokyo-night\nexport.format=2\n" + settings, file.u8string());
        CHECK(WaitLoaded());
        CHECK(Settle());
    }

    std::string Text() { return Window().Editor().CopyText(); }
    // Where the page shows the text at `source` in the Markdown.
    rgui::ui::RectF At(size_t source) {
        rgui::FlowView& flow = Window().Flow();
        const rgui::doc::PageMap& map = *flow.Page().Map();
        const rgui::doc::TextPosition position = map.PositionOf(source);
        CHECK(position.Valid());
        const rgui::doc::LinePlace place = map.Place(position);
        const rgui::doc::Line& line = map.Of().parts[position.part]->lines[place.line];
        return Window().OnScreen(static_cast<int>(place.page), map.X(position, place), place.y + line.height / 2);
    }
    void ClickAt(size_t source) {
        const rgui::ui::RectF at = At(source);
        platform.Advance(600);   // no double click with the one before
        Click(at.x, at.y);
        CHECK(Settle());
    }
    void TypeSettled(const std::string& text) {
        Type(text);
        CHECK(Settle());
    }
    void KeySettled(Key key, uint8_t mods = 0) {
        KeyDown(key, mods);
        CHECK(Settle());
    }
};

// Dark pixels in a box of the last frame.
int Dark(const Harness& h, float x0, float y0, float x1, float y1) {
    int dark = 0;
    for (int y = static_cast<int>(y0); y < static_cast<int>(y1); y++) {
        for (int x = static_cast<int>(x0); x < static_cast<int>(x1); x++) {
            if (x < 0 || y < 0 || x >= Harness::kWidth || y >= Harness::kHeight) continue;
            const uint32_t p = h.Pixel(x, y);
            dark += ((p >> 16) & 255) + ((p >> 8) & 255) + (p & 255) < 200;
        }
    }
    return dark;
}

RGUI_TEST("app.docx.typing_on_the_page") {
    if (!rgui::test::HaveFonts()) return;
    Page h("typing", "# Title\n\nSome words here.\n\nLast one.\n");
    rgui::MainWindow& w = h.Window();
    // The page takes the keyboard where it is clicked; the editor has the same caret.
    h.ClickAt(14);
    CHECK(w.Flow().Page().Caret().Valid());
    CHECK_EQ(w.Editor().Caret(), size_t(14));
    h.Type("x");
    CHECK_EQ(h.Text(), std::string("# Title\n\nSome xwords here.\n\nLast one.\n"));
    CHECK(w.Doc().modified);
    // What is typed while a build runs goes in too; it shows as it is typed.
    h.Type("y");
    h.Type("z");
    h.Type("`");
    h.Type("`");
    CHECK(h.Settle());
    CHECK_EQ(h.Text(), std::string("# Title\n\nSome xyz``words here.\n\nLast one.\n"));
    CHECK_EQ(w.Editor().Caret(), size_t(19));
    // Enter splits the paragraph; the caret is at the start of the new one.
    h.KeySettled(Key::Enter);
    CHECK_EQ(h.Text(), std::string("# Title\n\nSome xyz``\n\nwords here.\n\nLast one.\n"));
    h.TypeSettled("New ");
    CHECK_EQ(h.Text(), std::string("# Title\n\nSome xyz``\n\nNew words here.\n\nLast one.\n"));
    // One undo history for both panes.
    h.KeySettled(Key::Z, kCtrl);
    CHECK_EQ(h.Text(), std::string("# Title\n\nSome xyz``\n\nwords here.\n\nLast one.\n"));
    h.KeySettled(Key::Y, kCtrl);
    // The caret shows on the page as a dark line.
    const rgui::ui::RectF at = h.At(w.Editor().Caret());
    CHECK(Dark(h, at.x - 1, at.y - 4, at.x + 2, at.y + 4) >= 6);
}

RGUI_TEST("app.docx.empty_document") {
    if (!rgui::test::HaveFonts()) return;
    Page h("empty", "");
    rgui::MainWindow& w = h.Window();
    CHECK_EQ(w.Flow().PageCount(), 1);
    // A click anywhere on the empty page starts the text.
    const rgui::ui::RectF at = w.OnScreen(0, 300, 200);
    h.Click(at.x, at.y);
    CHECK(h.Settle());
    h.TypeSettled("#");
    h.TypeSettled(" ");
    h.TypeSettled("Hello");
    h.KeySettled(Key::Enter);
    h.TypeSettled("There");
    CHECK_EQ(h.Text(), std::string("# Hello\n\nThere"));
    CHECK_EQ(w.Flow().PageCount(), 1);
}

RGUI_TEST("app.docx.selection_and_clipboard") {
    if (!rgui::test::HaveFonts()) return;
    Page h("clipboard", "Plain and **bold** text.\n\nSecond.\n");
    rgui::MainWindow& w = h.Window();
    // A double click selects the word, a drag from there words.
    const rgui::ui::RectF at = h.At(14);
    h.Click(at.x, at.y);
    h.Click(at.x, at.y);
    CHECK(h.Settle());
    CHECK_EQ(w.Editor().SelectedText(), std::string("bold"));
    // Copied as the page shows it, pasted with its style.
    h.KeyDown(Key::C, kCtrl);
    CHECK_EQ(h.platform.clipboard, std::string("bold"));
    h.KeySettled(Key::End, kCtrl);
    CHECK(!w.Editor().HasSelection());
    h.TypeSettled(" ");
    h.KeyDown(Key::V, kCtrl);
    CHECK(h.RunUntil([&] { return h.Text().size() > 34; }));
    CHECK(h.Settle());
    CHECK_EQ(h.Text(), std::string("Plain and **bold** text.\n\nSecond. **bold**\n"));
    // Everything, and gone.
    h.KeySettled(Key::A, kCtrl);
    h.KeyDown(Key::X, kCtrl);
    CHECK(h.Settle());
    CHECK_EQ(h.platform.clipboard, std::string("Plain and bold text.\nSecond. bold"));
    CHECK(h.Text().size() <= 2);
}

RGUI_TEST("app.docx.toolbar") {
    if (!rgui::test::HaveFonts()) return;
    Page h("toolbar", "one two three\n");
    rgui::MainWindow& w = h.Window();
    const rgui::ui::RectF at = h.At(5);
    h.Click(at.x, at.y);
    h.Click(at.x, at.y);
    CHECK(h.Settle());
    CHECK_EQ(w.Editor().SelectedText(), std::string("two"));
    h.KeySettled(Key::B, kCtrl);
    CHECK_EQ(h.Text(), std::string("one **two** three\n"));
    CHECK(w.Flow().Page().StateAt().styles[0]);
    h.KeySettled(Key::B, kCtrl);
    CHECK_EQ(h.Text(), std::string("one two three\n"));
    h.KeySettled(Key::Digit2, kCtrl);
    CHECK_EQ(h.Text(), std::string("## one two three\n"));
    CHECK(w.Flow().Page().StateAt().block == rgui::PageEditor::Block::Heading2);
}

// A drag selects from where it began to where it is, over paragraphs too; typing replaces what is selected.
RGUI_TEST("app.docx.drag") {
    if (!rgui::test::HaveFonts()) return;
    Page h("drag", "one two\n\nthree four\n");
    rgui::MainWindow& w = h.Window();
    const rgui::ui::RectF from = h.At(4), to = h.At(14);
    InputEvent event;
    event.type = InputEvent::Type::PointerMove;
    event.x = from.x;
    event.y = from.y;
    h.app->OnInput(event);
    event.type = InputEvent::Type::Button;
    event.pressed = true;
    h.app->OnInput(event);
    h.Frame();
    for (int i = 1; i <= 4; i++) {
        event.type = InputEvent::Type::PointerMove;
        event.x = from.x + (to.x - from.x) * static_cast<float>(i) / 4;
        event.y = from.y + (to.y - from.y) * static_cast<float>(i) / 4;
        h.app->OnInput(event);
        h.Frame();
    }
    event.type = InputEvent::Type::Button;
    event.pressed = false;
    h.app->OnInput(event);
    h.Frame();
    CHECK_EQ(w.Editor().SelectedText(), std::string("two\n\nthree"));
    h.Type("2");
    CHECK(h.RunUntil([&] { return h.Text().size() < 14; }));
    CHECK(h.Settle());
    CHECK_EQ(h.Text(), std::string("one 2 four\n"));
}

// Links open with Ctrl on the page that is edited and with a plain click in an EPUB; within the document they
// scroll to their place.
RGUI_TEST("app.docx.links") {
    if (!rgui::test::HaveFonts()) return;
    std::string text = "[out](https://example.com/a) and [in](#far)\n\n";
    for (int i = 0; i < 80; i++) text += "Paragraph.\n\n";
    text += "## Far\n\nEnd.\n";
    Page h("links", text);
    rgui::MainWindow& w = h.Window();
    const auto press = [&](const rgui::ui::RectF& at, uint8_t mods) {
        h.platform.Advance(600);
        InputEvent event;
        event.type = InputEvent::Type::PointerMove;
        event.x = at.x;
        event.y = at.y;
        event.mods = mods;
        h.app->OnInput(event);
        event.type = InputEvent::Type::Button;
        for (const bool pressed : {true, false}) {
            event.pressed = pressed;
            h.app->OnInput(event);
            h.Frame();
        }
    };
    press(h.At(2), 0);
    CHECK(h.platform.openedUrls.empty());
    press(h.At(2), kCtrl);
    CHECK_EQ(h.platform.openedUrls.size(), size_t(1));
    if (!h.platform.openedUrls.empty()) CHECK_EQ(h.platform.openedUrls[0], std::string("https://example.com/a"));
    press(h.At(text.find("in](") + 1), kCtrl);
    CHECK(h.RunUntil([&] { h.platform.Advance(16); h.Frame(); return w.PreviewScroll() > 500; }, 5000));
    CHECK_EQ(h.platform.openedUrls.size(), size_t(1));

    w.SetFormat(rgui::ExportSettings::kEpub);
    CHECK(h.Settle());
    // The first line of the sheet: its first word is the link.
    const rgui::doc::PageMap map(w.Flow().Shown());
    const rgui::doc::TextPosition first = map.First();
    const rgui::doc::LinePlace place = map.Place(first);
    for (int i = 0; i < 400 && w.PreviewScroll() > 0; i++) {
        InputEvent wheel;
        wheel.type = InputEvent::Type::Wheel;
        wheel.x = 900;
        wheel.y = 400;
        wheel.pixelsY = -4000;
        h.app->OnInput(wheel);
        h.platform.Advance(16);
        h.Frame();
    }
    press(w.OnScreen(0, map.X(first, place) + 4, place.y + map.Of().parts[first.part]->lines[place.line].height / 2), 0);
    CHECK_EQ(h.platform.openedUrls.size(), size_t(2));
}

// The input method's text shows on the page before it is in the document, and the caret's place is told.
RGUI_TEST("app.docx.input_method") {
    if (!rgui::test::HaveFonts()) return;
    Page h("input_method", "one two\n");
    h.ClickAt(3);
    InputEvent event;
    event.type = InputEvent::Type::Preedit;
    event.text = "\xE3\x81\x8B";
    event.preeditCursor = 3;
    h.app->OnInput(event);
    h.Frame();
    CHECK_EQ(h.Text(), std::string("one two\n"));
    event.text.clear();
    event.preeditCursor = -1;
    h.app->OnInput(event);
    h.TypeSettled("\xE6\x9B\xB8");
    CHECK_EQ(h.Text(), std::string("one\xE6\x9B\xB8 two\n"));
}

// Typing at the page's end keeps the caret in view.
RGUI_TEST("app.docx.follows_the_caret") {
    if (!rgui::test::HaveFonts()) return;
    std::string text;
    for (int i = 0; i < 120; i++) text += "Paragraph " + std::to_string(i) + ".\n\n";
    Page h("follow", text);
    rgui::MainWindow& w = h.Window();
    h.ClickAt(3);
    CHECK_NEAR(w.PreviewScroll(), 0.0f, 1.0f);
    h.KeySettled(Key::End, kCtrl);
    CHECK(h.RunUntil([&] { return w.PreviewSettled(); }));
    CHECK(w.PreviewScroll() > 1000);
    rgui::ui::RectF at = h.At(w.Editor().Caret());
    CHECK(at.y > 40 && at.y < Harness::kHeight - 32);
    for (int i = 0; i < 40; i++) h.KeySettled(Key::Enter);
    h.TypeSettled("End");
    at = h.At(w.Editor().Caret());
    CHECK(at.y > 40 && at.y < Harness::kHeight - 32);
    h.KeySettled(Key::Home, kCtrl);
    CHECK_NEAR(w.PreviewScroll(), 0.0f, 60.0f);
}


// A picture of one colour as a PNG file.
void WritePicture(const fs::path& path, uint32_t color) {
    std::vector<uint32_t> pixels(40 * 20, color);
    fs::create_directories(path.parent_path());
    CHECK(rgui::gfx::WritePng(path, {pixels.data(), 40, 20, 40}));
}

std::string ReadFile(const fs::path& path) {
    std::string content;
    if (!RayoMd::File::ReadAll(path, 1u << 30, content)) return "<unreadable>";
    return content;
}

size_t FilesIn(const fs::path& folder) {
    std::error_code error;
    size_t files = 0;
    for (fs::directory_iterator it(folder, error); !error && it != fs::directory_iterator(); it.increment(error)) files++;
    return files;
}

// A DOCX and an EPUB open as Markdown, shown as what they were; edited on either side; saved with their pictures.
RGUI_TEST("app.docx.opens_files") {
    if (!rgui::test::HaveFonts()) return;
    const std::string markdown = "# Report\n\nSome **bold** text and $x^2$.\n\n![A box](box.png)\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n- one\n- two\n";
    for (const bool epub : {false, true}) {
        Harness h(epub ? "opens_epub" : "opens_docx", "test-app-docx");
        WritePicture(h.dir / "source" / "box.png", 0xFF2060C0u);
        TinyPdf::PdfOptions options;
        options.sourcePath = (h.dir / "source" / "doc.md").u8string();
        std::string bytes;
        CHECK((epub ? TinyPdf::BuildEpub(markdown, options, bytes) : TinyPdf::BuildDocx(markdown, options, bytes)).Ok());
        const fs::path file = h.dir / (epub ? "My report.epub" : "My report.docx");
        RayoMd::File::WriteAll(file, bytes);
        h.Start("ui.theme=tokyo-night\n");
        rgui::MainWindow& w = h.Window();
        h.app->OnDropFile(file.u8string());
        CHECK(h.WaitLoaded());
        CHECK(h.Settle());
        CHECK_EQ(w.Doc().displayName, std::string("My report.md"));
        CHECK(w.Doc().filePath.empty());
        CHECK(!w.Doc().modified);
        CHECK(w.ShownFormat() == (epub ? rgui::ExportFormat::Epub : rgui::ExportFormat::Docx));
        const std::string text = w.Editor().CopyText();
        for (const char* part : {"# Report\n", "Some **bold** text and $x^2$.", "](images/My-report-1.png)", "| 1 | 2 |", "- one\n- two"}) {
            if (text.find(part) == std::string::npos) std::printf("not in %s: %s\n%s\n", file.filename().u8string().c_str(), part, text.c_str());
            CHECK(text.find(part) != std::string::npos);
        }
        // Its picture is a file in the cache, and shows.
        CHECK(w.Doc().media != nullptr);
        if (!w.Doc().media) continue;
        const fs::path media = w.Doc().media->Path();
        CHECK_EQ(FilesIn(media / "images"), size_t(1));
        // What opening it means stays to be read; then the preview's word.
        CHECK_EQ(w.ShownStatus().compare(0, 16, "Opened My report"), 0);
        h.platform.Advance(rgui::MainWindow::kStatusHoldMs);
        h.Frame();
        CHECK_EQ(w.ShownStatus().compare(0, 9, "Preview: "), 0);
        CHECK(w.ShownStatus().find("failed") == std::string::npos);

        // Saved for the first time beside a picture of another document of the same name.
        w.Editor().Select(0, 0);
        const fs::path target = h.dir / "saved" / "report.md";
        WritePicture(target.parent_path() / "images" / "My-report-1.png", 0xFFC02020u);
        const std::string other = ReadFile(target.parent_path() / "images" / "My-report-1.png");
        h.Type("Intro\n\n");
        h.platform.ScriptDialog({rgui::FileDialogResult::Chosen, target.u8string()});
        h.KeyDown(Key::S, kCtrl);
        CHECK(h.RunUntil([&] { return !w.Doc().modified && !w.Doc().filePath.empty(); }));
        CHECK_EQ(h.platform.dialogs.back().suggestedPath, (h.dir / "My report.md").u8string());
        const std::string saved = ReadFile(target);
        CHECK_EQ(saved.compare(0, 7, "Intro\n\n"), 0);
        CHECK(saved.find("](images/My-report-1-2.png)") != std::string::npos);
        CHECK_EQ(w.Editor().CopyText(), saved);
        CHECK_EQ(ReadFile(target.parent_path() / "images" / "My-report-1.png"), other);
        CHECK_EQ(FilesIn(target.parent_path() / "images"), size_t(2));
        CHECK(w.Doc().media == nullptr);
        CHECK(h.Settle());
        h.platform.Advance(rgui::MainWindow::kStatusHoldMs);
        h.Frame();
        CHECK_EQ(w.ShownStatus().compare(0, 9, "Preview: "), 0);
        CHECK(w.ShownStatus().find("failed") == std::string::npos);
        CHECK(!fs::exists(media));

        // Exported again in its format, beside the Markdown.
        const fs::path again = h.dir / "saved" / (epub ? "report.epub" : "report.docx");
        h.platform.ScriptDialog({rgui::FileDialogResult::Chosen, again.u8string()});
        h.KeyDown(Key::E, kCtrl);
        CHECK_EQ(h.platform.dialogs.back().suggestedPath, again.u8string());
        CHECK(h.RunUntil([&] { return fs::exists(again); }));
    }
}

// Unsaved edits of an opened file: a copy for recovery has its pictures, and closing saves them before the window goes.
RGUI_TEST("app.docx.opened_file_unsaved") {
    if (!rgui::test::HaveFonts()) return;
    Harness h("unsaved", "test-app-docx");
    WritePicture(h.dir / "box.png", 0xFF2060C0u);
    TinyPdf::PdfOptions options;
    options.sourcePath = (h.dir / "doc.md").u8string();
    std::string bytes;
    CHECK(TinyPdf::BuildDocx("# Doc\n\n![](box.png)\n", options, bytes).Ok());
    RayoMd::File::WriteAll(h.dir / "in.docx", bytes);
    h.Start("ui.theme=tokyo-night\n", (h.dir / "in.docx").u8string());
    CHECK(h.WaitLoaded());
    CHECK(h.Settle());
    rgui::MainWindow& w = h.Window();
    w.Editor().Select(0, 0);
    h.Type("X");
    CHECK(h.app->SaveRecoveryCopy());
    size_t copies = 0;
    for (const fs::directory_entry& entry : fs::directory_iterator(h.dir / "recovery")) {
        CHECK_EQ(ReadFile(entry.path() / "in.md").compare(0, 6, "X# Doc"), 0);
        CHECK_EQ(FilesIn(entry.path() / "images"), size_t(1));
        copies++;
    }
    CHECK_EQ(copies, size_t(1));

    w.RequestClose();
    h.Frame();
    CHECK(w.UnsavedPromptOpen());
    h.platform.ScriptDialog({rgui::FileDialogResult::Chosen, (h.dir / "out" / "in.md").u8string()});
    fs::create_directories(h.dir / "out");
    h.KeyDown(Key::S, rgui::kModAlt);
    CHECK(h.RunUntil([&] { return h.platform.quit; }));
    CHECK_EQ(ReadFile(h.dir / "out" / "in.md").compare(0, 6, "X# Doc"), 0);
    CHECK_EQ(FilesIn(h.dir / "out" / "images"), size_t(1));
}

RGUI_TEST("app.docx.refuses_files") {
    if (!rgui::test::HaveFonts()) return;
    Harness h("refuses", "test-app-docx");
    h.Start("ui.theme=tokyo-night\n");
    h.Type("Kept");
    CHECK(h.Settle());
    rgui::MainWindow& w = h.Window();
    for (const char* name : {"broken.docx", "text.epub", "missing.docx"}) {
        const fs::path file = h.dir / name;
        if (std::string(name) != "missing.docx") RayoMd::File::WriteAll(file, "PK\x03\x04 no package");
        w.Open(file.u8string());
        CHECK(h.WaitLoaded());
        StatusKind kind = StatusKind::Info;
        CHECK_EQ(w.ShownStatus(&kind).compare(0, 12, "Cannot open "), 0);
        CHECK(kind == StatusKind::Error);
        CHECK_EQ(w.Editor().CopyText(), std::string("Kept"));
        CHECK(h.Settle());
    }
}

} // namespace
