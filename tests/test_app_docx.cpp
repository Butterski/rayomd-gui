// SPDX-License-Identifier: Apache-2.0
// The DOCX preview as an editor in the window: focus, the caret and typing on the page, the keyboard, the
// clipboard, the toolbar, links; and EPUB and DOCX files opened, edited and saved with their pictures.
#include "app_harness.h"
#include "runner.h"

#include "app/app.h"
#include "common/file_io.h"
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

} // namespace
