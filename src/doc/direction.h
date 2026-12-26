// SPDX-License-Identifier: Apache-2.0
// Text that runs from the right, alone or among text from the left: the embedding levels of a paragraph's
// characters (the engine's Unicode Bidirectional Algorithm), by which a line's stretches are put in the order they
// are seen in, and the forms that join Arabic letters, those Unicode has as characters of their own. A font without
// such a form shows the letter alone.
#pragma once

#include "core/bidi.h"
#include "doc/fonts.h"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace rgui::doc {

class Direction {
public:
    // Whether `text` has anything that runs from the right; false at once for most text.
    static bool Runs(std::string_view text);

    // Takes a paragraph's text, which begins at `begin` in its chunk's; `fromRight`: the paragraph runs from there.
    void Read(std::string_view text, uint32_t begin, bool fromRight);

    // Of the character that starts at `at` in the chunk's text: its level, odd from the right,
    uint8_t LevelAt(uint32_t at) const { return levels_[at - begin_]; }
    // Settles what `face` shows for the characters of [begin, end), a run's.
    void Show(uint32_t begin, uint32_t end, const Typeface& face);
    // What is shown for the character `cp` at `at`, once that is settled: itself, a form of it, or U+200B, which shows
    // nothing, for a letter in the ligature of the one before it.
    uint32_t Shown(uint32_t cp, uint32_t at) const { return forms_[at - begin_] != 0 ? forms_[at - begin_] : cp; }
    uint8_t Base() const { return base_; }

private:
    TinyPdf::Internal::Bidi bidi_;
    uint32_t begin_ = 0;
    uint8_t base_ = 0;
    std::vector<uint32_t> characters_;   // of the paragraph
    std::vector<uint32_t> places_;       // their first bytes, from begin_
    std::vector<uint8_t> lineLevels_;    // of characters, tabs and what is blank before them as rule L1 has them
    std::vector<uint8_t> levels_;        // by byte
    std::vector<uint32_t> forms_;        // by byte, 0 for a character's own
    std::vector<uint32_t> ligatures_;    // by byte: of a letter that makes one with the letter after or before it, that
};

} // namespace rgui::doc
