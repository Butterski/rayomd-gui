// SPDX-License-Identifier: Apache-2.0
#include "emoji_font.h"
#include "runner.h"

#include "core/emoji.h"
#include "doc/xml.h"
#include "text/emoji.h"

#include <algorithm>
#include <atomic>
#include <random>
#include <string>
#include <string_view>

using namespace rgui;
using test::UseEmojiFont;

namespace {

std::string Utf8(uint32_t cp) {
    std::string out;
    doc::AppendUtf8(out, cp);
    return out;
}

// The colour in the middle of a picture's part from `from` to `to`, shares of its width.
uint32_t Middle(const gfx::Image& image, double from, double to) {
    const int x = static_cast<int>((from + to) / 2 * image.width), y = image.height / 2;
    return image.pixels[static_cast<size_t>(y * image.width + x)];
}

} // namespace

// What EmojiLength passes over at a glance is none to the engine either: every character alone, behind a letter, with the marks
// that make a picture or a keycap of it, and cut off.
RGUI_TEST("text.emoji_length") {
    size_t found = 0, wrong = 0;
    const std::string marks[] = {"", "\xEF\xB8\x8F", "\xEF\xB8\x8E", "\xEF\xB8\x8F\xE2\x83\xA3", "\xE2\x83\xA3", "\xF0\x9F\x8F\xBD", "\xE2\x80\x8D\xF0\x9F\x94\xA5"};
    for (uint32_t cp = 1; cp < 0x110000; cp++) {
        if (cp >= 0xD800 && cp < 0xE000) continue;
        const std::string character = Utf8(cp);
        for (const std::string& mark : marks) {
            const std::string text = character + mark;
            const size_t length = TinyPdf::Internal::EmojiEnd(text, 0);
            found += length != 0;
            wrong += text::EmojiLength(text, 0) != length;
            wrong += length != 0 && !text::MayHaveEmoji(text);
            if (cp >= 0x3000 && cp < 0x1F000) break;
        }
    }
    CHECK(found > 5000);
    CHECK_EQ(wrong, size_t(0));
    for (const std::string_view emoji : test::kAllEmoji) {
        CHECK_EQ(text::EmojiLength(emoji, 0), emoji.size());
        CHECK_EQ(text::EmojiLength("a" + std::string(emoji) + "b", 1), emoji.size());
        CHECK_EQ(text::EmojiLength("a" + std::string(emoji) + "b", 0), size_t(0));
    }
    CHECK_EQ(text::EmojiLength("1", 0), size_t(0));
    CHECK_EQ(text::EmojiLength("\xE2\x9A\xA0", 0), size_t(0));   // text without the selector
    CHECK_EQ(text::FirstCharacter(test::kCoder), 0x1F469u);
    CHECK_EQ(text::FirstCharacter(test::kKeycap), uint32_t('1'));
}

// Each byte at each place of a text says what it says alone, in the vectors and behind them.
RGUI_TEST("text.emoji_may_have") {
    for (int value = 0; value < 256; value++) {
        const char byte = static_cast<char>(value);
        const bool may = value == 0xC2 || value == 0xE2 || value == 0xE3 || value >= 0xEF;
        for (size_t size : {size_t(1), size_t(15), size_t(16), size_t(17), size_t(40)}) {
            for (size_t at = 0; at < size; at++) {
                std::string text(size, 'a');
                text[at] = byte;
                CHECK_EQ(text::MayHaveEmoji(text), may);
            }
        }
    }
    CHECK(!text::MayHaveEmoji(""));
    CHECK(!text::MayHaveEmoji("Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87, \xD0\x96, \xE4\xB8\xAD\xE6\x96\x87, \xED\x95\x9C"));
    CHECK(text::MayHaveEmoji("one \xE2\x80\x9Ctwo\xE2\x80\x9D"));
}

RGUI_TEST("text.emoji_around") {
    // Between other characters, flags beside each other among them, every place is outside or inside of the right one.
    std::mt19937 rng(5);
    const std::string_view others[] = {"a", "1", " ", "\xC4\x85", "\xE4\xB8\xAD", "\xE2\x80\x8D", "\xEF\xB8\x8F"};
    for (int round = 0; round < 200; round++) {
        std::string text;
        for (int i = 0; i < 12; i++) text += rng() % 2 ? std::string_view(test::kAllEmoji[rng() % 8]) : others[rng() % 7];
        for (size_t at = 0; at < text.size();) {
            const size_t length = std::max<size_t>(text::EmojiLength(text, at), 1);
            size_t begin = 0, end = 0;
            CHECK(!text::EmojiAround(text, at, begin, end));
            for (size_t inside = at + 1; inside < at + length; inside++) {
                CHECK(text::EmojiAround(text, inside, begin, end));
                CHECK(begin == at && end == at + length);
            }
            at += length;
        }
    }
}

RGUI_TEST("text.emoji_face") {
    {
        const UseEmojiFont none(UseEmojiFont::Kind::None);
        CHECK(text::EmojiFace::Open() == nullptr);
    }
    for (const UseEmojiFont::Kind kind : {UseEmojiFont::Kind::Layers, UseEmojiFont::Kind::Pictures}) {
        const UseEmojiFont font(kind);
        const auto face = text::EmojiFace::Open();
        CHECK(face != nullptr);
        if (!face) return;
        // A sequence of the font's is one glyph, another one its parts; what it lacks stays text.
        for (const char* const one : {test::kRocket, test::kCheckMark, test::kWarning, test::kKeycap, test::kFlag, test::kCoder}) CHECK_NEAR(face->Advance(one), 1.2, 1e-6);
        CHECK_NEAR(face->Advance(test::kThumb), 2.4, 1e-6);
        CHECK_NEAR(face->Advance(test::kLacking), 0, 0);
        text::EmojiFace::Picture picture;
        CHECK(!face->Draw(test::kLacking, 20, 0, picture));
        CHECK(!face->Draw(test::kRocket, 0, 0, picture));

        // 100 px to the em: the square is at 10, 80 high on the baseline.
        CHECK(face->Draw(test::kRocket, 100, 0, picture));
        CHECK_EQ(picture.left, 10);
        CHECK_EQ(picture.top, -80);
        CHECK_EQ(picture.width, 80);
        CHECK_EQ(picture.height, 80);
        CHECK_EQ(picture.image.width, 80);
        const bool layers = kind == UseEmojiFont::Kind::Layers;
        CHECK_EQ(picture.image.pixels[80 * 40 + 4], layers ? 0xFF0000FFu : 0xFFFF0000u);
        CHECK_EQ(Middle(picture.image, 0, 1), layers ? 0xFF00FF00u : 0xFFFF0000u);
        CHECK(!picture.inked);
        // A layer in the text's colour, below one that has its own.
        CHECK_EQ(face->Draw(test::kInked, 100, 0, picture, 0xFFC0CAF5u), layers);
        if (layers) {
            CHECK(picture.inked);
            CHECK_EQ(picture.image.pixels[80 * 40 + 4], 0xFFC0CAF5u);
            CHECK_EQ(Middle(picture.image, 0, 1), 0xFF00FF00u);
        }

        // With room it stands in the middle, and is made smaller where that is too little.
        CHECK(face->Draw(test::kRocket, 100, 140, picture));
        CHECK_EQ(picture.left, 20);
        CHECK_EQ(picture.width, 80);
        CHECK(face->Draw(test::kRocket, 100, 60, picture));
        CHECK_EQ(picture.left, 5);
        CHECK_EQ(picture.width, 40);
        CHECK_EQ(picture.top, -40);
        // One of two glyphs is one picture with both.
        CHECK(face->Draw(test::kThumb, 100, 0, picture));
        CHECK_EQ(picture.width, 200);
        CHECK_EQ(Middle(picture.image, 0, 0.4), layers ? 0xFF00FF00u : 0xFFFF0000u);
        CHECK_EQ(Middle(picture.image, 0.4, 0.6), 0u);
        CHECK_EQ(Middle(picture.image, 0.6, 1), layers ? 0xFF00FF00u : 0xFFFF0000u);
        const std::atomic<bool> cancel{true};
        CHECK(!face->Draw(test::kRocket, 100, 0, picture, 0xFF000000u, &cancel));
        // A very large one is drawn smaller than it is shown.
        CHECK(face->Draw(test::kRocket, 4000, 0, picture));
        CHECK_EQ(picture.width, 3200);
        CHECK_EQ(picture.image.width, 768);
    }
}

// What the font may take is counted by its glyphs, not by the texts they are in: however many sequences were met, the next
// emoji is a picture still.
RGUI_TEST("text.emoji_face_many") {
    const UseEmojiFont font(UseEmojiFont::Kind::Pictures);      // 100 a glyph, of 16 million
    const auto face = text::EmojiFace::Open();
    CHECK(face != nullptr);
    if (!face) return;
    const std::string_view parts[] = {"\xF0\x9F\x91\xA9", "\xF0\x9F\x92\xBB", "\xF0\x9F\x91\x8D", "\xE2\x9C\x85"};
    size_t text = 0;
    for (int number = 0; number < 1 << 15; number++) {
        std::string joined(parts[number & 3]);
        for (int digit = 2; digit < 16; digit += 2) (joined += "\xE2\x80\x8D") += parts[number >> digit & 3];
        text += face->Advance(joined) <= 0;
    }
    CHECK_EQ(text, size_t(0));
    CHECK_NEAR(face->Advance(test::kRocket), 1.2, 1e-6);
}
