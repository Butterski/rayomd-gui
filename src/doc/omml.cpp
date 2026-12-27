// SPDX-License-Identifier: Apache-2.0
// Office Math (ECMA-376 part 1, 22.1) as TeX. Properties hold only what differs from Word's defaults,
// which the readers of a structure fill in.
#include "doc/formula.h"

#include "doc/tex_writer.h"
#include "doc/xml.h"

#include <algorithm>

namespace rgui::doc {
namespace {

bool IsArrow(uint32_t cp) { return (cp >= 0x2190 && cp <= 0x21FF) || (cp >= 0x27F5 && cp <= 0x27FF); }

class OmmlReader {
public:
    explicit OmmlReader(std::string_view xml) : xml_(xml) {
        tree_.nodes.reserve(std::min(xml.size() / 48 + 8, kFormulaMaxNodes));
        tree_.text.reserve(std::min(xml.size() / 16 + 16, kFormulaMaxText));
    }

    std::string Read();

private:
    using Token = XmlReader::Token;

    // Characters of properties that are not there.
    static constexpr uint32_t kDefaultChar = 0xFFFFFFFF;

    struct Properties {
        uint32_t chr = kDefaultChar, begin = kDefaultChar, end = kDefaultChar, separator = kDefaultChar;
        uint8_t fraction = kFractionBar;
        int8_t underOver = -1;       // m:limLoc
        bool top = false;            // m:pos
        bool degHide = false, subHide = false, supHide = false;
        bool show = true, zeroWidth = false, zeroAscent = false, zeroDescent = false;
        uint8_t hidden = 0;          // sides of m:borderBox: 1 top, 2 bottom, 4 left, 8 right
        uint8_t strikes = 0;
        bool maxDist = false;
        int gapRule = -1, gap = -1;
        uint32_t columns = 0, columnCount = 0;   // in TexTree::columns
    };

    // The value of the token's m:val, whatever its prefix; null data when it has none.
    std::string_view Value() const {
        for (const XmlReader::Pair& pair : xml_.Attributes()) {
            const std::string_view name = pair.name;
            if (name == "m:val" || name == "w:val" || name == "val" ||
                (name.size() > 4 && name.substr(name.size() - 4) == ":val")) {
                return pair.value;
            }
        }
        return {};
    }
    bool On() const {
        const std::string_view value = Value();
        return !(value == "0" || value == "off" || value == "false");
    }
    uint32_t Character() const { return FirstChar(Value()); }

    void List(TexList& list, int depth);
    void Run(TexList& list);
    uint8_t RunProperties(bool& normal);
    uint8_t TextProperties();
    void ReadProperties(Properties& properties);
    void Columns(Properties& properties);
    bool Structure(std::string_view name, TexList& list, int depth);
    void Splice(TexList& list, const TexList& content);
    void Cells(TexList& cells, int depth);
    TexList Rows(uint32_t cells);

    XmlReader xml_;
    TexTree tree_;
    bool failed_ = false;
};

bool IsProperties(std::string_view name) { return name.size() > 2 && name.substr(name.size() - 2) == "Pr"; }

// The content of the element just opened, to its end. Elements without a meaning of their own (m:box,
// a revision's w:ins), and structures nested too deep, leave their content in the list.
void OmmlReader::List(TexList& list, int depth) {
    const size_t inside = xml_.Depth();
    while (!failed_) {
        switch (xml_.Next()) {
        case Token::Start: {
            const std::string_view name = xml_.LocalName();
            if (name == "r") Run(list);
            else if (IsProperties(name) || name == "del" || name == "moveFrom" || name == "Fallback") failed_ = !xml_.Skip();
            else if (depth < kFormulaMaxDepth) Structure(name, list, depth);
            break;
        }
        case Token::End:
            if (xml_.Depth() < inside) return;
            break;
        case Token::Text:   // white space between elements
            break;
        default:
            failed_ = true;
            break;
        }
    }
}

// m:r: characters in the style of m:rPr, or text in the text font (m:nor) in that of w:rPr.
void OmmlReader::Run(TexList& list) {
    const size_t inside = xml_.Depth();
    uint8_t style = kStyItalic, textStyle = 0;
    bool normal = false, text = false, trim = false;
    while (!failed_) {
        switch (xml_.Next()) {
        case Token::Start: {
            const std::string_view name = xml_.LocalName();
            if (name == "t") {
                text = true;
                trim = xml_.Attribute("xml:space") != "preserve";
            } else if (name == "rPr") {
                if (xml_.Name()[0] == 'w') textStyle = TextProperties();
                else style = RunProperties(normal);
            } else {
                failed_ = !xml_.Skip();
            }
            break;
        }
        case Token::End:
            text = false;
            if (xml_.Depth() < inside) return;
            break;
        case Token::Text: {
            if (!text) break;
            std::string_view raw = xml_.Text();
            if (trim) {
                const size_t first = raw.find_first_not_of(" \t\r\n");
                if (first == std::string_view::npos) break;
                raw = raw.substr(first, raw.find_last_not_of(" \t\r\n") - first + 1);
            }
            tree_.AddText(list, normal ? TexKind::Text : TexKind::Run, normal ? textStyle : style, raw, xml_.Cdata());
            break;
        }
        default:
            failed_ = true;
            break;
        }
    }
}

uint8_t OmmlReader::RunProperties(bool& normal) {
    const size_t inside = xml_.Depth();
    uint8_t sty = kStyItalic, scr = kScrNone;
    for (;;) {
        const Token token = xml_.Next();
        if (token == Token::End && xml_.Depth() < inside) break;
        if (token == Token::Error || token == Token::Done) {
            failed_ = true;
            break;
        }
        if (token != Token::Start) continue;
        const std::string_view name = xml_.LocalName();
        if (name == "sty") {
            const std::string_view value = Value();
            sty = value == "p" ? kStyUpright : value == "b" ? kStyBold : value == "bi" ? kStyBoldItalic : kStyItalic;
        } else if (name == "scr") {
            const std::string_view value = Value();
            scr = value == "double-struck" ? kScrDoubleStruck : value == "script" ? kScrScript
                : value == "fraktur"       ? kScrFraktur      : value == "sans-serif" ? kScrSans
                : value == "monospace"     ? kScrMono         : kScrNone;
        } else if (name == "nor") {
            normal = On();
        }
    }
    return sty | scr;
}

// w:rPr: bold and italic.
uint8_t OmmlReader::TextProperties() {
    const size_t inside = xml_.Depth();
    uint8_t style = 0;
    for (;;) {
        const Token token = xml_.Next();
        if (token == Token::End && xml_.Depth() < inside) break;
        if (token == Token::Error || token == Token::Done) {
            failed_ = true;
            break;
        }
        if (token != Token::Start) continue;
        const std::string_view name = xml_.LocalName();
        if (name == "b" && On()) style |= kTextBold;
        else if (name == "i" && On()) style |= kTextItalic;
    }
    return style;
}

// m:fPr, m:dPr, ...: no two structures give one property two meanings.
void OmmlReader::ReadProperties(Properties& p) {
    const size_t inside = xml_.Depth();
    for (;;) {
        const Token token = xml_.Next();
        if (token == Token::End && xml_.Depth() < inside) return;
        if (token == Token::Error || token == Token::Done) {
            failed_ = true;
            return;
        }
        if (token != Token::Start) continue;
        const std::string_view name = xml_.LocalName();
        const auto side = [&](uint8_t bit) { p.hidden = On() ? p.hidden | bit : p.hidden & ~bit; };
        const auto strike = [&](uint8_t bit) { p.strikes = On() ? p.strikes | bit : p.strikes & ~bit; };
        if (name == "ctrlPr" || name == "argPr") {
            if (!xml_.Skip()) failed_ = true;
        } else if (name == "chr") p.chr = Character();
        else if (name == "begChr") p.begin = Character();
        else if (name == "endChr") p.end = Character();
        else if (name == "sepChr") p.separator = Character();
        else if (name == "pos") p.top = Value() == "top";
        else if (name == "limLoc") p.underOver = Value() == "undOvr";
        else if (name == "degHide") p.degHide = On();
        else if (name == "subHide") p.subHide = On();
        else if (name == "supHide") p.supHide = On();
        else if (name == "show") p.show = On();
        else if (name == "zeroWid") p.zeroWidth = On();
        else if (name == "zeroAsc") p.zeroAscent = On();
        else if (name == "zeroDesc") p.zeroDescent = On();
        else if (name == "hideTop") side(1);
        else if (name == "hideBot") side(2);
        else if (name == "hideLeft") side(4);
        else if (name == "hideRight") side(8);
        else if (name == "strikeBLTR") strike(kStrikeUp);
        else if (name == "strikeTLBR") strike(kStrikeDown);
        else if (name == "maxDist") p.maxDist = On();
        else if (name == "cGpRule") p.gapRule = ToInt(Value(), -1);
        else if (name == "cGp") p.gap = ToInt(Value(), -1);
        else if (name == "mcs") Columns(p);
        else if (name == "type") {
            const std::string_view value = Value();
            p.fraction = value == "noBar" ? kFractionNoBar : value == "skw" ? kFractionSkewed
                       : value == "lin"   ? kFractionLinear : kFractionBar;
        }
    }
}

// m:mcs: groups of columns, each with a count and an alignment.
void OmmlReader::Columns(Properties& p) {
    const size_t inside = xml_.Depth();
    p.columns = static_cast<uint32_t>(tree_.columns.size());
    p.columnCount = 0;   // of a matrix with two m:mcs the last holds
    int count = 1;
    uint8_t align = kColumnCentre;
    for (;;) {
        const Token token = xml_.Next();
        if (token == Token::Error || token == Token::Done) {
            failed_ = true;
            return;
        }
        const std::string_view name = xml_.LocalName();
        if (token == Token::Start) {
            if (name == "mc") {
                count = 1;
                align = kColumnCentre;
            } else if (name == "count") {
                count = ToInt(Value(), 1);
            } else if (name == "mcJc") {
                const std::string_view value = Value();
                align = value == "left" ? kColumnLeft : value == "right" ? kColumnRight : kColumnCentre;
            }
        } else if (token == Token::End) {
            if (xml_.Depth() < inside) return;
            if (name != "mc") continue;
            for (int i = 0; i < count && p.columnCount < kFormulaMaxColumns; i++) {
                tree_.columns.push_back(align);
                p.columnCount++;
            }
        }
    }
}

// Appends the nodes of `content`, which nothing else holds.
void OmmlReader::Splice(TexList& list, const TexList& content) {
    if (!content.head) return;
    if (list.tail) tree_.nodes[list.tail].next = content.head;
    else list.head = content.head;
    list.tail = content.tail;
}

// The m:e of a matrix row.
void OmmlReader::Cells(TexList& cells, int depth) {
    const size_t inside = xml_.Depth();
    while (!failed_) {
        const Token token = xml_.Next();
        if (token == Token::End && xml_.Depth() < inside) return;
        if (token == Token::Error || token == Token::Done) failed_ = true;
        if (token != Token::Start) continue;
        if (xml_.LocalName() != "e") {
            failed_ = !xml_.Skip();
            continue;
        }
        TexList content;
        List(content, depth);
        const uint32_t cell = tree_.Add(cells, TexKind::Cell);
        tree_.nodes[cell].child[0] = content.head;
    }
}

// The cells of an equation array, each in a row of its own.
TexList OmmlReader::Rows(uint32_t cell) {
    TexList rows;
    while (cell) {
        const uint32_t next = tree_.nodes[cell].next;
        tree_.nodes[cell].next = 0;
        const uint32_t row = tree_.Add(rows, TexKind::Row);
        tree_.nodes[row].child[0] = cell;
        cell = next;
    }
    return rows;
}

// Reads the structure `name` whose start tag was just read, to its end tag, into a node of `list`.
// False, with nothing read, for an element that is none.
bool OmmlReader::Structure(std::string_view name, TexList& list, int depth) {
    struct Entry {
        const char* name;
        TexKind kind;
    };
    static constexpr Entry kStructures[] = {
        {"sSup", TexKind::Scripts},      {"sSub", TexKind::Scripts},   {"f", TexKind::Fraction},
        {"d", TexKind::Delimited},       {"sSubSup", TexKind::Scripts}, {"nary", TexKind::Nary},
        {"rad", TexKind::Radical},       {"func", TexKind::Function},  {"acc", TexKind::Accent},
        {"bar", TexKind::OverUnder},     {"limLow", TexKind::Limits},  {"limUpp", TexKind::Limits},
        {"groupChr", TexKind::OverUnder}, {"m", TexKind::Matrix},      {"eqArr", TexKind::Matrix},
        {"sPre", TexKind::PreScripts},   {"borderBox", TexKind::Enclose}, {"phant", TexKind::Phantom}};
    const Entry* entry = nullptr;
    for (const Entry& candidate : kStructures) {
        if (name == candidate.name) {
            entry = &candidate;
            break;
        }
    }
    if (!entry) return false;
    const TexKind kind = entry->kind;
    const bool equations = name == "eqArr", upper = name == "limUpp", bar = name == "bar";
    const bool function = kind == TexKind::Function;

    const size_t inside = xml_.Depth();
    Properties p;
    TexList slots[3];   // as TexNode::child of the kind; slots[0] also the cells and rows
    while (!failed_) {
        const Token token = xml_.Next();
        if (token == Token::End && xml_.Depth() < inside) break;
        if (token == Token::Error || token == Token::Done) failed_ = true;
        if (token != Token::Start) continue;
        const std::string_view child = xml_.LocalName();
        if (IsProperties(child)) {
            ReadProperties(p);
        } else if (child == "e" && (kind == TexKind::Delimited || kind == TexKind::Matrix)) {
            TexList content;
            List(content, depth + 1);
            const uint32_t cell = tree_.Add(slots[0], TexKind::Cell);
            tree_.nodes[cell].child[0] = content.head;
        } else if (child == "mr") {
            TexList cells;
            Cells(cells, depth + 1);
            const uint32_t row = tree_.Add(slots[0], TexKind::Row);
            tree_.nodes[row].child[0] = cells.head;
        } else if (child == "e") {
            List(slots[function ? 1 : 0], depth + 1);
        } else if (child == "num" || child == "fName") {
            List(slots[0], depth + 1);
        } else if (child == "den" || child == "deg" || child == "sub") {
            List(slots[1], depth + 1);
        } else if (child == "sup") {
            List(slots[2], depth + 1);
        } else if (child == "lim") {
            List(slots[upper ? 2 : 1], depth + 1);
        }
    }
    if (failed_ || tree_.full) return true;

    if (equations) slots[0] = Rows(slots[0].head);
    if (kind == TexKind::OverUnder && !bar && IsArrow(p.chr)) {
        // Word's labelled arrow: the arrow is the group's character, the label what it groups.
        TexList arrow;
        char bytes[3] = {static_cast<char>(0xE0 | (p.chr >> 12)), static_cast<char>(0x80 | ((p.chr >> 6) & 0x3F)),
                         static_cast<char>(0x80 | (p.chr & 0x3F))};
        tree_.AddText(arrow, TexKind::Run, kStyItalic, std::string_view(bytes, sizeof bytes), true);
        TexNode& limits = tree_.nodes[tree_.Add(list, TexKind::Limits)];
        limits.child[0] = arrow.head;
        limits.child[p.top ? 1 : 2] = slots[0].head;
        return true;
    }
    uint8_t enclose = p.strikes;
    if (kind == TexKind::Enclose) {
        constexpr uint8_t kAllSides = 15;
        if (p.hidden == (kAllSides & ~1)) enclose |= kLineOver;
        else if (p.hidden == (kAllSides & ~2)) enclose |= kLineUnder;
        else if (p.hidden != kAllSides) enclose |= kBox;
    }
    if ((kind == TexKind::Enclose && enclose == 0) || (kind == TexKind::Phantom && p.show) ||
        (kind == TexKind::OverUnder && !bar && p.chr == 0)) {
        Splice(list, slots[0]);
        return true;
    }
    if (kind == TexKind::Limits && upper && slots[0].head && slots[0].head == slots[0].tail) {
        // Limits above around limits below are both of one base.
        TexNode& inner = tree_.nodes[slots[0].head];
        if (inner.kind == TexKind::Limits && inner.child[2] == 0) {
            inner.child[2] = slots[2].head;
            Splice(list, slots[0]);
            return true;
        }
    }

    TexNode& n = tree_.nodes[tree_.Add(list, kind)];
    for (size_t i = 0; i < 3; i++) n.child[i] = slots[i].head;
    switch (kind) {
    case TexKind::Fraction:
        n.aux = p.fraction;
        break;
    case TexKind::Radical:
        if (p.degHide) n.child[1] = 0;
        break;
    case TexKind::Nary: {
        constexpr uint32_t kIntegral = 0x222B;
        n.a = p.chr == kDefaultChar ? kIntegral : p.chr;
        const bool integral = n.a >= kIntegral && n.a <= 0x2233;
        if (p.underOver < 0 ? !integral : p.underOver == 1) n.flags = kUnderOver;
        if (p.subHide) n.child[1] = 0;
        if (p.supHide) n.child[2] = 0;
        break;
    }
    case TexKind::Delimited:
        n.a = p.begin == kDefaultChar ? '(' : p.begin;
        n.b = p.end == kDefaultChar ? ')' : p.end;
        n.c = p.separator == kDefaultChar ? '|' : p.separator;
        break;
    case TexKind::Accent:
        n.a = p.chr == kDefaultChar ? 0x0302 : p.chr;
        break;
    case TexKind::OverUnder:
        n.a = bar ? 0 : p.chr == kDefaultChar ? 0x23DF : p.chr;
        n.flags = p.top ? kOver : 0;
        break;
    case TexKind::Enclose:
        n.aux = enclose;
        break;
    case TexKind::Phantom:
        n.aux = p.zeroAscent && p.zeroDescent && !p.zeroWidth ? kPhantomNoHeight
              : p.zeroWidth && !p.zeroAscent                  ? kPhantomNoWidth
                                                              : kPhantomFull;
        break;
    case TexKind::Matrix: {
        n.a = p.columns;
        n.b = p.columnCount;
        if (equations) {
            n.flags = static_cast<uint8_t>(kEquations | (p.maxDist ? kNumbered : 0));
            break;
        }
        bool pairs = p.gapRule == 3 && p.gap == 0 && p.columnCount > 1;
        for (uint32_t c = 0; pairs && c < p.columnCount; c++) {
            pairs = tree_.columns[p.columns + c] == (c % 2 ? kColumnLeft : kColumnRight);
        }
        if (pairs) n.flags = kPairs;
        break;
    }
    default:
        break;
    }
    return true;
}

std::string OmmlReader::Read() {
    TexList formula, lines;
    bool display = false;
    // An m:oMathPara may hold several formulas, each a line of its own.
    for (Token token = xml_.Next(); token != Token::Done; token = xml_.Next()) {
        if (token == Token::Error) return {};
        if (token != Token::Start) continue;
        const std::string_view name = xml_.LocalName();
        if (name == "oMathPara") {
            display = true;
        } else if (IsProperties(name)) {
            if (!xml_.Skip()) return {};
        } else {
            TexList content;
            if (name != "oMath") {
                if (name == "r") Run(content);
                else if (!Structure(name, content, 0)) continue;
            } else {
                List(content, 0);
            }
            if (failed_) return {};
            if (!content.head) continue;
            formula = content;
            const uint32_t cell = tree_.Add(lines, TexKind::Cell);
            tree_.nodes[cell].child[0] = content.head;
        }
    }
    if (lines.head != lines.tail) {
        const TexList rows = Rows(lines.head);
        formula = TexList();
        TexNode& n = tree_.nodes[tree_.Add(formula, TexKind::Matrix)];
        n.child[0] = rows.head;
        n.flags = kEquations;
    }
    return WriteTex(tree_, formula.head, display, true);
}

} // namespace

std::string OmmlToTex(std::string_view omml) { return OmmlReader(omml).Read(); }

} // namespace rgui::doc
