// SPDX-License-Identifier: Apache-2.0
// What the Office Math and MathML readers share: a formula as a flat tree of nodes, and the writer
// that turns the tree into the least TeX of the engine's subset that reads back as the same formula.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rgui::doc {

// Lists nested in one another; what is deeper joins the list it is in.
inline constexpr int kFormulaMaxDepth = 64;
inline constexpr size_t kFormulaMaxTex = 64 * 1024;
// Above either the TeX would be over its limit, but for a formula of nothing but empty elements.
inline constexpr size_t kFormulaMaxNodes = 64 * 1024;
inline constexpr size_t kFormulaMaxText = 256 * 1024;
inline constexpr size_t kFormulaMaxColumns = 64;

enum class TexKind : uint8_t {
    Run,         // characters of one style (TexNode::style: kSty..., kScr..., kNumber)
    Text,        // text in the text font (style: kTextBold, kTextItalic)
    Space,       // a: width in 1/1000 em
    Fraction,    // numerator, denominator; aux: FractionType
    Radical,     // body, degree
    Scripts,     // base, sub, sup
    PreScripts,  // base, sub, sup before it
    Limits,      // base, under, over
    Nary,        // argument, sub, sup; a: operator; flags: kUnderOver
    Function,    // name, argument
    Delimited,   // Cell nodes; a, b, c: opening, closing and separator character, 0 for none
    Accent,      // body; a: accent character
    OverUnder,   // body; a: character, 0 for a line; flags: kOver
    Matrix,      // Row nodes; a, b: its columns in TexTree::columns, first and count; flags
    Row,         // Cell nodes
    Cell,        // its list
    Enclose,     // body; aux: kBox ...
    Phantom,     // body; aux: PhantomType
    Style,       // body; flags: kDisplay
};

// TexNode::style of a Run: how its letters are set, and their alphabet.
enum : uint8_t { kStyItalic, kStyUpright, kStyBold, kStyBoldItalic, kStyMask = 3 };
enum : uint8_t {
    kScrNone = 0, kScrDoubleStruck = 1 << 2, kScrScript = 2 << 2, kScrFraktur = 3 << 2, kScrSans = 4 << 2,
    kScrMono = 5 << 2, kScrMask = 7 << 2
};
inline constexpr uint8_t kNumber = 0x20;   // MathML's mn: a comma in it is no punctuation
enum : uint8_t { kTextBold = 1, kTextItalic = 2 };

enum FractionType : uint8_t { kFractionBar, kFractionNoBar, kFractionSkewed, kFractionLinear };
enum PhantomType : uint8_t { kPhantomFull, kPhantomNoHeight, kPhantomNoWidth };
enum : uint8_t { kBox = 1, kStrikeUp = 2, kStrikeDown = 4, kLineOver = 8, kLineUnder = 16 };   // Enclose

// TexNode::flags.
inline constexpr uint8_t kUnderOver = 1;   // Nary: scripts under and over the operator
inline constexpr uint8_t kOver = 1;        // OverUnder: above the body
inline constexpr uint8_t kDisplay = 1;     // Style: the content in display style, else in text style
inline constexpr uint8_t kMovable = 1;     // Limits: scripts at the side in text style, as TeX has them by itself
inline constexpr uint8_t kPairs = 2;       // Matrix: pairs of columns as RayoMD writes TeX's aligned
inline constexpr uint8_t kEquations = 4;   // Matrix: Office Math's equation array: '&' aligns
inline constexpr uint8_t kNumbered = 8;    // Matrix: with kEquations, '#' starts an equation's number
inline constexpr uint8_t kGathered = 16;   // Matrix: rows of one cell in display style

// TexTree::columns: the alignment of a column, and whether a line comes before it.
enum : uint8_t { kColumnCentre, kColumnLeft, kColumnRight, kColumnMask = 3, kColumnLine = 4 };

struct TexNode {
    TexKind kind = TexKind::Run;
    uint8_t style = 0;
    uint8_t aux = 0;
    uint8_t flags = 0;
    uint32_t a = 0;   // Run and Text: offset and length in TexTree::text
    uint32_t b = 0;
    uint32_t c = 0;
    uint32_t next = 0;   // the next of the same list, 0 at its end
    uint32_t child[3] = {0, 0, 0};   // the first nodes of lists, 0 for an empty one
};

struct TexList {
    uint32_t head = 0;
    uint32_t tail = 0;
};

struct TexTree {
    std::vector<TexNode> nodes{1};   // nodes[0] stands for none
    std::string text;                // UTF-8, no control characters
    std::vector<uint8_t> columns;
    bool full = false;               // over a limit

    // A new node at the end of `list`; nodes[0], to be written to and forgotten, when full.
    uint32_t Add(TexList& list, TexKind kind);
    // Characters as they stand in XML, their references decoded unless `cdata`. They join the last
    // node of the list when that is of the same kind and style without flags and ends where the text does.
    void AddText(TexList& list, TexKind kind, uint8_t style, std::string_view raw, bool cdata);
};

// The TeX of the list at `head`; trims the tree's runs as it goes. `office`: the formula is Office
// Math, whose n-ary operators and functions hold their arguments; the engine gives a TeX one the next
// item, so braces keep them apart. Empty when the TeX is longer than kFormulaMaxTex.
std::string WriteTex(TexTree& tree, uint32_t head, bool display, bool office);

// Appends characters as they stand in XML, their references decoded unless `cdata`; bytes that are not
// UTF-8 become U+FFFD.
void AppendText(std::string& out, std::string_view raw, bool cdata);

// Whether the writer has an accent for a character over a body: combining or spacing, or an arrow.
bool IsAccent(uint32_t cp);

// The first character of an attribute's value as it stands in XML; 0 when it is empty or starts with a
// control character.
uint32_t FirstChar(std::string_view raw);

// The character at text[at] of valid UTF-8, `at` moved past it; 0 at the end.
uint32_t NextChar(std::string_view text, size_t& at);

} // namespace rgui::doc
