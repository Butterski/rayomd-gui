// SPDX-License-Identifier: Apache-2.0
// The CSS of EPUB chapters: a style sheet's rules and the cascade for one element at a time, as far
// as a reading view needs: type, class, id, attribute and universal selectors with descendant, child
// and next-sibling combinators, :first-child and selector lists; the properties Style has, their lengths also
// as calc(), min(), max() and clamp() with var(). Of a rule with :last-child the margin below counts alone, as an
// element's style is asked for before what follows it is read. At-rules other than @font-face, and what it does
// not know, are passed over.
#pragma once

#include "doc/flow.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rgui::doc {

// A length: resolved against the font size (em), the root's (rem) or the container's width (percent).
struct Length {
    enum class Unit : uint8_t { None, Points, Em, Rem, Percent, Auto };
    float value = 0;
    Unit unit = Unit::None;    // None: not given
};

enum class Display : uint8_t { Inline, Block, ListItem, None, Table, TableRow, TableCell, TableGroup, TableHeader, InlineBlock };
enum class WhiteSpace : uint8_t { Normal, Pre, PreWrap, NoWrap };
enum class ListStyle : uint8_t { None, Disc, Circle, Square, Decimal, LowerAlpha, UpperAlpha, LowerRoman, UpperRoman };

// The side of a line an alignment names by the direction, None for left, right and the others.
enum class LineSide : uint8_t { None, Start, End };

// The custom properties ("--name") an element has, its parent's among them.
using CssVariables = std::vector<std::pair<std::string, std::string>>;

// An element's computed style. `inherited` properties come from its parent (Inherit).
struct CssStyle {
    // Inherited.
    std::string family = "serif";    // the families in order, unquoted: "Lora,Georgia,serif"
    float size = 12;                 // points
    bool bold = false;
    bool italic = false;
    Color color = kBlack;
    Align align = Align::Left;       // `start` and `end` by the direction
    LineSide side = LineSide::Start; // which of those it is
    bool fromRight = false;          // direction: rtl
    float lineHeight = 1.2f;         // times the font size
    float indent = 0;                // points
    WhiteSpace whiteSpace = WhiteSpace::Normal;
    ListStyle listStyle = ListStyle::Disc;
    bool anywhere = false;           // overflow-wrap: anywhere: the least width of its text is a character's
    std::shared_ptr<const CssVariables> variables;   // null for none
    // Drawn on the text inside, though CSS does not call them inherited.
    bool underline = false;
    bool strike = false;
    // Its own.
    Display display = Display::Inline;
    Color background = 0;
    Sides margin;                    // points
    float lastBelow = 0;             // margin.bottom, were it the last element in its parent
    bool autoLeft = false;           // margin-left / margin-right: auto
    bool autoRight = false;
    Sides padding;
    Borders borders;
    Length width;
    Length height;
    Length maxWidth;
    Length minWidth;
    float ratio = 0;                 // aspect-ratio: width by height, 0 for none
    float gap = 0;                   // between the items of a flex container, 0 for any other element
    int8_t script = 0;               // vertical-align: super 1, sub -1
    float rise = 0;                  // vertical-align as a length, points
    uint8_t valign = 0;              // a cell's: 0 top (or baseline), 1 middle, 2 bottom
    bool breakBefore = false;
    bool breakAfter = false;
    bool keepNext = false;           // break-after: avoid
    bool collapse = false;           // border-collapse
};

// An element as selectors see it.
struct CssElement {
    std::string_view name;           // its local name, lower case
    std::string_view id;
    std::string_view classes;        // the class attribute
    std::string_view type;           // the epub:type attribute, for [epub|type~="..."]
    std::string_view hints;          // what its presentational attributes (align, bgcolor) say, as declarations;
                                     // they count over the browser's rules and under every sheet's
    const CssElement* parent = nullptr;
    // What a sheet's sibling selectors see of the element before it: StyleSheet::Following of that one.
    static constexpr uint64_t kFirst = 1;   // there is none
    uint64_t after = kFirst;
};

struct FontFace {
    std::string family;
    bool bold = false;
    bool italic = false;
    std::string source;              // the url() of its src, as written
};

class StyleSheet {
public:
    // Limits of one document's sheets together.
    static constexpr size_t kMaxBytes = size_t(4) << 20;
    static constexpr size_t kMaxRules = 20000;

    StyleSheet();                    // with the rules of HTML's elements a browser has of its own
    // Adds the rules of `css`, which count over those before.
    void Add(std::string_view css);
    // The style of `element`: `parent`'s inherited properties, then the rules that match by origin,
    // specificity and order, then `inlineStyle` (a style attribute's declarations, decoded).
    // `rootSize` is 1rem in points, `width` the container's, for percentages. `work`, when given, gets
    // the tests of selectors and the declarations it took added, a bound on its time.
    CssStyle Resolve(const CssElement& element, const CssStyle& parent, std::string_view inlineStyle, float rootSize,
                     float width, size_t* work = nullptr) const;
    // Whether an element's style may depend on its having the id `id`.
    bool NamesId(std::string_view id) const;
    // CssElement::after of the element that follows `element` in their parent, and which of its bits selectors ask for.
    // `work` gets its steps added, as Resolve's.
    uint64_t Following(const CssElement& element, size_t* work = nullptr) const;
    uint64_t AskedOfSiblings() const;
    const std::vector<FontFace>& Fonts() const { return fonts_; }

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
    std::vector<FontFace> fonts_;
};

} // namespace rgui::doc
