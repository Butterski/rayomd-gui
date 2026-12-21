// SPDX-License-Identifier: Apache-2.0
// MathML 3 as TeX: the author's TeX when the markup carries it, else presentation markup as MathJax,
// KaTeX, Pandoc and LibreOffice write it.
#include "doc/formula.h"

#include "doc/tex_writer.h"
#include "doc/xml.h"

#include <algorithm>

namespace rgui::doc {
namespace {

using Token = XmlReader::Token;

// TexNode::flags of a Run that is an mo: a delimiter that grows (kFence and what it is), and what the
// element says of its limits.
constexpr uint8_t kFence = 1;
constexpr uint8_t kFenceOpens = 2;
constexpr uint8_t kFenceCloses = 4;
constexpr uint8_t kFenceBetween = 8;
constexpr uint8_t kFenceGrows = 16;       // the markup says so; else MathML's default does
constexpr uint8_t kOperator = 32;         // an mo
constexpr uint8_t kFixedLimits = 64;      // movablelimits="false"
constexpr uint8_t kFlat = 128;            // stretchy="false"

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

std::string_view Trimmed(std::string_view text) {
    while (!text.empty() && IsSpace(text.front())) text.remove_prefix(1);
    while (!text.empty() && IsSpace(text.back())) text.remove_suffix(1);
    return text;
}

// The next word of a list separated by spaces, taken off it.
std::string_view NextWord(std::string_view& list) {
    list = Trimmed(list);
    size_t end = 0;
    while (end < list.size() && !IsSpace(list[end])) end++;
    const std::string_view word = list.substr(0, end);
    list.remove_prefix(end);
    return word;
}

bool IsTexEncoding(std::string_view encoding) {
    encoding = Trimmed(encoding);
    char lower[24];
    if (encoding.size() > sizeof(lower)) return false;
    for (size_t i = 0; i < encoding.size(); i++) {
        const char c = encoding[i];
        lower[i] = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    }
    const std::string_view name(lower, encoding.size());
    return name == "application/x-tex" || name == "tex" || name == "latex" || name == "application/x-latex";
}

// The TeX annotation of a <math> whose one child is a <semantics>; `valid` is whether all of the markup
// is well formed.
std::string Annotation(std::string_view mathml, bool& valid) {
    XmlReader xml(mathml);
    std::string tex;
    int children = 0;
    bool semantics = false, inside = false, found = false;
    for (;;) {
        const Token token = xml.Next();
        if (token == Token::Done) break;
        if (token == Token::Error) {
            valid = false;
            return {};
        }
        if (token == Token::Text) {
            if (!inside) continue;
            AppendText(tex, xml.Text(), xml.Cdata());
        } else if (token == Token::End) {
            inside = false;
        } else if (xml.Depth() == 2) {
            children++;
            semantics = xml.LocalName() == "semantics";
        } else if (xml.Depth() == 3 && semantics && !found && xml.LocalName() == "annotation" &&
                   IsTexEncoding(xml.Attribute("encoding"))) {
            inside = found = true;
        }
    }
    valid = true;
    const std::string_view trimmed = Trimmed(tex);
    if (children != 1 || trimmed.size() > kFormulaMaxTex) return {};
    if (trimmed.size() == tex.size()) return tex;
    return std::string(trimmed);
}

struct NamedLength {
    std::string_view name;
    int width;
};
constexpr NamedLength kNamedSpaces[] = {
    {"veryverythinmathspace", 56}, {"verythinmathspace", 111},  {"thinmathspace", 167},         {"mediummathspace", 222},
    {"thickmathspace", 278},       {"verythickmathspace", 333}, {"veryverythickmathspace", 389}};
// Units in 1/1000 em, at 12 points an em.
constexpr NamedLength kUnits[] = {{"em", 1000}, {"ex", 450},  {"px", 63},   {"pt", 83},   {"mu", 56},
                                  {"pc", 1000}, {"mm", 236}, {"cm", 2362}, {"in", 6000}};

// A length in 1/1000 em; false for one that is relative to what is not known here.
bool Length(std::string_view text, int& width) {
    text = Trimmed(text);
    std::string_view name = text;
    const bool negative = name.substr(0, 8) == "negative";
    if (negative) name.remove_prefix(8);
    for (const NamedLength& entry : kNamedSpaces) {
        if (entry.name != name) continue;
        width = negative ? -entry.width : entry.width;
        return true;
    }
    size_t length = 0;
    double value = ToDouble(text, &length);
    if (length == 0) return false;
    const std::string_view unit = Trimmed(text.substr(length));
    constexpr double kMostEms = 20000;
    for (const NamedLength& entry : kUnits) {
        if (entry.name != unit) continue;
        value *= entry.width;
        if (!(value < kMostEms)) value = kMostEms;
        if (!(value > -kMostEms)) value = -kMostEms;
        width = static_cast<int>(value < 0 ? value - 0.5 : value + 0.5);
        return true;
    }
    width = 0;
    return value == 0;
}

struct Variant {
    const char* name;
    uint8_t style;
};
constexpr Variant kVariants[] = {
    {"normal", kStyUpright}, {"bold", kStyBold}, {"italic", kStyItalic}, {"bold-italic", kStyBoldItalic},
    {"double-struck", kStyUpright | kScrDoubleStruck}, {"script", kStyUpright | kScrScript},
    {"bold-script", kStyBold | kScrScript}, {"fraktur", kStyUpright | kScrFraktur},
    {"bold-fraktur", kStyBold | kScrFraktur}, {"sans-serif", kStyUpright | kScrSans},
    {"bold-sans-serif", kStyBold | kScrSans}, {"sans-serif-italic", kStyItalic | kScrSans},
    {"sans-serif-bold-italic", kStyBoldItalic | kScrSans}, {"monospace", kStyUpright | kScrMono}};
constexpr uint8_t kNoVariant = 0xFF;

uint8_t VariantStyle(std::string_view name) {
    for (const Variant& variant : kVariants) {
        if (name == variant.name) return variant.style;
    }
    return kNoVariant;
}

uint8_t Alignment(std::string_view name) {
    return name == "left" ? kColumnLeft : name == "right" ? kColumnRight : kColumnCentre;
}

// Whether a character is a delimiter by itself: opening, closing, or one that is both.
uint8_t FenceKind(uint32_t cp) {
    switch (cp) {
    case '(': case '[': case '{': case 0x27E8: case 0x2329: case 0x3008: case 0x230A: case 0x2308: case 0x27E6:
        return kFenceOpens;
    case ')': case ']': case '}': case 0x27E9: case 0x232A: case 0x3009: case 0x230B: case 0x2309: case 0x27E7:
        return kFenceCloses;
    case '|': case 0x2016: case 0x2223: case 0x2225:
        return kFenceOpens | kFenceCloses;
    default:
        return 0;
    }
}

bool IsTwoSided(uint32_t cp) { return FenceKind(cp) == (kFenceOpens | kFenceCloses); }

bool IsBar(uint32_t cp) {
    return cp == 0x00AF || cp == 0x203E || cp == 0x2015 || cp == 0x0305 || cp == 0x0304 || cp == 0x02C9 || cp == 0x0332 ||
        cp == '_' || cp == 0x2014 || cp == 0x2500 || cp == 0x0331;
}

class MathmlReader {
public:
    explicit MathmlReader(std::string_view xml) : xml_(xml) {
        tree_.nodes.reserve(std::min(xml.size() / 48 + 8, kFormulaMaxNodes));
        tree_.text.reserve(std::min(xml.size() / 8 + 16, kFormulaMaxText));
    }

    std::string Read();

private:
    struct Open {
        TexList before;   // what stands before the delimiter
        uint32_t fence;
    };
    struct Columns {
        uint8_t align[kFormulaMaxColumns];
        uint32_t used = 0;
    };

    TexNode& N(uint32_t index) { return tree_.nodes[index]; }
    uint32_t OnlyChar(const TexList& list);
    std::string_view Attribute(std::string_view name) const { return Trimmed(xml_.Attribute(name)); }

    void Children(TexList& list, int depth);
    bool Leaf(std::string_view name, TexList& list);
    void Element(std::string_view name, TexList& list, int depth);
    void ReadToken();
    void Identifier(TexList& list, uint8_t variant);
    void Operator(TexList& list);
    void Text(TexList& list);
    void Splice(TexList& list, const TexList& content);
    void Append(TexList& list, uint32_t node);
    void ApplyFunction(TexList& list);
    void Fences(TexList& list, int depth);
    uint32_t Delimited(uint32_t left, uint32_t right, const TexList& content);
    bool IsSimple(const TexList& content);
    void Attach(TexList& list, TexKind kind, const TexList& base, const TexList& below, const TexList& above);
    void OverUnder(TexList& list, const TexList& base, const TexList& below, const TexList& above);
    void MultiScripts(TexList& list, int depth);
    void Fenced(TexList& list, int depth);
    void Table(TexList& list, int depth);
    void Row(TexList& rows, bool labelled, int depth, Columns& columns);
    void Enclose(TexList& list, int depth);

    XmlReader xml_;
    TexTree tree_;
    std::string token_;           // the text of the token element being read
    std::vector<Open> open_;      // of Fences, for its capacity
    uint8_t variant_ = kNoVariant;   // an mstyle's mathvariant
    bool failed_ = false;
};

uint32_t MathmlReader::OnlyChar(const TexList& list) {
    if (!list.head || list.head != list.tail || N(list.head).kind != TexKind::Run) return 0;
    const std::string_view text = std::string_view(tree_.text).substr(N(list.head).a, N(list.head).b);
    size_t at = 0;
    const uint32_t cp = NextChar(text, at);
    return at == text.size() ? cp : 0;
}

void MathmlReader::Splice(TexList& list, const TexList& content) {
    if (!content.head) return;
    if (list.tail) N(list.tail).next = content.head;
    else list.head = content.head;
    list.tail = content.tail;
}

void MathmlReader::Append(TexList& list, uint32_t node) {
    N(node).next = 0;
    Splice(list, {node, node});
}

// ------------------------------------------------------------------------------------------
// Token elements
// ------------------------------------------------------------------------------------------

// The text of the element just opened, to its end, trimmed; elements in it (mglyph, HTML in an mtext)
// leave theirs.
void MathmlReader::ReadToken() {
    const size_t inside = xml_.Depth();
    token_.clear();
    while (!failed_) {
        const Token token = xml_.Next();
        if (token == Token::End && xml_.Depth() < inside) break;
        if (token == Token::Error || token == Token::Done) failed_ = true;
        if (token != Token::Text) continue;
        AppendText(token_, xml_.Text(), xml_.Cdata());
        if (token_.size() > kFormulaMaxText) tree_.full = true;
        if (tree_.full) token_.clear();
    }
    size_t end = token_.size();
    while (end > 0 && IsSpace(token_[end - 1])) end--;
    token_.resize(end);
    size_t begin = 0;
    while (begin < end && IsSpace(token_[begin])) begin++;
    token_.erase(0, begin);
}

// mi: one character in italics, a longer name upright and apart from the characters around it.
void MathmlReader::Identifier(TexList& list, uint8_t variant) {
    ReadToken();
    size_t at = 0;
    NextChar(token_, at);
    const bool name = at < token_.size();
    if (variant == kNoVariant) variant = variant_;
    if (variant == kNoVariant) variant = name ? kStyUpright : kStyItalic;
    if (!name) {
        tree_.AddText(list, TexKind::Run, variant, token_, true);
        return;
    }
    TexList word;
    tree_.AddText(word, TexKind::Run, variant, token_, true);
    N(word.tail).flags = kOperator | kFixedLimits;
    Splice(list, word);
}

// mo: a symbol, an operator's name, a delimiter, or the invisible application of a function.
void MathmlReader::Operator(TexList& list) {
    const std::string_view form = Attribute("form"), limits = Attribute("movablelimits");
    const std::string_view stretchy = Attribute("stretchy");
    const std::string_view texClass = Attribute("data-mjx-texclass");
    const bool flat = stretchy == "false";
    const bool grows = stretchy == "true" || Attribute("fence") == "true" || !texClass.empty();
    const uint8_t variant = VariantStyle(Attribute("mathvariant"));
    ReadToken();
    size_t at = 0;
    const uint32_t cp = NextChar(token_, at);
    const bool one = at == token_.size();
    if (one && cp == 0x2061) {
        ApplyFunction(list);
        return;
    }
    uint8_t fence = one && !flat ? (cp == 0 && grows ? kFenceOpens | kFenceCloses : FenceKind(cp)) : 0;
    if (one && fence == 0 && !flat && grows && (cp == '/' || cp == '\\')) fence = kFenceBetween;
    if (fence != 0) {
        if (form == "prefix" || texClass == "OPEN") fence = kFenceOpens;
        else if (form == "postfix" || texClass == "CLOSE") fence = kFenceCloses;
        else if (grows && fence == (kFenceOpens | kFenceCloses)) fence |= kFenceBetween;
        fence |= grows ? kFence | kFenceGrows : kFence;
    }
    if (cp == 0 && fence == 0) return;
    const bool letter = (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
    uint8_t style = letter && !one ? kStyUpright : kStyItalic;
    if (variant != kNoVariant) style = variant;
    TexList content;
    tree_.AddText(content, TexKind::Run, style, token_, true);
    if (!content.head) tree_.Add(content, TexKind::Run);
    TexNode& n = N(content.head);
    n.flags = static_cast<uint8_t>(kOperator | fence | (limits == "false" ? kFixedLimits : 0) | (flat ? kFlat : 0));
    n.c = cp;
    Splice(list, content);
}

// mtext: text; one of nothing but spaces is a space of the formula.
void MathmlReader::Text(TexList& list) {
    const uint8_t variant = VariantStyle(Attribute("mathvariant"));
    ReadToken();
    // No-break spaces keep the edges of the text, where XML's own are trimmed.
    size_t to = 0;
    int spaces = 0;
    for (size_t i = 0; i < token_.size(); i++) {
        const bool noBreak = token_[i] == '\xC2' && i + 1 < token_.size() && token_[i + 1] == '\xA0';
        if (noBreak) i++;
        const char c = noBreak || IsSpace(token_[i]) ? ' ' : token_[i];
        if (c == ' ') spaces++;
        token_[to++] = c;
    }
    token_.resize(to);
    if (static_cast<size_t>(spaces) == to) {
        if (to != 0) N(tree_.Add(list, TexKind::Space)).a = 250;
        return;
    }
    uint8_t style = 0;
    if (variant != kNoVariant) {
        const uint8_t weight = variant & kStyMask;
        if (weight & kStyBold) style |= kTextBold;
        if (weight == kStyBoldItalic || (weight == kStyItalic && (variant & kScrMask) == 0)) style |= kTextItalic;
    }
    tree_.AddText(list, TexKind::Text, style, token_, true);
}

// The element `name` when it is one without other elements of a formula in it; false for any other.
bool MathmlReader::Leaf(std::string_view name, TexList& list) {
    if (name == "mi" || name == "ci" || name == "csymbol") {
        Identifier(list, VariantStyle(Attribute("mathvariant")));
    } else if (name == "mn" || name == "cn") {
        const uint8_t variant = VariantStyle(Attribute("mathvariant"));
        ReadToken();
        uint8_t style = variant != kNoVariant ? variant : variant_;
        if (style == kNoVariant) style = kStyUpright;
        tree_.AddText(list, TexKind::Run, style | kNumber, token_, true);
    } else if (name == "mo") {
        Operator(list);
    } else if (name == "mtext" || name == "ms") {
        Text(list);
    } else if (name == "mspace") {
        int width = 0;
        if (Length(xml_.Attribute("width"), width) && width != 0) {
            N(tree_.Add(list, TexKind::Space)).a = static_cast<uint32_t>(width);
        }
        failed_ = !xml_.Skip();
    } else if (name == "annotation" || name == "annotation-xml" || name == "none" || name == "mprescripts" ||
               name == "maligngroup" || name == "malignmark") {
        failed_ = !xml_.Skip();
    } else {
        return false;
    }
    return true;
}

// U+2061 after a name: it is a function, also with its scripts.
void MathmlReader::ApplyFunction(TexList& list) {
    if (!list.tail) return;
    const TexKind kind = N(list.tail).kind;
    if (kind != TexKind::Run && kind != TexKind::Scripts && kind != TexKind::Limits) return;
    const uint32_t name = kind == TexKind::Run ? list.tail : N(list.tail).child[0];
    if (!name || N(name).kind != TexKind::Run || N(name).b < 2 || (N(name).style & kStyMask) != kStyUpright) return;
    const TexNode copy = N(list.tail);
    TexList moved;
    N(tree_.Add(moved, kind)) = copy;
    TexNode function;
    function.kind = TexKind::Function;
    function.child[0] = moved.head;
    N(list.tail) = function;
}

// ------------------------------------------------------------------------------------------
// Delimiters
// ------------------------------------------------------------------------------------------

// Whether delimiters around the content keep their size: characters, and scripts of them.
bool MathmlReader::IsSimple(const TexList& content) {
    for (uint32_t node = content.head; node; node = N(node).next) {
        const TexKind kind = N(node).kind;
        if (kind != TexKind::Run && kind != TexKind::Space && kind != TexKind::Text && kind != TexKind::Scripts &&
            kind != TexKind::Function) {
            return false;
        }
    }
    return true;
}

// The content between two delimiters, in parts where delimiters of one kind divide it.
uint32_t MathmlReader::Delimited(uint32_t left, uint32_t right, const TexList& content) {
    uint32_t separator = 0;
    bool divided = false, mixed = false;
    for (uint32_t node = content.head; node; node = N(node).next) {
        if (N(node).kind != TexKind::Run || !(N(node).flags & kFenceBetween)) continue;
        mixed = mixed || (divided && separator != N(node).c);
        separator = N(node).c;
        divided = true;
    }
    TexList made, cells;
    const uint32_t delimited = tree_.Add(made, TexKind::Delimited);
    uint32_t cell = tree_.Add(cells, TexKind::Cell);
    if (!divided || mixed) {
        N(cell).child[0] = content.head;
    } else {
        TexList part;
        for (uint32_t node = content.head; node;) {
            const uint32_t next = N(node).next;
            if (N(node).kind == TexKind::Run && (N(node).flags & kFenceBetween)) {
                N(cell).child[0] = part.head;
                cell = tree_.Add(cells, TexKind::Cell);
                part = TexList();
            } else {
                Append(part, node);
            }
            node = next;
        }
        N(cell).child[0] = part.head;
    }
    TexNode& n = N(delimited);
    n.a = left;
    n.b = right;
    n.c = separator;
    n.child[0] = cells.head;
    return delimited;
}

// Pairs the delimiters of a row. A bar opens at the start of the row and closes at its end; a brace
// that only one side has (cases) gets TeX's null delimiter.
void MathmlReader::Fences(TexList& list, int depth) {
    open_.clear();
    const uint32_t first = list.head, last = list.tail;
    TexList out;
    for (uint32_t node = first; node;) {
        const uint32_t next = N(node).next;
        uint8_t flags = N(node).kind == TexKind::Run ? N(node).flags : 0;
        if (!(flags & kFence)) flags = 0;
        if ((flags & kFenceOpens) && (flags & kFenceCloses)) {
            flags &= static_cast<uint8_t>(node == first ? ~kFenceCloses : node == last ? ~kFenceOpens
                                                                                      : ~(kFenceOpens | kFenceCloses));
        }
        if ((flags & kFenceOpens) && depth + static_cast<int>(open_.size()) < kFormulaMaxDepth - 1) {
            open_.push_back({out, node});
            out = TexList();
        } else if ((flags & kFenceCloses) && (!open_.empty() || (node == last && !IsTwoSided(N(node).c)))) {
            const uint32_t left = open_.empty() ? 0 : open_.back().fence;
            const bool grows = (flags & kFenceGrows) || (left && (N(left).flags & kFenceGrows));
            const TexList content = out;
            out = open_.empty() ? TexList() : open_.back().before;
            if (!open_.empty()) open_.pop_back();
            if (grows || !IsSimple(content)) {
                Append(out, Delimited(left ? N(left).c : 0, N(node).c, content));
            } else {
                if (left) Append(out, left);
                Splice(out, content);
                Append(out, node);
            }
        } else {
            Append(out, node);
        }
        node = next;
    }
    while (!open_.empty()) {
        const Open open = open_.back();
        open_.pop_back();
        const TexList content = out;
        out = open.before;
        const bool grows = (N(open.fence).flags & kFenceGrows) != 0 || !IsSimple(content);
        if (open.fence == first && open_.empty() && grows && !IsTwoSided(N(open.fence).c)) {
            Append(out, Delimited(N(open.fence).c, 0, content));
        } else {
            Append(out, open.fence);
            Splice(out, content);
        }
    }
    list = out;
}

// ------------------------------------------------------------------------------------------
// Structures
// ------------------------------------------------------------------------------------------

// The children of the element just opened, to its end, as one row. Elements nested too deep leave
// their tokens in it.
void MathmlReader::Children(TexList& list, int depth) {
    const size_t inside = xml_.Depth();
    TexList row;
    int open = 0;
    while (!failed_) {
        const Token token = xml_.Next();
        if (token == Token::End && xml_.Depth() < inside) break;
        if (token == Token::Error || token == Token::Done) failed_ = true;
        if (token == Token::Text) {
            const std::string_view text = Trimmed(xml_.Text());
            if (!text.empty()) tree_.AddText(row, TexKind::Text, 0, text, xml_.Cdata());
        }
        if (token != Token::Start) continue;
        const std::string_view name = xml_.LocalName();
        if (!Leaf(name, row)) {
            if (depth + open < kFormulaMaxDepth) Element(name, row, depth + open + 1);
        } else if (row.tail && N(row.tail).kind == TexKind::Run && (N(row.tail).flags & kFence)) {
            // Delimiters nest the elements between them as deep as elements do.
            const uint8_t flags = N(row.tail).flags;
            if ((flags & kFenceOpens) && (!(flags & kFenceCloses) || row.head == row.tail)) open++;
            else if (open > 0) open--;
        }
    }
    if (failed_ || tree_.full) return;
    bool fences = false;
    for (uint32_t node = row.head; node && !fences; node = N(node).next) {
        fences = N(node).kind == TexKind::Run && (N(node).flags & kFence);
    }
    if (fences) Fences(row, depth);
    Splice(list, row);
}

// A base with scripts or limits. A function's name takes them into the function.
void MathmlReader::Attach(TexList& list, TexKind kind, const TexList& base, const TexList& below, const TexList& above) {
    uint32_t nucleus = base.head;
    const bool only = base.head && base.head == base.tail;
    const bool function = only && N(base.head).kind == TexKind::Function && N(base.head).child[1] == 0;
    TexList made;
    const uint32_t node = tree_.Add(made, kind);
    if (function) nucleus = N(base.head).child[0];
    TexNode& n = N(node);
    n.child[0] = nucleus;
    n.child[1] = below.head;
    n.child[2] = above.head;
    if (kind == TexKind::Limits && only && N(base.head).kind == TexKind::Run &&
        (N(base.head).flags & (kOperator | kFixedLimits)) == kOperator) {
        n.flags = kMovable;
    }
    if (function) {
        N(base.head).child[0] = node;
        Splice(list, base);
    } else {
        Splice(list, made);
    }
}

// munder, mover, munderover: accents, lines and braces, else limits.
void MathmlReader::OverUnder(TexList& list, const TexList& base, const TexList& below, const TexList& above) {
    const bool over = above.head != 0;
    const TexList& mark = over ? above : below;
    const uint32_t cp = below.head && above.head ? 0 : OnlyChar(mark);
    const bool flat = cp != 0 && (N(mark.head).flags & kFlat);
    TexKind kind = TexKind::Limits;
    uint32_t character = cp;
    if (cp == (over ? 0x23DEu : 0x23DFu)) {
        kind = TexKind::OverUnder;
    } else if (cp != 0 && IsBar(cp)) {
        const bool letter = over && OnlyChar(base) != 0 && cp != 0x203E && cp != 0x2015;
        kind = over && (flat || letter) ? TexKind::Accent : TexKind::OverUnder;
        character = kind == TexKind::Accent ? 0x0305 : 0;
    } else if (over && (cp == 0x2190 || cp == 0x2192 || cp == 0x2194) && (N(mark.head).flags & kOperator)) {
        kind = flat && cp == 0x2192 ? TexKind::Accent : TexKind::OverUnder;
        if (kind == TexKind::Accent) character = 0x20D7;
    } else if (over && cp != 0 && !(cp >= 0x2190 && cp <= 0x2194) && IsAccent(cp)) {
        kind = TexKind::Accent;
    }
    if (kind == TexKind::Limits) {
        Attach(list, kind, base, below, above);
        return;
    }
    TexNode& n = N(tree_.Add(list, kind));
    n.child[0] = base.head;
    n.a = character;
    n.flags = over ? kOver : 0;
}

// mmultiscripts: a base, pairs of scripts after it, and after mprescripts pairs before it.
void MathmlReader::MultiScripts(TexList& list, int depth) {
    const size_t inside = xml_.Depth();
    TexList base, pair[2], before, after;
    bool haveBase = false, prescripts = false;
    int slot = 0;
    const auto finish = [&]() {
        if (pair[0].head || pair[1].head) {
            const TexList none;
            if (prescripts) Attach(before, TexKind::Scripts, none, pair[0], pair[1]);
            else if (after.head) Attach(after, TexKind::Scripts, none, pair[0], pair[1]);
            else Attach(after, TexKind::Scripts, base, pair[0], pair[1]);
        }
        pair[0] = pair[1] = TexList();
        slot = 0;
    };
    while (!failed_) {
        const Token token = xml_.Next();
        if (token == Token::End && xml_.Depth() < inside) break;
        if (token == Token::Error || token == Token::Done) failed_ = true;
        if (token != Token::Start) continue;
        const std::string_view name = xml_.LocalName();
        if (name == "mprescripts") {
            finish();
            prescripts = true;
            failed_ = !xml_.Skip();
            continue;
        }
        TexList& target = haveBase ? pair[slot] : base;
        if (!Leaf(name, target)) Element(name, target, depth + 1);
        if (!haveBase) haveBase = true;
        else if (++slot == 2) finish();
    }
    finish();
    Splice(list, before);
    Splice(list, after.head ? after : base);
}

// mfenced: its children between delimiters, with separators.
void MathmlReader::Fenced(TexList& list, int depth) {
    const auto character = [this](std::string_view name, uint32_t fallback) {
        return xml_.HasAttribute(name) ? FirstChar(Attribute(name)) : fallback;
    };
    const uint32_t left = character("open", '('), right = character("close", ')');
    std::string separators = xml_.HasAttribute("separators") ? Decoded(xml_.Attribute("separators")) : ",";
    size_t to = 0;
    for (const char c : separators) {
        if (!IsSpace(c)) separators[to++] = c;
    }
    separators.resize(to);
    const size_t inside = xml_.Depth();
    TexList content;
    size_t separator = 0;   // the last one is for all children that follow
    bool first = true;
    while (!failed_) {
        const Token token = xml_.Next();
        if (token == Token::End && xml_.Depth() < inside) break;
        if (token == Token::Error || token == Token::Done) failed_ = true;
        if (token != Token::Start) continue;
        if (!first && !separators.empty()) {
            size_t end = separator;
            NextChar(separators, end);
            const std::string_view text = std::string_view(separators).substr(separator, end - separator);
            tree_.AddText(content, TexKind::Run, kStyItalic, text, true);
            if (end < separators.size()) separator = end;
        }
        first = false;
        const std::string_view name = xml_.LocalName();
        if (!Leaf(name, content)) Element(name, content, depth + 1);
    }
    if (failed_ || tree_.full) return;
    Append(list, Delimited(left, right, content));
}

// A row of a table; its label is the number of an equation.
void MathmlReader::Row(TexList& rows, bool labelled, int depth, Columns& columns) {
    const size_t inside = xml_.Depth();
    TexList cells, label;
    uint32_t count = 0;
    while (!failed_) {
        const Token token = xml_.Next();
        if (token == Token::End && xml_.Depth() < inside) break;
        if (token == Token::Error || token == Token::Done) failed_ = true;
        if (token != Token::Start || xml_.LocalName() != "mtd") continue;
        if (labelled) {
            Children(label, depth);
            labelled = false;
            continue;
        }
        // Pandoc aligns the cells, not the columns.
        const std::string_view align = Attribute("columnalign");
        if (!align.empty() && !rows.head && count < kFormulaMaxColumns) columns.align[count] = Alignment(align);
        count++;
        TexList content;
        Children(content, depth);
        const uint32_t cell = tree_.Add(cells, TexKind::Cell);
        N(cell).child[0] = content.head;
    }
    if (count > columns.used) columns.used = count;
    if (label.head && cells.tail) {
        TexList content;
        content.head = content.tail = N(cells.tail).child[0];
        while (content.tail && N(content.tail).next) content.tail = N(content.tail).next;
        TexList gap;
        tree_.AddText(gap, TexKind::Run, kStyItalic, "\xE2\x80\x81\xE2\x80\x81", true);
        Splice(content, gap);
        Splice(content, label);
        N(cells.tail).child[0] = content.head;
    }
    const uint32_t row = tree_.Add(rows, TexKind::Row);
    N(row).child[0] = cells.head;
}

// mtable: a matrix, or equations: columns that pair up right and left without a gap, or one column in
// display style.
void MathmlReader::Table(TexList& list, int depth) {
    const bool display = Attribute("displaystyle") == "true";
    std::string_view aligns = xml_.Attribute("columnalign"), lines = xml_.Attribute("columnlines");
    const std::string_view spacing = Attribute("columnspacing");
    const bool close = !spacing.empty() && ToDouble(spacing) == 0;
    Columns columns;   // the last alignment is for all columns that follow
    uint8_t align = kColumnCentre;
    for (uint8_t& column : columns.align) {
        const std::string_view word = NextWord(aligns);
        if (!word.empty()) align = Alignment(word);
        column = align;
    }
    const size_t inside = xml_.Depth();
    TexList rows;
    while (!failed_) {
        const Token token = xml_.Next();
        if (token == Token::End && xml_.Depth() < inside) break;
        if (token == Token::Error || token == Token::Done) failed_ = true;
        if (token != Token::Start) continue;
        const std::string_view name = xml_.LocalName();
        if (name == "mtr" || name == "mlabeledtr") Row(rows, name == "mlabeledtr", depth, columns);
        else failed_ = !xml_.Skip();
    }
    if (failed_ || tree_.full) return;
    const uint32_t count = columns.used < kFormulaMaxColumns ? columns.used : static_cast<uint32_t>(kFormulaMaxColumns);
    bool pairs = count > 1 && (display || close);
    for (uint32_t c = 0; pairs && c < count; c++) pairs = columns.align[c] == (c % 2 ? kColumnLeft : kColumnRight);
    bool line = false;
    for (uint32_t c = 1; c < count; c++) {
        const std::string_view word = NextWord(lines);
        if (!word.empty()) line = word != "none";
        if (line) columns.align[c] |= kColumnLine;
    }
    TexNode& n = N(tree_.Add(list, TexKind::Matrix));
    n.child[0] = rows.head;
    n.a = static_cast<uint32_t>(tree_.columns.size());
    n.b = count;
    n.flags = pairs ? kPairs : count == 1 && display ? kGathered : 0;
    tree_.columns.insert(tree_.columns.end(), columns.align, columns.align + count);
}

void MathmlReader::Enclose(TexList& list, int depth) {
    std::string_view notations = xml_.Attribute("notation");
    uint8_t kinds = 0, sides = 0;
    bool radical = false;
    for (std::string_view word = NextWord(notations); !word.empty(); word = NextWord(notations)) {
        if (word == "box" || word == "roundedbox" || word == "circle") kinds |= kBox;
        else if (word == "updiagonalstrike") kinds |= kStrikeUp;
        else if (word == "downdiagonalstrike") kinds |= kStrikeDown;
        else if (word == "radical") radical = true;
        else if (word == "top") sides |= kLineOver;
        else if (word == "bottom") sides |= kLineUnder;
    }
    if (sides == (kLineOver | kLineUnder)) sides = kBox;
    kinds |= sides;
    TexList content;
    Children(content, depth);
    if (kinds == 0 && !radical) {
        Splice(list, content);
        return;
    }
    TexNode& n = N(tree_.Add(list, radical ? TexKind::Radical : TexKind::Enclose));
    n.child[0] = content.head;
    n.aux = radical ? 0 : kinds;
}

// The element just opened, to its end. What is no element of presentation markup leaves its content.
void MathmlReader::Element(std::string_view name, TexList& list, int depth) {
    struct Layout {
        const char* name;
        uint8_t arguments;
    };
    static constexpr Layout kLayouts[] = {{"msup", 2}, {"msub", 2}, {"mfrac", 2}, {"msubsup", 3}, {"mover", 2},
                                          {"munder", 2}, {"munderover", 3}, {"mroot", 2}};
    if (depth >= kFormulaMaxDepth) {
        Children(list, depth);
        return;
    }
    size_t arguments = 0;
    for (const Layout& layout : kLayouts) {
        if (name == layout.name) arguments = layout.arguments;
    }
    if (arguments != 0) {
        int thickness = 1;
        const bool bar = !Length(xml_.Attribute("linethickness"), thickness) || thickness != 0;
        const bool skewed = Attribute("bevelled") == "true";
        const size_t inside = xml_.Depth();
        TexList slots[3], rest;
        const TexList none;
        size_t slot = 0;
        while (!failed_) {
            const Token token = xml_.Next();
            if (token == Token::End && xml_.Depth() < inside) break;
            if (token == Token::Error || token == Token::Done) failed_ = true;
            if (token != Token::Start) continue;
            TexList& target = slot < arguments ? slots[slot] : rest;
            slot++;
            const std::string_view child = xml_.LocalName();
            if (!Leaf(child, target)) Element(child, target, depth + 1);
        }
        if (failed_ || tree_.full) return;
        if (name == "msup") Attach(list, TexKind::Scripts, slots[0], none, slots[1]);
        else if (name == "msub") Attach(list, TexKind::Scripts, slots[0], slots[1], none);
        else if (name == "msubsup") Attach(list, TexKind::Scripts, slots[0], slots[1], slots[2]);
        else if (name == "mover") OverUnder(list, slots[0], none, slots[1]);
        else if (name == "munder") OverUnder(list, slots[0], slots[1], none);
        else if (name == "munderover") OverUnder(list, slots[0], slots[1], slots[2]);
        else {
            TexNode& n = N(tree_.Add(list, name == "mroot" ? TexKind::Radical : TexKind::Fraction));
            n.child[0] = slots[0].head;
            n.child[1] = slots[1].head;
            if (name == "mfrac") n.aux = !bar ? kFractionNoBar : skewed ? kFractionSkewed : kFractionBar;
        }
        Splice(list, rest);
        return;
    }
    if (name == "mtable") {
        Table(list, depth);
    } else if (name == "mfenced") {
        Fenced(list, depth);
    } else if (name == "mmultiscripts") {
        MultiScripts(list, depth);
    } else if (name == "menclose") {
        Enclose(list, depth);
    } else if (name == "semantics" || name == "maction") {
        const size_t inside = xml_.Depth();
        for (bool first = true; !failed_;) {
            const Token token = xml_.Next();
            if (token == Token::End && xml_.Depth() < inside) break;
            if (token == Token::Error || token == Token::Done) failed_ = true;
            if (token != Token::Start) continue;
            const std::string_view child = xml_.LocalName();
            if (!first) failed_ = !xml_.Skip();
            else if (!Leaf(child, list)) Element(child, list, depth + 1);
            first = false;
        }
    } else if (name == "msqrt" || name == "mphantom") {
        TexList content;
        Children(content, depth);
        N(tree_.Add(list, name == "msqrt" ? TexKind::Radical : TexKind::Phantom)).child[0] = content.head;
    } else if (name == "mstyle" || name == "math") {
        const std::string_view display = Attribute("displaystyle");
        const uint8_t saved = variant_, variant = VariantStyle(Attribute("mathvariant"));
        if (variant != kNoVariant) variant_ = variant;
        TexList content;
        Children(content, depth);
        variant_ = saved;
        if (display != "true" && display != "false") {
            Splice(list, content);
        } else if (content.head) {
            TexNode& n = N(tree_.Add(list, TexKind::Style));
            n.child[0] = content.head;
            n.flags = display == "true" ? kDisplay : 0;
        }
    } else if (name == "mpadded") {
        int width = 1, height = 1, below = 1;
        const bool noWidth = Length(xml_.Attribute("width"), width) && width == 0;
        const bool noHeight = Length(xml_.Attribute("height"), height) && height == 0 &&
            Length(xml_.Attribute("depth"), below) && below == 0;
        TexList content;
        Children(content, depth);
        // How KaTeX and MathJax write \hphantom and \vphantom.
        const bool only = content.head && content.head == content.tail;
        if (only && N(content.head).kind == TexKind::Phantom && noWidth != noHeight) {
            N(content.head).aux = noWidth ? kPhantomNoWidth : kPhantomNoHeight;
        }
        Splice(list, content);
    } else {
        Children(list, depth);
    }
}

std::string MathmlReader::Read() {
    TexList formula;
    bool display = false;
    for (Token token = xml_.Next(); token != Token::Done; token = xml_.Next()) {
        if (token == Token::Error) return {};
        if (token != Token::Start) continue;
        const std::string_view name = xml_.LocalName();
        display = display || Attribute("display") == "block" || Attribute("mode") == "display";
        if (!Leaf(name, formula)) Element(name, formula, 0);
        if (failed_) return {};
    }
    return WriteTex(tree_, formula.head, display, false);
}

} // namespace

std::string MathmlToTex(std::string_view mathml) {
    if (mathml.find("annotation") != std::string_view::npos) {
        bool valid = false;
        std::string tex = Annotation(mathml, valid);
        if (!valid || !tex.empty()) return tex;
    }
    return MathmlReader(mathml).Read();
}

} // namespace rgui::doc
