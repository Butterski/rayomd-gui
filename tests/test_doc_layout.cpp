// SPDX-License-Identifier: Apache-2.0
#include "doc/fonts.h"
#include "runner.h"

#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace rgui;

namespace {

const text::FontIndex& Index() {
    static text::FontIndex index;
    return index;
}

} // namespace

RGUI_TEST("doc.fonts.typefaces") {
    doc::FontLibrary library(Index());
    const doc::Typeface& arial = library.Get("Arial", false, false);
    CHECK(&arial == &library.Get("Arial", false, false));
    CHECK(&arial != &library.Get("Arial", true, false));
    CHECK(arial.First().Ascent() > 0.5f && arial.First().Ascent() < 1.5f);
    // Every text shows something: letters a font has, others a stand-in or a box of some width.
    for (const uint32_t cp : {uint32_t{'a'}, uint32_t{0x17C}, uint32_t{0x4E2D}, uint32_t{0x2192}, uint32_t{0x1F600}, uint32_t{0x10FFFD}}) {
        const doc::Glyph& glyph = arial.Find(cp);
        CHECK(glyph.advance > 0 && glyph.advance < 3);
        arial.FaceAt(glyph.face);
    }
    if (arial.Find('a').id == 0) {
        std::printf("skip doc.fonts.typefaces: no fonts installed\n");
        return;
    }
    CHECK_NEAR(arial.Find(0x200B).advance, 0, 0);
    CHECK_NEAR(arial.Find('\t').advance, 0, 0);
    // Monospace: one advance.
    const doc::Typeface& mono = library.Get("Courier New,monospace", false, false);
    CHECK_NEAR(mono.Find('i').advance, mono.Find('W').advance, 1e-6);
    // A slanted face of the same metrics where the family has no italic one, another glyph source.
    const doc::Typeface& italic = library.Get("Arial", false, true);
    CHECK(italic.First().SourceId() != arial.First().SourceId());
}

RGUI_TEST("doc.fonts.threads") {
    doc::FontLibrary library(Index());
    std::vector<std::thread> threads;
    std::vector<float> widths(4);
    for (size_t t = 0; t < widths.size(); t++) {
        threads.emplace_back([&library, &widths, t] {
            for (const char* family : {"Arial", "Times New Roman", "Courier New"}) {
                for (int style = 0; style < 4; style++) {
                    const doc::Typeface& face = library.Get(family, (style & 1) != 0, (style & 2) != 0);
                    for (uint32_t cp = 0x20; cp < 0x3000; cp += 7) widths[t] += face.Find(cp).advance;
                }
            }
        });
    }
    for (std::thread& thread : threads) thread.join();
    for (const float width : widths) CHECK_EQ(width, widths[0]);
}
