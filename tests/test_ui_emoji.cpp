// SPDX-License-Identifier: Apache-2.0
#include "emoji_font.h"
#include "headless_platform.h"
#include "runner.h"

#include "text/emoji.h"
#include "text/fontindex.h"
#include "ui/displaylist.h"
#include "ui/emojipictures.h"
#include "ui/texteditor.h"
#include "ui/textwrap.h"
#include "ui/theme.h"
#include "ui/tokens.h"
#include "ui/ui.h"
#include "ui/widgets.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace rgui;
using test::UseEmojiFont;

namespace {

constexpr std::string_view kE[] = {test::kRocket, test::kWarning, test::kKeycap, test::kFlag, test::kCoder, test::kThumb};

// Columns 10 px wide, rows 20 px high.
void Grid(ui::TextEditor& editor, int cells) { editor.SetLayout(48.0f + 10.0f * static_cast<float>(cells), 16.0f + 200.0f, 10, 20); }

// The rows are those of a full wrap, and neither a row nor the caret is inside an emoji.
bool Whole(const ui::TextEditor& editor) {
    const ui::TextBuffer& buffer = editor.Buffer();
    const ui::WrapLayout& wrap = editor.Wrap();
    const std::string text = buffer.CopyText();
    std::vector<uint32_t> breaks;
    std::vector<bool> inside(text.size() + 1);
    size_t rows = 0;
    for (size_t line = 0; line < buffer.LineCount(); line++) {
        const size_t start = buffer.LineStart(line);
        const std::string_view all = std::string_view(text).substr(start, buffer.LineEnd(line) - start);
        ui::WrapLine(all, wrap.WrapCells(), breaks, true);
        if (wrap.RowsOf(line) != breaks.size() + 1) return false;
        for (size_t r = 0; r < breaks.size(); r++) {
            if (wrap.RowEnd(buffer, line, r) != start + breaks[r]) return false;
        }
        rows += breaks.size() + 1;
        // The emoji from the line's start on.
        for (size_t at = 0; at < all.size();) {
            const size_t length = std::max<size_t>(text::EmojiLength(all, at), 1);
            for (size_t i = 1; i < length; i++) inside[start + at + i] = true;
            at += length;
        }
        for (const uint32_t at : breaks) {
            if (inside[start + at]) return false;
        }
    }
    return rows == wrap.RowCount() && !inside[editor.Caret()] && !inside[editor.Anchor()];
}

// A Context that draws emoji of the font made here among letters of DejaVu Sans Mono, 800 x 600.
struct Stage {
    text::FontIndex index;
    text::FontSet fonts;
    const UseEmojiFont font{UseEmojiFont::Kind::Layers};
    test::HeadlessPlatform platform;
    ui::EmojiPictures pictures{[this](std::function<void()> task) { platform.PostToUi(std::move(task)); }, [] {}, [] { CHECK(false); }};
    const ui::Tokens tokens = ui::BuildTokens(ui::BundledPalette(*ui::FindBundledTheme("tokyo-night")), ui::TokenSources{});
    ui::Context ctx;
    double now = 1000;
    ui::FrameOutput out;

    Stage() {
        index.SetDirectories({"/usr/share/fonts"});
        ctx.SetTokens(&tokens);
        ctx.SetEmoji(&pictures);
    }
    bool Ready(const char* test) {
        if (fonts.Load(index, {"DejaVu Sans Mono"}, {"DejaVu Sans"})) {
            ctx.SetFonts(&fonts);
            return true;
        }
        std::printf("skip %s: DejaVu Sans Mono not installed\n", test);
        return false;
    }
    // A frame of what `draw` draws; whether all its pictures are there.
    template <class Draw>
    bool Frame(Draw&& draw) {
        pictures.BeginFrame();
        ctx.BeginFrame(800, 600, 1.0, now += 16);
        draw();
        out = ctx.EndFrame();
        pictures.EndFrame();
        return pictures.Settled();
    }
    template <class Draw>
    void Settle(Draw&& draw) {
        CHECK(platform.PumpUntil([&] { return Frame(draw); }, 10000));
    }
    std::vector<gfx::RectF> Images() const {
        std::vector<gfx::RectF> images;
        for (const ui::Command& c : out.displayList->Commands()) {
            if (c.type == ui::CommandType::Image) images.push_back(c.rect);
        }
        return images;
    }
    // Glyphs of a colour with their pen at `x`.
    int Letters(float x, uint32_t color) const {
        int letters = 0;
        for (const ui::Command& c : out.displayList->Commands()) {
            if (c.type != ui::CommandType::Glyphs || c.color != color) continue;
            const ui::GlyphInstance* const glyphs = out.displayList->GlyphArena().data() + c.glyphBegin;
            for (uint32_t i = 0; i < c.glyphCount; i++) letters += std::abs(glyphs[i].x - x) < 0.01f;
        }
        return letters;
    }
};

} // namespace

RGUI_TEST("ui.emoji_wrap") {
    std::vector<uint32_t> breaks;
    const auto text = [](std::initializer_list<std::string_view> parts) {
        std::string all;
        for (const std::string_view part : parts) all += part;
        return all;
    };
    for (const std::string_view emoji : kE) {
        // Two cells, whatever its characters take: a digit's keycap, a flag's letters and U+26A0 as well.
        CHECK_EQ(ui::WrapLine(emoji, 80, breaks, true), 2u);
        const std::string row = text({"ab", emoji, "c"});
        CHECK_EQ(ui::WrapLine(row, 5, breaks, true), 5u);
        CHECK(breaks.empty());
        ui::WrapLine(row, 3, breaks, true);
        CHECK(breaks == (std::vector<uint32_t>{2}));
        // The cells of a line that wraps are those of its rows together.
        CHECK_EQ(ui::WrapLine(text({emoji, emoji, emoji}), 4, breaks, true), 6u);
        CHECK(breaks == (std::vector<uint32_t>{static_cast<uint32_t>(2 * emoji.size())}));
    }
    CHECK_EQ(ui::WrapLine(test::kCoder, 80, breaks), 4u);   // without: as its characters
    // Whole to the next row, and in a row of its own where even that is too narrow.
    const std::string line = text({"ab", test::kCoder, "c", test::kCoder});
    ui::WrapLine(line, 3, breaks, true);
    CHECK(breaks == (std::vector<uint32_t>{2, 14}));
    ui::WrapLine(text({test::kCoder, test::kCoder}), 1, breaks, true);
    CHECK(breaks == (std::vector<uint32_t>{11}));
    // A row's bytes end between them.
    std::string many;
    while (many.size() < 3 * ui::kMaxRowBytes) many += test::kCoder;
    ui::WrapLine(many, 1 << 20, breaks, true);
    CHECK_EQ(breaks.size(), size_t(2));
    for (const uint32_t at : breaks) CHECK_EQ(at % 11, 0u);
}

// The columns of a line with emoji and behind them, by the caret, the pointer and the arrows, and of the next row's.
RGUI_TEST("ui.emoji_columns") {
    ui::TextEditor editor;
    editor.SetEmoji(true);
    Grid(editor, 20);
    for (const std::string_view emoji : kE) {
        const std::string line = "x" + std::string(emoji) + "y" + std::string(emoji) + "z\tw";
        const size_t e = emoji.size();
        editor.SetText(line + "\n0123456789ab");
        // Of each place its column: the tab goes to a multiple of four behind them.
        const std::pair<size_t, int> places[] = {{0, 0}, {1, 1}, {1 + e, 3}, {2 + e, 4}, {2 + 2 * e, 6}, {3 + 2 * e, 7}, {4 + 2 * e, 8}, {5 + 2 * e, 9}};
        for (const auto& [at, column] : places) {
            editor.Select(at, at);
            CHECK_EQ(editor.CaretColumn(), column);
            CHECK_EQ(editor.PositionAt(24 + 10 * static_cast<float>(column) + 1, 20), at);
            editor.HandleKey(Key::Down, 0, nullptr);
            CHECK_EQ(editor.Caret(), line.size() + 1 + static_cast<size_t>(column));
            editor.HandleKey(Key::Up, 0, nullptr);
            CHECK_EQ(editor.Caret(), at);
        }
    }
    // The column the arrows keep is not that of before the switch.
    editor.SetEmoji(false);
    editor.SetText(std::string("0123456\nx") + test::kWarning + "\n0123456");
    editor.Select(9 + std::string_view(test::kWarning).size(), 9 + std::string_view(test::kWarning).size());
    editor.HandleKey(Key::Up, 0, nullptr);
    editor.HandleKey(Key::Down, 0, nullptr);
    CHECK_EQ(editor.CaretColumn(), 2);
    editor.SetEmoji(true);
    editor.HandleKey(Key::Up, 0, nullptr);
    CHECK_EQ(editor.Caret(), size_t(3));
}

// The switch turned with the caret at each character of an emoji, and with a selection that ends there.
RGUI_TEST("ui.emoji_switched") {
    for (const std::string_view emoji : kE) {
        const std::string text = "ab" + std::string(emoji) + "cd " + std::string(emoji) + std::string(emoji);
        const size_t end = 2 + emoji.size();
        for (size_t at = 2; at <= end; at++) {
            if (at < end && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80) continue;
            ui::TextEditor editor;
            Grid(editor, 5);
            editor.SetText(text);
            editor.Select(at, at);
            CHECK_EQ(editor.Caret(), at);
            const int before = editor.CaretColumn();
            const size_t rows = editor.Wrap().RowCount();
            editor.SetEmoji(true);
            CHECK_EQ(editor.Caret(), at == 2 ? at : end);
            CHECK_EQ(editor.CaretColumn(), at == 2 ? 2 : 4);
            CHECK(Whole(editor));
            editor.SetEmoji(false);
            CHECK_EQ(editor.Wrap().RowCount(), rows);
            if (at == 2 || at == end) CHECK_EQ(editor.CaretColumn(), before);
            editor.Select(0, at);
            editor.SetEmoji(true);
            CHECK_EQ(editor.SelectedText(), text.substr(0, at == 2 ? at : end));
            editor.HandleText("!");
            CHECK_EQ(editor.CopyText(), "!" + text.substr(at == 2 ? at : end));
            CHECK(Whole(editor));
        }
    }
}

// What a frame has: a picture within its two cells, the selection behind both, and the letter after them.
RGUI_TEST("ui.emoji_drawn") {
    Stage stage;
    if (!stage.Ready("ui.emoji_drawn")) return;
    ui::TextEditor editor;
    editor.SetEmoji(true);
    const uint32_t ink = stage.tokens.colors.text.Premultiplied(), selection = stage.tokens.colors.selection.Premultiplied();
    const auto draw = [&] { editor.Frame(stage.ctx, {0, 0, 800, 600}); };
    for (const std::string_view emoji : kE) {
        editor.SetText("a" + std::string(emoji) + "b");
        editor.Select(1, 1 + emoji.size());
        stage.Settle(draw);
        const float column = editor.ColumnWidth(), left = 24 + column, right = left + 2 * column;
        const std::vector<gfx::RectF> images = stage.Images();
        CHECK_EQ(images.size(), size_t(1));
        for (const gfx::RectF& image : images) CHECK(image.x >= left - 1 && image.Right() <= right + 1 && image.w > column);
        CHECK_EQ(stage.Letters(right, ink), 1);
        int behind = 0;
        for (const ui::Command& c : stage.out.displayList->Commands()) {
            if (c.type != ui::CommandType::Rect || c.color != selection) continue;
            behind++;
            CHECK_NEAR(c.rect.x, left, 1.0);
            CHECK_NEAR(c.rect.Right(), right, 1.0);
        }
        CHECK_EQ(behind, 1);
    }
    // One the font lacks: its first character in the middle of the two cells.
    editor.SetText("a" + std::string(test::kLacking) + "b");
    stage.Settle(draw);
    const text::FontSet::Resolved shown = stage.fonts.Resolve(text::FirstCharacter(test::kLacking), false);
    const float column = editor.ColumnWidth(), size = ui::TextEditor::FontSize(stage.ctx, editor.ZoomIndex());
    CHECK(stage.Images().empty());
    CHECK_EQ(stage.Letters(24 + 2 * column - text::GlyphAdvance(*shown.face, shown.glyph, size) / 2, ink), 1);
    CHECK_EQ(stage.Letters(24 + 3 * column, ink), 1);
}

// The input method's text, not in the document yet, has emoji as the document will have them.
RGUI_TEST("ui.emoji_preedit") {
    Stage stage;
    if (!stage.Ready("ui.emoji_preedit")) return;
    ui::TextEditor editor;
    editor.SetEmoji(true);
    const uint32_t ink = stage.tokens.colors.text.Premultiplied();
    const auto draw = [&] {
        editor.Frame(stage.ctx, {0, 0, 800, 600});
        stage.ctx.SetFocus(editor.WidgetId());
    };
    for (const std::string_view emoji : kE) {
        editor.SetText("ab");
        editor.Select(1, 1);
        stage.Frame(draw);
        // The input method's caret behind the emoji, or within it, which is shown behind it too.
        size_t inside = 1;
        while (inside < emoji.size() && (static_cast<unsigned char>(emoji[inside]) & 0xC0) == 0x80) inside++;
        for (const size_t cursor : {1 + inside, 1 + emoji.size()}) {
            InputEvent event;
            event.type = InputEvent::Type::Preedit;
            event.text = "x" + std::string(emoji) + "y";
            event.preeditCursor = static_cast<int>(cursor);
            stage.ctx.AddEvent(event, stage.now);
            stage.Settle(draw);
            const float column = editor.ColumnWidth();
            const auto at = [&](int col) { return 24 + static_cast<float>(col) * column; };
            const std::vector<gfx::RectF> images = stage.Images();
            CHECK_EQ(images.size(), size_t(1));
            for (const gfx::RectF& image : images) CHECK(image.x >= at(2) - 1 && image.Right() <= at(4) + 1);
            // a, x, the emoji, y, b.
            CHECK(stage.Letters(at(1), ink) == 1 && stage.Letters(at(4), ink) == 1 && stage.Letters(at(5), ink) == 1);
            int carets = 0;
            for (const ui::Command& c : stage.out.displayList->Commands()) {
                carets += c.type == ui::CommandType::Rect && c.color == stage.tokens.colors.caret.Premultiplied() && c.rect.w == 1 && std::abs(c.rect.x - at(4)) <= 1;
            }
            CHECK_EQ(carets, 1);
            CHECK_EQ(editor.CopyText(), std::string("ab"));
        }
    }
}

RGUI_TEST("ui.emoji_caret") {
    ui::TextEditor editor;
    editor.SetEmoji(true);
    Grid(editor, 20);
    for (const std::string_view emoji : kE) {
        const std::string text = "a" + std::string(emoji) + std::string(emoji) + "b";
        const size_t end = 1 + emoji.size(), next = end + emoji.size();
        editor.SetText(text);
        editor.Select(1, 1);
        editor.HandleKey(Key::Right, 0, nullptr);
        CHECK_EQ(editor.Caret(), end);
        editor.HandleKey(Key::Right, kModShift, nullptr);
        CHECK_EQ(editor.SelectedText(), std::string(emoji));
        editor.HandleKey(Key::Left, kModShift, nullptr);
        editor.HandleKey(Key::Left, 0, nullptr);
        CHECK_EQ(editor.Caret(), size_t(1));
        // What is set from outside goes out of an emoji: the caret to its end, a selection around it.
        editor.Select(end + 1, end + 1);
        CHECK_EQ(editor.Caret(), next);
        editor.Select(2, end + 1);
        CHECK(editor.SelectionStart() == 1 && editor.SelectionEnd() == next);
        editor.Select(end + 1, 2);
        CHECK(editor.SelectionStart() == 1 && editor.SelectionEnd() == next && editor.Caret() == 1);
        // A click before or behind its middle.
        editor.Select(end, end);
        CHECK_EQ(editor.CaretColumn(), 3);
        const auto click = [&](float col) { return editor.PositionAt(24 + 10 * col, 20); };
        CHECK_EQ(click(1.9f), size_t(1));
        CHECK_EQ(click(2.1f), end);
        // Deleted whole, and back at once.
        editor.HandleKey(Key::Backspace, 0, nullptr);
        CHECK_EQ(editor.CopyText(), "a" + std::string(emoji) + "b");
        editor.HandleKey(Key::Delete, 0, nullptr);
        CHECK_EQ(editor.CopyText(), std::string("ab"));
        editor.Undo();
        editor.Undo();
        CHECK_EQ(editor.CopyText(), text);
        // Words do not end in it.
        editor.Select(0, 0);
        editor.HandleKey(Key::Right, kModCtrl, nullptr);
        CHECK(editor.Caret() == text.size());
        editor.HandleKey(Key::Left, kModCtrl, nullptr);
        CHECK(editor.Caret() == 0);
    }
    // A double click takes the whole keycap, whose first character is no letter.
    editor.SetText("a #\xEF\xB8\x8F\xE2\x83\xA3 b");
    editor.PointerDown(24 + 22, 20, 2, false);
    editor.PointerUp();
    CHECK_EQ(editor.SelectedText(), std::string("#\xEF\xB8\x8F\xE2\x83\xA3"));
    // Typed one after the other, a sequence closes around the caret; a joiner put between two makes them one.
    editor.SetText("");
    editor.HandleText("\xF0\x9F\x91\xA9");
    editor.HandleText("\xE2\x80\x8D");
    editor.HandleText("\xF0\x9F\x92\xBB");
    CHECK_EQ(editor.CaretColumn(), 2);
    editor.SetText("\xF0\x9F\x91\xA9\xF0\x9F\x92\xBB");
    CHECK_EQ(editor.Wrap().Emoji(), true);
    editor.Select(4, 4);
    editor.HandleText("\xE2\x80\x8D");
    CHECK_EQ(editor.Caret(), size_t(11));
    // Off again: as its characters.
    editor.SetEmoji(false);
    CHECK_EQ(editor.CaretColumn(), 4);
    editor.HandleKey(Key::Left, 0, nullptr);
    CHECK_EQ(editor.Caret(), size_t(7));
}

// Undo and Redo set places from before the switch, and those of a caller: they go out of an emoji too.
RGUI_TEST("ui.emoji_undo") {
    const std::string text = std::string("a") + test::kCoder + "b";
    ui::TextEditor editor;
    Grid(editor, 20);
    editor.SetText(text);
    editor.Select(5, 5);                    // between the woman and the joiner
    editor.HandleText("x");
    editor.SetEmoji(true);
    editor.Undo();
    CHECK(Whole(editor));
    editor.HandleKey(Key::Backspace, 0, nullptr);
    CHECK_EQ(editor.CopyText(), std::string("ab"));

    editor.SetText("a");
    editor.ReplaceAll({{1, 0, std::string(test::kCoder) + "b"}}, 5, 5);
    editor.Undo();
    editor.Redo();
    CHECK_EQ(editor.CopyText(), text);
    CHECK(Whole(editor));
}

// Random edits with the parts of emoji among them: rows as a full wrap has them, however an edit joins and parts emoji.
RGUI_TEST("ui.emoji_random_edits") {
    std::mt19937 rng(31);
    const std::string_view pieces[] = {"a", " ", "word ", "1", "\xE4\xB8\xAD", "\xE2\x80\x8D", "\xEF\xB8\x8F", "\xEF\xB8\x8E", "\xE2\x83\xA3", "\xF0\x9F\x87\xB5",
        "\xF0\x9F\x87\xB1", "\xF0\x9F\x91\xA9", "\xF0\x9F\x92\xBB", "\xF0\x9F\x8F\xBD", "\xE2\x9D\xA4", "\n", test::kCoder, test::kFlag, test::kKeycap, test::kThumb};
    for (int round = 0; round < 24; round++) {
        ui::TextEditor editor;
        editor.SetEmoji(true);
        Grid(editor, 1 + static_cast<int>(rng() % (round % 2 ? 4 : 24)));
        std::string text;
        while (text.size() < 1500) text += pieces[rng() % 20];
        editor.SetText(text);
        bool ok = Whole(editor);
        for (int i = 0; i < 300 && ok; i++) {
            if (round % 3 == 0) editor.SetWrapEditBudget(rng() % 40);
            const size_t size = editor.Buffer().Size(), a = rng() % (size + 1);
            // Places are the starts of characters.
            size_t from = a;
            while (from > 0 && from < size && (static_cast<unsigned char>(editor.Buffer().At(from)) & 0xC0) == 0x80) from--;
            editor.Select(from, from);
            const std::string_view piece = pieces[rng() % 20];
            switch (rng() % 9) {
            case 0: editor.HandleKey(Key::Backspace, 0, nullptr); break;
            case 1: editor.HandleKey(Key::Delete, 0, nullptr); break;
            case 2: editor.Undo(); break;
            case 3: editor.Redo(); break;
            case 4: editor.HandleKey(Key::Left, kModShift, nullptr); editor.PasteText(piece); break;
            case 5: editor.ReplaceAll({{from, 0, std::string(piece)}}, from, from); break;
            case 6:
                // An edit with the switch off, at a place that is none with it on.
                editor.SetEmoji(false);
                editor.Select(from, from);
                editor.HandleText(piece);
                editor.SetEmoji(true);
                break;
            default: editor.HandleText(piece); break;
            }
            while (editor.SettleWrap(rng() % 256)) {}
            ok = Whole(editor);
            if (!ok) std::printf("ui.emoji_random_edits: round %d, edit %d\n", round, i);
        }
        CHECK(ok);
    }
}

RGUI_TEST("ui.emoji_pictures") {
    const UseEmojiFont font(UseEmojiFont::Kind::Layers);
    test::HeadlessPlatform platform;
    int ready = 0, missing = 0;
    ui::EmojiPictures pictures([&](std::function<void()> task) { platform.PostToUi(std::move(task)); }, [&] { ready++; }, [&] { missing++; });
    ui::DisplayList list;
    bool drawn[4] = {};
    const auto frame = [&] {
        pictures.BeginFrame();
        list.Reset(400, 200, 1.0);
        drawn[0] = pictures.Draw(list, test::kRocket, 10.4f, 99.6f, 20, 0, 0xFF000000u);
        drawn[1] = pictures.Draw(list, test::kRocket, 50, 100, 20, 0, 0x66000000u);
        drawn[2] = pictures.Draw(list, test::kRocket, 100, 100, 20, 12, 0xFF000000u);
        drawn[3] = pictures.Draw(list, test::kLacking, 150, 100, 20, 24, 0xFF000000u);
        pictures.EndFrame();
    };
    frame();
    // Nothing yet, and nothing in its place.
    CHECK(list.Commands().empty() && !pictures.Settled());
    CHECK(drawn[0] && drawn[3]);
    CHECK(platform.PumpUntil([&] {
        frame();
        return pictures.Settled();
    }, 10000));
    CHECK(ready > 0);
    CHECK_EQ(list.Commands().size(), size_t(3));
    CHECK(drawn[0] && drawn[1] && drawn[2] && !drawn[3]);   // the last is text: the font lacks it
    const std::vector<ui::Command>& commands = list.Commands();
    CHECK(commands[0].image == commands[1].image && commands[0].image != commands[2].image);
    CHECK(commands[0].rect.x == 12 && commands[0].rect.y == 84 && commands[0].rect.w == 16 && commands[0].rect.h == 16);
    CHECK_EQ(commands[1].opacity, uint8_t(0x66));
    CHECK(commands[2].rect.w < 9);
    CHECK_EQ(missing, 0);

    // What is no longer shown goes once there is more than the budget; what is shown stays.
    size_t most = 0;
    for (int size = 700; size > 600; size -= 2) {
        const auto large = [&] {
            pictures.BeginFrame();
            list.Reset(400, 200, 1.0);
            pictures.Draw(list, test::kRocket, 0, 100, static_cast<float>(size), 0, 0xFF000000u);
            pictures.EndFrame();
            most = std::max(most, pictures.Bytes());
        };
        large();
        CHECK(platform.PumpUntil([&] {
            large();
            return pictures.Settled();
        }, 10000));
        CHECK_EQ(list.Commands().size(), size_t(1));
    }
    CHECK(most > ui::EmojiPictures::kBudget - (size_t(4) << 20) && most <= ui::EmojiPictures::kBudget);
}

RGUI_TEST("ui.emoji_pictures_no_font") {
    const UseEmojiFont font(UseEmojiFont::Kind::None);
    test::HeadlessPlatform platform;
    int ready = 0, missing = 0;
    {
        ui::EmojiPictures pictures([&](std::function<void()> task) { platform.PostToUi(std::move(task)); }, [&] { ready++; }, [&] { missing++; });
        ui::DisplayList list;
        for (int i = 0; i < 3; i++) {
            pictures.BeginFrame();
            pictures.Draw(list, test::kRocket, 0, 0, 20, 0, 0xFF000000u);
            pictures.EndFrame();
            platform.PumpUntil([&] { return missing > 0; }, 10000);
        }
        CHECK(missing == 1 && ready == 0);
        pictures.BeginFrame();
    }
    platform.Pump();   // tasks of one that is gone do nothing
}

// One that has the text's colour has a picture for each, any other one for all.
RGUI_TEST("ui.emoji_pictures_inked") {
    const UseEmojiFont font(UseEmojiFont::Kind::Layers);
    test::HeadlessPlatform platform;
    ui::EmojiPictures pictures([&](std::function<void()> task) { platform.PostToUi(std::move(task)); }, [] {}, [] { CHECK(false); });
    ui::DisplayList list;
    const auto show = [&](std::vector<uint32_t> colors) {
        CHECK(platform.PumpUntil([&] {
            pictures.BeginFrame();
            list.Reset(400, 200, 1.0);
            for (const char* const emoji : {test::kInked, test::kRocket}) {
                for (const uint32_t color : colors) CHECK(pictures.Draw(list, emoji, 0, 100, 20, 0, color));
            }
            pictures.EndFrame();
            return pictures.Settled();
        }, 10000));
        CHECK_EQ(list.Commands().size(), 2 * colors.size());
    };
    const auto edge = [&](size_t command) { return list.Commands()[command].image->pixels[16 * 8 + 1]; };   // of the square
    const uint32_t light = 0xFFC0CAF5u, orange = 0xFFFF9E64u;
    show({light, orange, 0x80804F32u, light});      // the third at half, premultiplied
    CHECK_EQ(edge(0), light);
    CHECK_EQ(edge(1), orange);
    CHECK_EQ(edge(2), 0xFFFF9D64u);
    CHECK_EQ(list.Commands()[2].opacity, uint8_t(0x80));
    CHECK(list.Commands()[3].image == list.Commands()[0].image);
    for (size_t i = 5; i < 8; i++) CHECK(list.Commands()[i].image == list.Commands()[4].image);
    CHECK_EQ(edge(4), 0xFF0000FFu);
    // A colour that comes later, and one that was there.
    show({0xFF00FFFFu, light});
    CHECK_EQ(edge(0), 0xFF00FFFFu);
    CHECK_EQ(edge(1), light);
}

// A frame that no longer shows an emoji does not have it drawn.
RGUI_TEST("ui.emoji_pictures_scrolled_by") {
    const UseEmojiFont font(UseEmojiFont::Kind::Layers);
    test::HeadlessPlatform platform;
    // The thread that draws is held when it tells of its first picture.
    std::atomic<bool> told{false}, held{true};
    ui::EmojiPictures pictures(
        [&](std::function<void()> task) {
            told = true;
            while (held) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            platform.PostToUi(std::move(task));
        },
        [] {}, [] { CHECK(false); });
    ui::DisplayList list;
    const auto frame = [&](int first, int last) {
        pictures.BeginFrame();
        list.Reset(400, 400, 1.0);
        for (int size = first; size < last; size++) pictures.Draw(list, test::kRocket, 0, 200, static_cast<float>(size), 0, 0xFF000000u);
        pictures.EndFrame();
        return pictures.Settled();
    };
    frame(20, 60);
    CHECK(platform.PumpUntil([&] { return told.load(); }, 10000));
    frame(100, 101);
    held = false;
    CHECK(platform.PumpUntil([&] { return frame(100, 101); }, 10000));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));   // time for others, were there any
    frame(20, 60);
    CHECK_EQ(list.Commands().size(), size_t(1));
}

// Labels and fields: an emoji is two letters wide, one step of the caret, and whole where text wraps.
RGUI_TEST("ui.emoji_field") {
    Stage stage;
    if (!stage.Ready("ui.emoji_field")) return;
    ui::Context& ctx = stage.ctx;
    const float letter = ctx.TextWidth("M", 14);
    for (const std::string_view emoji : kE) {
        CHECK_NEAR(ctx.TextWidth(emoji, 14), 2 * letter, 0.01);
        const std::string three = std::string(emoji) + std::string(emoji) + std::string(emoji);
        const auto lines = ui::WrapText(ctx, three, 14, 3 * letter);
        CHECK_EQ(lines.size(), size_t(3));
        for (const std::string_view line : lines) CHECK_EQ(line, emoji);
    }
    // What was shaped for pictures is forgotten with the switch, and the other way round.
    const float asText = text::ShapeRun(test::kRocket, stage.fonts, 14).advance;
    CHECK(std::abs(asText - 2 * letter) > 1);
    ctx.SetEmoji(nullptr);
    CHECK_NEAR(ctx.TextWidth(test::kRocket, 14), asText, 0.01);
    ctx.SetEmoji(&stage.pictures);
    CHECK_NEAR(ctx.TextWidth(test::kRocket, 14), 2 * letter, 0.01);

    std::string field;
    const auto draw = [&] {
        ctx.SetFocus(ctx.MakeId("name"));
        ui::TextField(ctx, "name", field, {10, 10, 300, 28});
    };
    const auto keys = [&](std::initializer_list<Key> pressed) {
        for (const Key key : pressed) {
            InputEvent e;
            e.type = InputEvent::Type::KeyDown;
            e.key = key;
            ctx.AddEvent(e, stage.now);
            stage.Frame(draw);
        }
    };
    for (const std::string_view emoji : kE) {
        const std::string one(emoji);
        field = "a" + one + one + "b";
        keys({Key::Home, Key::Right, Key::Right, Key::Delete});   // behind the first
        CHECK_EQ(field, "a" + one + "b");
        keys({Key::Backspace});
        CHECK_EQ(field, std::string("ab"));
        field = "a" + one + one + "b";
        keys({Key::End, Key::Left, Key::Left, Key::Backspace});
        CHECK_EQ(field, "a" + one + "b");
    }
    // A letter taken out from between the woman and the joiner makes them one, which then goes whole.
    const std::string coder = test::kCoder;
    field = "\xF0\x9F\x91\xA9x\xE2\x80\x8D\xF0\x9F\x92\xBB";
    keys({Key::Home, Key::Right, Key::Delete});
    CHECK_EQ(field, coder);
    keys({Key::Backspace});
    CHECK_EQ(field, std::string());
    // A text the program puts there may have an emoji where the caret was.
    field = "ab";
    keys({Key::Home, Key::Right});
    field = coder;
    keys({Key::Backspace});
    CHECK_EQ(field, std::string());
    // Its picture is behind the letter.
    field = "a" + coder;
    stage.Settle(draw);
    CHECK_EQ(stage.Images().size(), size_t(1));
}
