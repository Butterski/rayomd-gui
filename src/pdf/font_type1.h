// SPDX-License-Identifier: Apache-2.0
// Type 1 font programs (Adobe Type 1 Font Format, 1990), as a PDF's FontFile or a PFB file: the encoding
// in the clear text, the charstrings behind eexec, and their outlines without hints. After RayoPDF's
// src/text/type1.cpp and src/text/outline.cpp (commit 90736c6), which have the same authors.
// Every read is bounds-checked: font programs are untrusted.
#pragma once

#include "gfx/geometry.h"
#include "gfx/path.h"
#include "pdf/encodings.h"
#include "text/glyphsource.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rgui::pdf {

class Type1Outlines final : public text::GlyphSource {
public:
    Type1Outlines() = default;
    // Names are views of its own bytes.
    Type1Outlines(const Type1Outlines&) = delete;
    Type1Outlines& operator=(const Type1Outlines&) = delete;

    // Reads the program in `data`, which must stay while this is used; once. False when it has no glyphs or `work`
    // ran out.
    bool Open(std::string_view data, PageWork& work);

    // Glyphs are numbered from 1 on in the order of the program; 0 is none.
    uint16_t GlyphCount() const { return static_cast<uint16_t>(glyphs_.size()); }
    std::string_view NameOf(uint16_t glyph) const { return glyphs_[glyph].name; }
    // The name that the program's own encoding gives `code`; empty for none.
    std::string_view Encoding(uint8_t code) const { return encoding_[code]; }
    // The advance in the font's units; false for a malformed glyph.
    bool Advance(uint16_t glyph, double& width, gfx::WorkBudget* budget = nullptr) const;
    // What it holds beside `data`, itself not counted.
    size_t TableBytes() const {
        return private_.capacity() + glyphs_.capacity() * sizeof(Glyph) + subrs_.capacity() * sizeof(std::string_view);
    }

    uint32_t SourceId() const override { return id_; }
    bool GlyphPath(uint16_t glyph, gfx::Path& out, gfx::WorkBudget* budget = nullptr) const override;
    gfx::Matrix UnitsToEm(uint16_t) const override { return matrix_; }

private:
    friend class Type1Interpreter;
    struct Glyph {
        std::string_view name;
        std::string_view code;  // a charstring, encrypted
    };

    void ReadClearText(std::string_view text);
    void ReadPrivate();

    std::string private_;                  // what was behind eexec
    std::vector<Glyph> glyphs_;            // the first is empty
    std::vector<std::string_view> subrs_;  // charstrings by number
    std::string_view encoding_[256];
    uint16_t standard_[256] = {};          // the glyphs by the codes of the Standard encoding, for accented letters
    int skip_ = 4;                         // the random bytes before each charstring; -1: they are not encrypted
    int otherMasters_ = 0;                 // of a multiple master font, whose own shape is a blend of them all
    double weights_[15] = {};              // how much each but the first counts
    gfx::Matrix matrix_{0.001, 0, 0, 0.001, 0, 0};
    uint32_t id_ = 0;
};

} // namespace rgui::pdf
