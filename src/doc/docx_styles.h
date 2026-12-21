// SPDX-License-Identifier: Apache-2.0
// What decides how a DOCX's paragraphs and text look: the properties of w:pPr and w:rPr, the styles,
// theme and settings parts and the numbering part, resolved in Word's order (defaults, named style and
// those it is based on, list level, direct properties) into the entries of a Styles table.
#pragma once

#include "doc/flow.h"
#include "doc/xml.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rgui::doc {

// Calls `each` at the start tag of every child of the element `xml` just entered, and returns after its
// end tag. `each` may read into the child or leave it as it is. False on an error.
template <class Each>
bool ForEachChild(XmlReader& xml, Each&& each) {
    const size_t depth = xml.Depth();
    for (;;) {
        const XmlReader::Token token = xml.Next();
        if (token == XmlReader::Token::Start) {
            each();
            while (xml.Depth() > depth) {
                if (!xml.Skip()) return false;
            }
        } else if (token == XmlReader::Token::End) {
            if (xml.Depth() < depth) return true;
        } else if (token != XmlReader::Token::Text) {
            return false;
        }
    }
}

// Properties given so far; `has` says which.
struct RunProps {
    enum : uint32_t {
        kFamily = 1, kSize = 2, kBold = 4, kItalic = 8, kUnderline = 16, kStrike = 32, kColor = 64, kFill = 128,
        kScript = 256, kCaps = 512, kHidden = 1024, kCode = 2048, kPosition = 4096,
    };
    uint32_t has = 0;
    uint16_t family = 0;       // Styles::families
    int8_t script = 0;
    int8_t position = 0;       // raised by hand (1) or lowered (-1)
    bool bold = false, italic = false, underline = false, strike = false, caps = false, hidden = false, code = false;
    float size = 10;
    Color color = kBlack;
    Color fill = 0;

    void Merge(const RunProps& over);
};

struct ParagraphProps {
    enum : uint32_t {
        kAlign = 1, kLeft = 2, kRight = 4, kFirst = 8, kBefore = 16, kAfter = 32, kLine = 64, kKeepNext = 128, kKeepLines = 256,
        kWidow = 512, kBreakBefore = 1024, kContextual = 2048, kBorders = 4096, kFill = 8192, kOutline = 16384, kList = 32768,
        kLevel = 65536,
    };
    uint32_t has = 0;
    Align align = Align::Left;
    LineRule rule = LineRule::Multiple;
    bool keepNext = false, keepLines = false, widow = true, breakBefore = false, contextual = false;
    bool foot = false;         // a frame at the bottom of the text area
    float line = 1;
    float left = 0, right = 0, first = 0, before = 0, after = 0;
    Borders borders;
    Sides space;               // from the borders to the text
    Color fill = 0;
    int outline = 9;           // 0 to 8: a heading
    uint32_t list = 0;         // w:numId, 0 for none
    uint8_t level = 0;
    std::vector<TabStop> tabs;
    std::vector<float> cleared;
    size_t section = std::string_view::npos;   // where the w:sectPr in it starts

    void Merge(const ParagraphProps& over);
};

struct CellProps {
    enum : uint32_t { kFill = 1, kAlign = 2 };
    uint32_t has = 0;
    Color fill = 0;
    uint8_t valign = 0;
    // Edges given: an Edge of width 0 is "none", not given has negative width.
    Edge top{-1, 0}, left{-1, 0}, bottom{-1, 0}, right{-1, 0}, insideH{-1, 0}, insideV{-1, 0};
    Sides margin{-1, -1, -1, -1};
    void Merge(const CellProps& over);
};

struct NamedStyle {
    std::string id;
    std::string basedOn;
    Role role = Role::Body;
    uint8_t level = 0;
    bool table = false;
    bool resolved = false;
    RunProps run;
    ParagraphProps paragraph;
    CellProps cell;            // a table style's, for the whole table
    float indent = 0;
    // A table style's parts: first and last row, first and last column, odd and even bands of rows and columns.
    enum Part : uint8_t { FirstRow, LastRow, FirstColumn, LastColumn, Band1Row, Band2Row, Band1Column, Band2Column, Parts };
    struct Conditional {
        bool given = false;
        RunProps run;
        ParagraphProps paragraph;
        CellProps cell;
    };
    std::vector<Conditional> parts;   // empty or Parts long
};

class DocxStyles {
public:
    // Reads styles.xml, the theme and settings.xml, empty where the package has none.
    void Read(std::string_view styles, std::string_view theme, std::string_view settings);
    // Reads numbering.xml. True when a list that was there before now indents its text otherwise.
    bool ReadNumbering(std::string_view numbering);

    // The table every index refers to. Growing it after Share leaves the shared one as it is.
    Styles& Table();
    std::shared_ptr<const Styles> Share();
    const std::vector<ListDefinition>& Lists() const { return lists_; }

    // Style `id` with what it is based on merged in; the default paragraph style for an unknown one
    // (nullptr for a character or table style).
    const NamedStyle* Paragraph(std::string_view id);
    const NamedStyle* Character(std::string_view id) { return Find(id, false); }
    const NamedStyle* TableStyle(std::string_view id) { return Find(id, true); }
    const RunProps& DefaultRun() const { return defaultRun_; }
    const ParagraphProps& DefaultParagraph() const { return defaultParagraph_; }
    // The list `list`'s level: its indents as paragraph properties, and its marker; nullptr for none.
    const ParagraphProps* ListIndent(uint32_t list, uint8_t level) const;

    // At the start tag of a w:rPr (its w:rStyle's first), w:pPr or w:tcPr: its properties, over those in
    // `props`.
    void ReadRun(XmlReader& xml, RunProps& props);
    // `style` gets a w:pPr's w:pStyle, `mark` its paragraph mark's properties.
    void ReadParagraph(XmlReader& xml, ParagraphProps& props, std::string_view* style, RunProps* mark);
    void ReadCell(XmlReader& xml, CellProps& props);
    // One border element (w:top, w:left, ...).
    static Edge ReadEdge(const XmlReader& xml);

    // The index of what the properties give, every list of them once.
    uint16_t CharIndex(const RunProps& props);
    uint16_t ParagraphIndex(const ParagraphStyle& style);
    uint16_t TabsIndex(const std::vector<TabStop>& tabs);
    uint16_t Family(std::string_view name);
    static bool On(const XmlReader& xml);

    int CompatibilityMode() const { return compatibility_; }
    // The space after a paragraph and before the next both count, not only the larger.
    bool AddsSpace() const { return addsSpace_; }

private:
    const NamedStyle* Find(std::string_view id, bool table);
    void Resolve(NamedStyle& style, int depth);

    std::shared_ptr<Styles> table_ = std::make_shared<Styles>();
    std::unordered_map<std::string, uint16_t> familyIndex_;
    std::unordered_map<uint64_t, std::vector<uint16_t>> charIndex_;
    std::unordered_map<uint64_t, std::vector<uint16_t>> paragraphIndex_;

    std::vector<std::unique_ptr<NamedStyle>> named_;
    std::unordered_map<std::string, uint32_t> byId_;
    NamedStyle* defaultStyle_ = nullptr;
    RunProps defaultRun_;
    ParagraphProps defaultParagraph_;
    std::string majorFont_, minorFont_;
    int compatibility_ = 15;
    bool addsSpace_ = false;

    std::vector<ListDefinition> lists_;
    std::vector<std::vector<ParagraphProps>> indents_;   // of lists_, by level
};

} // namespace rgui::doc
