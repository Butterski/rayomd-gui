// SPDX-License-Identifier: Apache-2.0
// Fonts with emoji in colour, made byte by byte: no font's data is in the repository. Both kinds have the same characters
// and sequences.
#pragma once

#include "core/color_font.h"

#include <filesystem>
#include <memory>
#include <string>

namespace rgui::test {

// While it lives the system's emoji font is one of these, or none, and after it none. Not while anything draws.
class UseEmojiFont {
public:
    enum class Kind { Layers, Pictures, None };
    explicit UseEmojiFont(Kind kind);
    ~UseEmojiFont();
    UseEmojiFont(const UseEmojiFont&) = delete;
    UseEmojiFont& operator=(const UseEmojiFont&) = delete;

    // The advance of each glyph, em.
    static constexpr float kAdvance = 1.2f;

private:
    std::filesystem::path path_;
    std::unique_ptr<const TinyPdf::Internal::ColorFont> font_;
};

// The file of such a font.
std::string EmojiFontBytes(UseEmojiFont::Kind kind);

// A square of an em's 0.8 by 0.8 on the baseline, 0.1 from the pen, with a triangle on it: red and green, or a rocket's blue
// and green. A font of pictures has red squares.
inline constexpr char kRocket[] = "\xF0\x9F\x9A\x80";
inline constexpr char kCheckMark[] = "\xE2\x9C\x85";
inline constexpr char kWarning[] = "\xE2\x9A\xA0\xEF\xB8\x8F";                                    // U+26A0 is text without U+FE0F
inline constexpr char kKeycap[] = "1\xEF\xB8\x8F\xE2\x83\xA3";                                    // one glyph, a ligature
inline constexpr char kFlag[] = "\xF0\x9F\x87\xB5\xF0\x9F\x87\xB1";                               // the same
inline constexpr char kCoder[] = "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB";                  // the same
inline constexpr char kThumb[] = "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD";                              // of two parts: the font has no such sequence
inline constexpr char kLacking[] = "\xF0\x9F\x90\x8C";                                            // not in the font
inline constexpr char kInked[] = "\xF0\x9F\x91\xA4";                                              // its square has the text's colour; of layers only
inline constexpr const char* kAllEmoji[] = {kRocket, kCheckMark, kWarning, kKeycap, kFlag, kCoder, kThumb, kLacking};

} // namespace rgui::test
