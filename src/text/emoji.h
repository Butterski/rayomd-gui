// SPDX-License-Identifier: Apache-2.0
// Emoji in the colours of the system's emoji font, in the app's own text. Which characters are an emoji, and which of
// them make one picture, is the engine's to say (core/emoji.h), and so is what may be drawn of a font (core/color_font.h).
#pragma once

#include "gfx/surface.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

namespace rgui::text {

// The bytes the engine looks at to find an emoji's end, at most; its longest have 35.
constexpr size_t kEmojiWindow = 128;

// The cells an emoji takes in text of a fixed width, whatever its characters take as text: its picture is about a square.
constexpr int kEmojiCells = 2;

// EmojiLength where one may begin.
size_t EmojiLengthAt(std::string_view text, size_t at);

// The bytes of the emoji that begins at text[at], all of a sequence (a skin tone, joined ones, a flag, a keycap); 0 for
// any other text. It reads no more than kEmojiWindow bytes. No font is asked.
inline size_t EmojiLength(std::string_view text, size_t at) {
    const unsigned char first = static_cast<unsigned char>(text[at]);
    // Of ASCII at most a keycap begins one, with a mark behind it; then only U+00A9 and U+00AE, U+2000 to U+3FFF and what
    // is past U+FFFF.
    if (first < 0x80) {
        if (at + 1 >= text.size() || static_cast<unsigned char>(text[at + 1]) < 0xE2) return 0;
    } else if (first != 0xC2 && first != 0xE2 && first != 0xE3 && first < 0xF0) {
        return 0;
    }
    return EmojiLengthAt(text, at);
}

// Whether `text` has a byte that some emoji has and most text has not: false where EmojiLength finds none in it. Of text in
// the scripts of Europe, Asia and Africa that is so until it has a sign or a typographer's quote.
bool MayHaveEmoji(std::string_view text);

// The first character of an emoji, to be shown as text where there is no picture of it.
uint32_t FirstCharacter(std::string_view emoji);

// Whether text[at] is inside an emoji, behind its first byte: text[begin, end) then. Goes through `text`, which starts with
// a whole character, up to there.
bool EmojiAround(std::string_view text, size_t at, size_t& begin, size_t& end);

// Draws emoji of the system's emoji font. One thread; none of its functions is for the UI thread: the first to open the font
// reads its file, and a glyph is measured (ColorFont::Look) before it is used.
class EmojiFace {
public:
    // The font RAYOMD_EMOJI_FONT names, else the system's; null for none with colours the engine draws.
    static std::unique_ptr<EmojiFace> Open();
    ~EmojiFace();
    EmojiFace(const EmojiFace&) = delete;
    EmojiFace& operator=(const EmojiFace&) = delete;

    // How far `emoji` (all of EmojiLength) moves the pen, em. 0 for one the font does not have: it stays text.
    float Advance(std::string_view emoji);

    // A picture to be shown as `width` x `height` pixels, which it has unless it is very large.
    struct Picture {
        gfx::Image image;
        int left = 0;       // of its top left corner from the pen on the baseline, whole pixels
        int top = 0;
        int width = 0;
        int height = 0;
        bool inked = false; // some of it has the text's colour
    };
    // Draws `emoji` with `em` pixels to the em. With a `room` it is in the middle of so many pixels from the pen on, and
    // smaller where it is wider. `ink` is the text's colour, opaque, which a font may ask for. False for one the font does not have, and once `cancel` is set, which is looked at between
    // glyphs: a sequence of a damaged font may take seconds.
    bool Draw(std::string_view emoji, float em, float room, Picture& picture, uint32_t ink = 0xFF000000u, const std::atomic<bool>* cancel = nullptr);

private:
    struct Impl;
    explicit EmojiFace(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

} // namespace rgui::text
