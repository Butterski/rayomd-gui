// SPDX-License-Identifier: Apache-2.0
// Style sheets: any bytes as one, and as a style attribute, then the styles of a few elements.
#include "harness.h"

#include "doc/css.h"

#include <iterator>
#include <string_view>

namespace rgui::fuzz {

namespace {

void CheckStyle(const doc::CssStyle& style) {
    const auto within = [](float value) { return value >= -1e8f && value <= 1e8f; };
    if (!(style.size >= 0 && style.size <= 1000)) Fail("a font size");
    if (!(style.lineHeight >= 0 && style.lineHeight <= 100)) Fail("a line height");
    for (const doc::Sides* sides : {&style.margin, &style.padding}) {
        if (!within(sides->top) || !within(sides->left) || !within(sides->bottom) || !within(sides->right)) Fail("a margin or padding");
    }
    if (style.padding.top < 0 || style.padding.left < 0 || style.padding.bottom < 0 || style.padding.right < 0) Fail("a negative padding");
    for (const doc::Edge* edge : {&style.borders.top, &style.borders.left, &style.borders.bottom, &style.borders.right}) {
        if (!(edge->width >= 0) || !within(edge->width)) Fail("a border's width");
    }
    for (const doc::Length* length : {&style.width, &style.height, &style.maxWidth}) {
        if (!(length->value >= 0) || !within(length->value)) Fail("a width or height");
        if (length->unit == doc::Length::Unit::Em || length->unit == doc::Length::Unit::Rem) Fail("a length left relative");
    }
    if (!within(style.indent) || !within(style.rise)) Fail("an indent or a vertical-align");
    if (style.family.find('"') == 0 || style.family.find(",,") != std::string::npos) Fail("a font-family's list");
}

} // namespace

int FuzzCss(const uint8_t* data, size_t size) {
    const std::string_view css(reinterpret_cast<const char*>(data), size);
    doc::StyleSheet sheet;
    sheet.Add(css);
    sheet.Add(css.substr(size / 2));
    for (const doc::FontFace& face : sheet.Fonts()) {
        if (face.family.empty() || face.source.empty()) Fail("a font without a name or source");
    }
    // A path of elements with names, classes and ids sheets are likely to have, and the input's own first bytes.
    struct Part {
        const char* name;
        const char* id;
        const char* classes;
        const char* type;
    };
    constexpr Part kPath[] = {{"body", "", "", ""},  {"div", "a", "a alert a1", "note"}, {"ul", "", "b", ""}, {"li", "h1", "c a", "footnote x"},
                              {"table", "", "a", ""}, {"tr", "", "", ""}, {"td", "b", "c", ""}, {"a", "", "x", "noteref"}, {"code", "", "t1", ""}};
    doc::CssElement elements[std::size(kPath) + 1];
    doc::CssStyle style;
    for (size_t i = 0; i < std::size(elements); i++) {
        doc::CssElement& element = elements[i];
        if (i < std::size(kPath)) {
            element.name = kPath[i].name;
            element.id = kPath[i].id;
            element.classes = kPath[i].classes;
            element.type = kPath[i].type;
        } else {
            element.name = element.id = element.classes = css.substr(0, 8);
        }
        if (i > 0) element.parent = &elements[i - 1];
        if (i % 3 == 2) element.hints = css.substr(size / 3);
        size_t work = 0;
        style = sheet.Resolve(element, style, i % 2 ? css.substr(size / 4) : std::string_view(), 12, 480, &work);
        if (work > 1u << 20) Fail("too much work for one element");
        CheckStyle(style);
    }
    return 0;
}

} // namespace rgui::fuzz
