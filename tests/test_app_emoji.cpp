// SPDX-License-Identifier: Apache-2.0
// Emoji in colour in the whole window: the switch, the editor, EPUB and DOCX pages, and a system without a font for them.
#include "app_harness.h"
#include "emoji_font.h"
#include "runner.h"

#include "common/file_io.h"
#include "ui/settingsfile.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace rgui;
using test::UseEmojiFont;
using Harness = test::AppHarness;

namespace {

constexpr uint32_t kRed = 0xFFFF0000u, kBlue = 0xFF0000FFu;   // of the font made here; no theme has them

struct Window : Harness {
    Window(const char* name, const std::string& markdown, const std::string& settings, const std::string& theme = {}) : Harness(name, "test-app-emoji") {
        const std::filesystem::path file = dir / "doc.md", company = dir / "company.theme";
        RayoMd::File::WriteAll(file, markdown);
        std::string all = "ui.theme=tokyo-night\n" + settings;
        if (!theme.empty()) {
            RayoMd::File::WriteAll(company, theme);
            all += "export.themeFile=" + company.u8string() + "\n";
        }
        Start(all, file.u8string());
        CHECK(WaitLoaded());
        CHECK(Settle());
    }
    // Pixels of a colour in the editor (the left half) or the preview.
    int Count(uint32_t color, bool preview) const {
        int count = 0;
        for (int y = 0; y < kHeight - static_cast<int>(MainWindow::kFooterHeight); y++) {
            for (int x = preview ? kWidth / 2 : 0; x < (preview ? kWidth : kWidth / 2); x++) count += Pixel(x, y) == color;
        }
        return count;
    }
    // The frame above the status line.
    std::vector<uint32_t> Panes() const {
        const auto end = platform.lastFrame.begin() + kWidth * (kHeight - static_cast<int>(MainWindow::kFooterHeight));
        return {platform.lastFrame.begin(), end};
    }
};

std::string Text() { return std::string("# One ") + test::kRocket + "\n\nTwo " + test::kCoder + " and " + test::kKeycap + " and " + test::kWarning + ".\n"; }

bool Skipped() {
    if (test::HaveFonts()) return false;
    std::printf("skip app.emoji: DejaVu Sans Mono not installed\n");
    return true;
}

} // namespace

RGUI_TEST("app.emoji_switch") {
    if (Skipped()) return;
    const UseEmojiFont font(UseEmojiFont::Kind::Layers);
    // Off unless it is asked for, and then as if nothing were there to ask for.
    Window h("switch", Text(), "");
    MainWindow& window = h.app->Window();
    CHECK(!window.ColorEmoji());
    const std::vector<uint32_t> off = h.Panes();
    CHECK(h.Count(kRed, false) == 0 && h.Count(kBlue, false) == 0);
    window.SetColorEmoji(true);
    h.platform.RequestFrame();
    CHECK(h.RunUntil([&] { return window.ColorEmoji() && window.PreviewSettled(); }));
    CHECK(h.Count(kRed, false) > 20 && h.Count(kBlue, false) > 20);
    CHECK_EQ(h.Count(kRed, true) + h.Count(kBlue, true), 0);   // the PDF's switch is its own
    CHECK_EQ(window.Editor().CopyText(), Text());
    h.platform.Advance(App::kSettingsDelayMs);
    ui::SettingsFile file;
    CHECK(file.Load(h.SettingsPath()));
    CHECK(file.GetBool("ui.colorEmoji", false) && !file.GetBool("export.colorEmoji", true));
    window.SetColorEmoji(false);
    h.Frame();
    CHECK(h.RunUntil([&] { return window.PreviewSettled(); }));
    CHECK(h.Panes() == off);
}

RGUI_TEST("app.emoji_pages") {
    if (Skipped()) return;
    const UseEmojiFont font(UseEmojiFont::Kind::Layers);
    for (const char* const format : {"1", "2"}) {
        Window h(*format == '1' ? "epub" : "docx", Text(), std::string("ui.colorEmoji=true\nexport.format=") + format + "\n");
        MainWindow& window = h.app->Window();
        CHECK(h.Count(kRed, true) > 20 && h.Count(kBlue, true) > 20);
        CHECK_EQ(window.Flow().Shown()->emoji, true);
        // Off and on again with the page shown: laid out anew both times.
        const std::vector<uint32_t> on = h.Panes();
        window.SetColorEmoji(false);
        h.Frame();
        CHECK(h.Settle());
        CHECK_EQ(window.Flow().Shown()->emoji, false);
        CHECK_EQ(h.Count(kRed, true) + h.Count(kBlue, true), 0);
        window.SetColorEmoji(true);
        h.Frame();
        CHECK(h.Settle());
        CHECK(h.Panes() == on);
    }
}

// A document read before the first frame is laid out once at the start, with its emoji.
RGUI_TEST("app.emoji_start") {
    if (Skipped()) return;
    const UseEmojiFont font(UseEmojiFont::Kind::Layers);
    Harness h("start", "test-app-emoji");
    RayoMd::File::WriteAll(h.dir / "doc.md", Text());
    h.Start("ui.theme=tokyo-night\nui.colorEmoji=true\nexport.format=2\n", (h.dir / "doc.md").u8string());
    MainWindow& window = h.app->Window();
    CHECK(h.platform.PumpUntil([&] { return !window.Loading(); }, 10000));   // no frame yet
    CHECK(h.Settle());
    CHECK_EQ(window.RequestedGeneration(), 1);
    CHECK_EQ(window.Flow().Shown()->emoji, true);
}

// Headers and footers are laid out apart from the pages, and kept from build to build.
RGUI_TEST("app.emoji_header") {
    if (Skipped()) return;
    const UseEmojiFont font(UseEmojiFont::Kind::Layers);
    Window h("header", "Plain text.\n", "export.format=2\n", std::string("header-left = Head ") + test::kRocket + "\nfooter-left = Foot " + test::kCoder + "\n");
    MainWindow& window = h.app->Window();
    const std::vector<uint32_t> off = h.Panes();
    CHECK_EQ(h.Count(kBlue, true) + h.Count(kRed, true), 0);
    const auto turn = [&](bool on) {
        window.SetColorEmoji(on);
        h.Frame();
        CHECK(h.Settle());
    };
    turn(true);
    CHECK(h.Count(kBlue, true) > 20);
    turn(false);
    CHECK(h.Panes() == off);
}

RGUI_TEST("app.emoji_selected") {
    if (Skipped()) return;
    const UseEmojiFont font(UseEmojiFont::Kind::Pictures);
    Window h("selected", std::string("a") + test::kRocket + "b\n", "ui.colorEmoji=true\n");
    ui::TextEditor& editor = h.app->Window().Editor();
    const int red = h.Count(kRed, false);
    CHECK(red > 100);
    editor.SelectAll();
    h.Frame();
    // The picture is as it was, on the selection's colour.
    CHECK_EQ(h.Count(kRed, false), red);
    const uint32_t behind = h.app->Tokens().colors.selection.Premultiplied();
    CHECK(h.Count(behind, false) > 100);
}

RGUI_TEST("app.emoji_no_font") {
    if (Skipped()) return;
    const UseEmojiFont font(UseEmojiFont::Kind::None);
    Window off("no_font_off", Text(), "");
    Window on("no_font_on", Text(), "ui.colorEmoji=true\n");
    CHECK(on.RunUntil([&] { return !on.app->Window().ColorEmoji() && on.app->Window().PreviewSettled(); }));
    StatusKind kind = StatusKind::Info;
    CHECK(on.app->Window().ShownStatus(&kind).find("emoji font") != std::string::npos);
    CHECK(kind == StatusKind::Warning);
    CHECK(on.Panes() == off.Panes());
    // Nothing to say without an emoji.
    Window plain("no_font_plain", "Plain text.\n", "ui.colorEmoji=true\n");
    CHECK(plain.app->Window().ColorEmoji());
    CHECK(plain.app->Window().ShownStatus().find("emoji font") == std::string::npos);
}
