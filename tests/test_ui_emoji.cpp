// SPDX-License-Identifier: Apache-2.0
#include "emoji_font.h"
#include "headless_platform.h"
#include "runner.h"

#include "text/emoji.h"
#include "ui/displaylist.h"
#include "ui/emojipictures.h"
#include "ui/texteditor.h"
#include "ui/textwrap.h"

#include <algorithm>
#include <random>
#include <string>
#include <string_view>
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

} // namespace

RGUI_TEST("ui.emoji_wrap") {
    std::vector<uint32_t> breaks;
    const auto text = [](std::initializer_list<std::string_view> parts) {
        std::string all;
        for (const std::string_view part : parts) all += part;
        return all;
    };
    // Each takes the cells of its first character: two, one for a digit's keycap, a flag's letter and U+26A0.
    for (const auto& [emoji, cells] : {std::pair<std::string_view, uint32_t>{test::kRocket, 2}, {test::kCoder, 2}, {test::kThumb, 2},
                                       {test::kKeycap, 1}, {test::kFlag, 1}, {test::kWarning, 1}}) {
        CHECK_EQ(ui::WrapLine(emoji, 80, breaks, true), cells);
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
        const int cells = editor.CaretColumn() - 1;
        const auto click = [&](float col) { return editor.PositionAt(24 + 10 * col, 20); };
        CHECK_EQ(click(1 + 0.4f * static_cast<float>(cells)), size_t(1));
        CHECK_EQ(click(1 + 0.6f * static_cast<float>(cells)), end);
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
            switch (rng() % 6) {
            case 0: editor.HandleKey(Key::Backspace, 0, nullptr); break;
            case 1: editor.HandleKey(Key::Delete, 0, nullptr); break;
            case 2: editor.Undo(); break;
            case 3: editor.HandleKey(Key::Left, kModShift, nullptr); editor.PasteText(pieces[rng() % 20]); break;
            default: editor.HandleText(pieces[rng() % 20]); break;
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
