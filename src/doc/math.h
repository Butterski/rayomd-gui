// SPDX-License-Identifier: Apache-2.0
// Formulas in the EPUB and DOCX views: the engine's own typesetting as glyphs, rules and shapes that the
// compositor draws like text, sharp at any zoom.
#pragma once

#include "doc/fonts.h"
#include "gfx/geometry.h"
#include "text/glyphsource.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rgui::doc {

// One glyph or shape: at (x, y) from the formula's origin on the baseline, y down, `size` points to the em.
struct FormulaGlyph {
    const text::GlyphSource* source = nullptr;
    uint16_t glyph = 0;
    float x = 0;
    float y = 0;
    float size = 0;
};

struct Formula {
    float width = 0;
    float ascent = 0;
    float descent = 0;
    std::vector<FormulaGlyph> glyphs;
    std::vector<gfx::RectF> rules;
};

// Formulas laid out, kept while anything uses them and some time longer. Any thread.
class FormulaCache {
public:
    // Formulas kept that nothing uses any more.
    static constexpr size_t kKept = 4096;

    // `fonts` show the letters the formula fonts lack.
    explicit FormulaCache(FontLibrary& fonts) : fonts_(fonts) {}

    // `tex` at `size` points, in display or text style, bold in headings. Nullptr when the engine shows
    // its source instead (one of its limits).
    std::shared_ptr<const Formula> Get(std::string_view tex, float size, bool display, bool bold);

private:
    FontLibrary& fonts_;
    std::mutex mutex_;
    std::unordered_map<std::string, std::shared_ptr<const Formula>> formulas_;
};

} // namespace rgui::doc
