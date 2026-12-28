// SPDX-License-Identifier: Apache-2.0
// Type 3 fonts (ISO 32000-1 section 9.6.5): each glyph a stream of operators.
#pragma once

#include "gfx/geometry.h"
#include "pdf/value.h"

#include <cstdint>

namespace rgui::pdf {

// What drawing one's glyphs takes. Its values are the PdfFile's and valid as long as it, so no
// FontCache keeps such a font.
struct Type3Font {
    uint32_t id = 0;                       // for glyph caches: equal for fonts of equal ValueHash
    gfx::Matrix matrix;                    // /FontMatrix: glyph space to text space at size 1
    double box[4] = {};                    // /FontBBox, x0 y0 x1 y1 in glyph space; empty for none
    const PdfValue* procs[256] = {};       // the entries of the codes' streams, nullptr for none
    const PdfValue* resources = nullptr;   // nullptr: the page's
};

} // namespace rgui::pdf
