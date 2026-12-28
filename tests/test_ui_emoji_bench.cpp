// SPDX-License-Identifier: Apache-2.0
// bench.emoji: an editor of 1920 x 1080 pixels full of emoji none of which was shown before, in the font RAYOMD_EMOJI_FONT
// names (without it there is nothing to measure): what the frames take on the UI thread until all pictures are there, the time
// that takes, a frame once they are, and one with the emoji as text. Times are the UI thread's processor time but for "until".
#include "emoji_font.h"
#include "headless_platform.h"
#include "runner.h"

#include "core/emoji.h"
#include "doc/xml.h"
#include "gfx/surface.h"
#include "text/emoji.h"
#include "text/fontchoice.h"
#include "text/fontindex.h"
#include "text/glyphcache.h"
#include "ui/compositor.h"
#include "ui/emojipictures.h"
#include "ui/icons.h"
#include "ui/texteditor.h"
#include "ui/theme.h"
#include "ui/tokens.h"
#include "ui/ui.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

using namespace rgui;

namespace {

// The calling thread's processor time, ms.
double ThreadMs() {
#ifdef __linux__
    timespec now{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return static_cast<double>(now.tv_sec) * 1e3 + static_cast<double>(now.tv_nsec) / 1e6;
#else
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}

// Every emoji of one character, and those that take one with two skin tones.
std::string Many(size_t& count) {
    std::string text;
    const auto add = [&](const std::string& emoji) {
        if (text::EmojiLength(emoji, 0) != emoji.size()) return;
        text += emoji;
        count++;
    };
    for (uint32_t cp = 0x1F300; cp < 0x1FB00; cp++) {
        std::string emoji;
        doc::AppendUtf8(emoji, cp);
        add(emoji);
    }
    for (const char* const tone : {"\xF0\x9F\x8F\xBB", "\xF0\x9F\x8F\xBF"}) {
        for (uint32_t cp = 0x1F440; cp < 0x1F650; cp++) {
            std::string emoji;
            doc::AppendUtf8(emoji, cp);
            add(emoji + tone);
        }
    }
    return text;
}

} // namespace

RGUI_TEST("bench.emoji") {
    const char* const path = std::getenv("RAYOMD_EMOJI_FONT");
    text::FontIndex index;
    index.SetDirectories({"/usr/share/fonts"});
    text::FontSet fonts;
    if (path == nullptr || !fonts.Load(index, {"DejaVu Sans Mono"}, {"DejaVu Sans"})) {
        std::printf("skip bench.emoji: RAYOMD_EMOJI_FONT not set\n");
        return;
    }
    const auto font = TinyPdf::Internal::ColorFont::Open(path);
    CHECK(font != nullptr);
    TinyPdf::Internal::SetEmojiFont(font.get());

    size_t count = 0;
    const std::string text = Many(count);
    const ui::Tokens tokens = ui::BuildTokens(ui::BundledPalette(*ui::FindBundledTheme("tokyo-night")), ui::TokenSources{});
    constexpr int kWidth = 1920, kHeight = 1080;
    std::vector<uint32_t> pixels(static_cast<size_t>(kWidth) * kHeight);
    test::HeadlessPlatform platform;
    std::printf("bench.emoji: %zu emoji new to a frame, %dx%d, %s\n", count, kWidth, kHeight, path);
    for (const double scale : {1.0, 2.0}) {
        ui::EmojiPictures pictures([&](std::function<void()> task) { platform.PostToUi(std::move(task)); }, [] {}, [] { CHECK(false); });
        ui::Context ctx;
        ctx.SetFonts(&fonts);
        ctx.SetTokens(&tokens);
        ctx.SetEmoji(&pictures);
        ui::TextEditor editor;
        editor.SetEmoji(true);
        editor.SetText(text);
        ui::Compositor compositor;
        text::GlyphCache glyphs;
        ui::IconCache icons;
        double build = 0, whole = 0, now = 1000;
        const auto frame = [&] {
            const double start = ThreadMs();
            pictures.BeginFrame();
            ctx.BeginFrame(kWidth, kHeight, scale, now += 16);
            editor.Frame(ctx, {0, 0, static_cast<float>(kWidth / scale), static_cast<float>(kHeight / scale)});
            pictures.EndFrame();
            const ui::FrameOutput& out = ctx.EndFrame();
            build = ThreadMs() - start;
            glyphs.BeginFrame();
            compositor.Render(*out.displayList, tokens.colors.windowBackground.Premultiplied(), {pixels.data(), kWidth, kHeight, kWidth}, glyphs, icons);
            whole = ThreadMs() - start;
        };
        frame();   // the document's wrap and the letters are not what is measured
        const auto began = std::chrono::steady_clock::now();
        std::vector<double> builds, wholes;
        while (!pictures.Settled()) {
            platform.WaitForWork(16);
            platform.Pump();
            frame();
            builds.push_back(build);
            wholes.push_back(whole);
        }
        const double until = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
        std::sort(builds.begin(), builds.end());
        std::sort(wholes.begin(), wholes.end());
        const auto still = [&] {
            std::vector<double> times;
            for (int i = 0; i < 50; i++) {
                frame();
                times.push_back(whole);
            }
            std::sort(times.begin(), times.end());
            return times[times.size() / 2];
        };
        const double shown = still(), megabytes = static_cast<double>(pictures.Bytes()) / 1048576;
        ctx.SetEmoji(nullptr);
        editor.SetEmoji(false);
        const double asText = still();
        std::printf("  scale %.0f: %zu frames until all are there, %.0f ms; a frame's build p50 %.2f ms, max %.2f ms, with its raster p50 %.2f ms, max %.2f ms; "
                    "still p50 %.2f ms, as text %.2f ms; %.1f MB\n",
                    scale, builds.size(), until, builds[builds.size() / 2], builds.back(), wholes[wholes.size() / 2], wholes.back(), shown, asText, megabytes);
    }
    TinyPdf::Internal::SetEmojiFont(nullptr);
}
