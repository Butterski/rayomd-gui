// SPDX-License-Identifier: Apache-2.0
#include "doc/tex_writer.h"

#include "common/text_utils.h"
#include "core/math_layout.h"
#include "core/math_parser.h"
#include "core/omml.h"
#include "doc/xml.h"

#include <algorithm>
#include <cstring>

namespace TinyPdf::Internal {
namespace {

#include "core/math_symbols.inc"

// Symbol::flags.
constexpr uint8_t kSymbolLimits = 1;     // its scripts are limits in display style
constexpr uint8_t kSymbolBold = 2;       // \boldsymbol sets it bold
constexpr uint8_t kSymbolDelimiter = 4;  // \left and \right take it
constexpr uint8_t kSymbolNot = 8;        // \not before the command

// How the engine's TeX writes a character: as itself, or as a control word.
struct Symbol {
    uint32_t cp = 0;
    int16_t command = -1;   // index into kMathCommands, -1 for a character that stands for itself
    int16_t styled = -1;    // the command of a style the first has not: \varGamma, always italic, and \colon, which
                            // \boldsymbol sets bold as it does not ":"
    int16_t large = -1;     // the large operator that looks like it: \bigcup of \cup
    int16_t negated = -1;   // its negation: \nmid
    char ascii = 0;         // the ASCII character that gives it, 0 for none
    MathClass cls = MathClass::Ord;
    uint8_t flags = 0;
    uint8_t rank = 0;       // while the table is made: the lowest of a character's entries wins
};

const char* CommandName(int command) { return kMathCommandNames + kMathCommands[command].name; }

int FindCommand(std::string_view name) {
    int low = 0;
    int high = kMathCommandCount - 1;
    while (low <= high) {
        const int middle = (low + high) / 2;
        const int order = name.compare(CommandName(middle));
        if (order == 0) return middle;
        if (order < 0) high = middle - 1;
        else low = middle + 1;
    }
    return -1;
}

// The single character past ASCII that the engine writes for `tex`, else 0: what its table of negated
// relations gives.
uint32_t OfficeCharacter(const std::string& tex, std::string& omml, MathParseResult& parsed) {
    omml.clear();
    if (!AppendOmml(omml, tex, false, parsed)) return 0;
    const size_t begin = omml.find("<m:t>");
    const size_t end = omml.find("</m:t>");
    if (begin == std::string::npos || end == std::string::npos) return 0;
    const std::string_view text = std::string_view(omml).substr(begin + 5, end - begin - 5);
    size_t at = 0;
    const uint32_t cp = rgui::doc::NextChar(text, at);
    return cp >= 0x80 && at == text.size() ? cp : 0;
}

// The engine's own tables turned around: from the characters it typesets or writes to Office Math to
// the commands that give them.
class SymbolTable {
public:
    SymbolTable() {
        symbols_.reserve(1024);
        for (unsigned c = 0x21; c < 0x7F; c++) {
            const MathAsciiEntry& entry = kMathAscii[c - 0x20];
            if (entry.fontClass == 0) continue;
            Symbol symbol;
            symbol.ascii = static_cast<char>(c);
            symbol.cls = static_cast<MathClass>(entry.fontClass >> 3);
            symbol.flags = (entry.fontClass & 7) == 5 ? kSymbolBold : 0;
            symbol.cp = MathGlyphUnicode((entry.fontClass & 7) - 1, entry.code);
            Add(symbol, 0);
            symbol.cp = c;
            Add(symbol, 3);
        }
        for (const MathUnicodeEntry& entry : kMathUnicode) {
            Symbol symbol;
            symbol.cp = entry.cp;
            if (entry.kind == kUniCommand && Describe(entry.value, symbol)) {
                Add(symbol, 1);
            } else if (entry.kind == kUniGlyph) {
                symbol.cls = static_cast<MathClass>(entry.arg);
                Add(symbol, 1);
            }
        }
        std::string tex, omml;
        MathParseResult parsed;
        for (int index = 0; index < kMathCommandCount; index++) {
            const MathCommand& command = kMathCommands[index];
            Symbol symbol;
            if (!Describe(index, symbol)) continue;
            if (command.kind == kCmdGlyph && command.b >> 6 == 3) continue;
            if (command.kind != kCmdNegated) {
                symbol.cp = Produced(command);
                Add(symbol, 2);
                if (command.kind != kCmdComposite || symbol.cls != MathClass::Rel) continue;
                tex = "\\not\\";
                symbol.flags |= kSymbolNot;
            } else {
                tex = "\\";
            }
            tex += CommandName(index);
            symbol.cp = OfficeCharacter(tex, omml, parsed);
            Add(symbol, command.kind == kCmdNegated ? 2 : 3);
        }
        std::stable_sort(symbols_.begin(), symbols_.end(), [](const Symbol& a, const Symbol& b) {
            return a.cp != b.cp ? a.cp < b.cp : a.rank < b.rank;
        });
        symbols_.erase(std::unique(symbols_.begin(), symbols_.end(),
                                   [](const Symbol& a, const Symbol& b) { return a.cp == b.cp; }),
                       symbols_.end());
        for (int index = 0; index < kMathCommandCount; index++) {
            const MathCommand& command = kMathCommands[index];
            if (command.kind != kCmdGlyph) continue;
            const size_t at = Position(Produced(command));
            if (at == symbols_.size()) continue;
            Symbol& symbol = symbols_[at];
            const bool slanted = command.b >> 6 == 3;
            const bool bolder = symbol.ascii != 0 && !(symbol.flags & kSymbolBold) && symbol.styled < 0;
            if (slanted || bolder) symbol.styled = static_cast<int16_t>(index);
            if (command.c & 0x08) symbol.large = static_cast<int16_t>(index);
        }
        for (Symbol& symbol : symbols_) {
            if (symbol.ascii != 0 && std::strchr("()[]|/", symbol.ascii)) symbol.flags |= kSymbolDelimiter;
            for (const MathDelimWord& word : kMathDelimWords) {
                if (symbol.command == static_cast<int>(word.command)) symbol.flags |= kSymbolDelimiter;
            }
            for (int index = 0; index < kMathCommandCount && symbol.command >= 0; index++) {
                const MathCommand& command = kMathCommands[index];
                if (command.kind == kCmdNegated && (command.a | command.b << 8) == symbol.command) {
                    symbol.negated = static_cast<int16_t>(index);
                }
            }
        }
        for (char c = 0x21; c < 0x7F; c++) {
            const uint32_t cp = MathGlyphUnicode(0, static_cast<unsigned char>(c));
            if (cp >= 0x80) textAliases_.push_back({cp, c});
        }
    }

    const Symbol* Find(uint32_t cp) const {
        const size_t at = Position(cp);
        return at < symbols_.size() ? &symbols_[at] : nullptr;
    }

    // The ASCII character whose glyph in the text font stands for `cp` ('\'' for U+2019), 0 for none.
    char TextAscii(uint32_t cp) const {
        for (const TextAlias& alias : textAliases_) {
            if (alias.cp == cp) return alias.ascii;
        }
        return 0;
    }

private:
    struct TextAlias {
        uint32_t cp;
        char ascii;
    };

    // The index of the entry of `cp`, the number of entries for none.
    size_t Position(uint32_t cp) const {
        const auto at = std::lower_bound(symbols_.begin(), symbols_.end(), cp,
                                         [](const Symbol& symbol, uint32_t value) { return symbol.cp < value; });
        return at != symbols_.end() && at->cp == cp ? static_cast<size_t>(at - symbols_.begin()) : symbols_.size();
    }

    void Add(Symbol symbol, uint8_t rank) {
        const uint32_t letter = symbol.cp | 0x20;
        if (symbol.cp == 0 || (letter >= 'a' && letter <= 'z')) return;   // \ell and \complement are drawn as letters
        symbol.rank = rank;
        symbols_.push_back(symbol);
    }

    // The character of a command that is a symbol.
    static uint32_t Produced(const MathCommand& command) {
        if (command.kind == kCmdComposite) return MathCompositeUnicode(command.a);
        if (command.kind == kCmdGlyph) {
            const uint32_t cp = MathGlyphUnicode((command.b & 7) - 1, command.a);
            return cp == '|' ? 0x2223 : cp;   // \mid, which Office Math gets as the divides bar
        }
        const MathDelimBaseEntry& base = kMathDelimBase[command.a];
        if (base.base == kDelimBaseGlyph) return MathGlyphUnicode(base.font - 1, base.code);
        return base.base == kDelimBaseComposite ? MathCompositeUnicode(base.code) : 0;
    }

    // Class and flags of a command that is a symbol; false for any other.
    static bool Describe(int index, Symbol& symbol) {
        const MathCommand& command = kMathCommands[index];
        symbol.command = static_cast<int16_t>(index);
        switch (command.kind) {
        case kCmdGlyph:
        case kCmdComposite:
            symbol.cls = static_cast<MathClass>((command.b >> 3) & 7);
            symbol.flags = static_cast<uint8_t>(kSymbolBold | (command.c & 0x08 ? kSymbolLimits : 0));
            return true;
        case kCmdNegated:
            symbol.cls = MathClass::Rel;
            symbol.flags = kSymbolBold;
            return true;
        case kCmdDelimiter:
            symbol.cls = static_cast<MathClass>(command.b);
            return true;
        default:
            return false;
        }
    }

    std::vector<Symbol> symbols_;
    std::vector<TextAlias> textAliases_;
};

const SymbolTable& Symbols() {
    static const SymbolTable table;
    return table;
}

// An operator's name: `letters` with a space after the first `split` of them, or none. -1 when the
// engine has no command for it.
int FindOperator(std::string_view letters, size_t split, bool& limits) {
    limits = false;
    if (letters == "mod" && split == 0) return FindCommand("bmod");
    const int index = FindCommand(letters);
    if (index < 0 || kMathCommands[index].kind != kCmdOpName || kMathCommands[index].b != split) return -1;
    limits = kMathCommands[index].a == 1;
    return index;
}

// Whether \limits works on a command that FindOperator gave: not on \bmod, a binary operator.
bool HasLimits(int command) { return kMathCommands[command].kind == kCmdOpName; }

bool IsSymbolCommand(std::string_view name) {
    const int index = FindCommand(name);
    if (index < 0) return false;
    const uint8_t kind = kMathCommands[index].kind;
    return kind == kCmdGlyph || kind == kCmdComposite || kind == kCmdNegated || kind == kCmdDelimiter;
}

// Width in 1/1000 em of a space character in a formula, 0 for any other character.
int SpaceWidth(uint32_t cp) {
    switch (cp) {
    case ' ': return 250;
    case 0x2001: return 1000;
    case 0x205F: return 222;   // the medium mathematical space
    case 0x3000: return 1000;
    default: break;
    }
    if (cp < 0xA0 || (cp > 0xA0 && cp < 0x2000) || cp > 0x202F) return 0;
    const auto end = std::end(kMathUnicode);
    const auto at = std::lower_bound(std::begin(kMathUnicode), end, cp,
                                     [](const MathUnicodeEntry& entry, uint32_t value) { return entry.cp < value; });
    return at != end && at->cp == cp && at->kind == kUniSpace ? at->value : 0;
}

} // namespace
} // namespace TinyPdf::Internal

namespace rgui::doc {

uint32_t NextChar(std::string_view text, size_t& at) {
    if (at >= text.size()) return 0;
    const unsigned char lead = static_cast<unsigned char>(text[at]);
    if (lead < 0x80) {
        at++;
        return lead;
    }
    uint32_t cp = 0;
    size_t length = 0;
    if (!RayoMd::Text::DecodeUtf8(text, at, cp, length)) {
        at++;
        return 0xFFFD;
    }
    at += length;
    return cp;
}

namespace {

void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
        return;
    }
    if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
    } else {
        if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        }
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    }
    out += static_cast<char>(0x80 | (cp & 0x3F));
}

} // namespace

void AppendText(std::string& out, std::string_view raw, bool cdata) {
    if (!cdata) {
        AppendDecoded(out, raw);
        return;
    }
    for (size_t at = 0; at < raw.size();) AppendUtf8(out, NextChar(raw, at));
}

uint32_t FirstChar(std::string_view raw) {
    size_t at = 0;
    const uint32_t cp = !raw.empty() && raw[0] == '&' ? NextChar(Decoded(raw), at) : NextChar(raw, at);
    return cp < 0x20 || cp == 0x7F ? 0 : cp;
}

uint32_t TexTree::Add(TexList& list, TexKind kind) {
    if (nodes.size() > kFormulaMaxNodes) {
        full = true;
        nodes[0] = TexNode();
        return 0;
    }
    const uint32_t index = static_cast<uint32_t>(nodes.size());
    nodes.emplace_back();
    nodes[index].kind = kind;
    if (list.tail) nodes[list.tail].next = index;
    else list.head = index;
    list.tail = index;
    return index;
}

void TexTree::AddText(TexList& list, TexKind kind, uint8_t style, std::string_view raw, bool cdata) {
    if (text.size() + raw.size() > kFormulaMaxText) full = true;
    if (full) return;
    const size_t begin = text.size();
    AppendText(text, raw, cdata);
    for (size_t i = begin; i < text.size(); i++) {
        if (static_cast<unsigned char>(text[i]) < 0x20 || text[i] == 0x7F) text[i] = ' ';
    }
    if (text.size() == begin) return;
    if (list.tail) {
        TexNode& last = nodes[list.tail];
        if (last.kind == kind && last.style == style && last.flags == 0 && last.a + last.b == begin) {
            last.b = static_cast<uint32_t>(text.size() - last.a);
            return;
        }
    }
    const uint32_t node = Add(list, kind);
    nodes[node].style = style;
    nodes[node].a = static_cast<uint32_t>(begin);
    nodes[node].b = static_cast<uint32_t>(text.size() - begin);
}

namespace {

namespace Engine = TinyPdf::Internal;
using Engine::MathClass;
using Engine::Symbol;

constexpr uint32_t kEmptyAtom = 0x200B;       // what Office Math holds for TeX's empty group
constexpr uint32_t kNegation = 0x0338;        // the long solidus over the character before it
constexpr std::string_view kEmptyAtomText = "\xE2\x80\x8B";
constexpr std::string_view kTwoQuads = "\xE2\x80\x81\xE2\x80\x81";
constexpr int kMaxTaken = 8;                  // arguments of arguments the engine's writer nests
constexpr int kMaxPrimes = Engine::kMathMaxPrimes;

// Font commands, in the order of the engine's variants; the one a run of characters needs.
enum : int8_t {
    kFontNone = -1, kFontNormal, kFontRoman, kFontBold, kFontItalic, kFontBoldItalic, kFontBlackboard,
    kFontCalligraphic, kFontFraktur, kFontSans, kFontMono, kFontCount
};
constexpr const char* kFontCommands[kFontCount] = {"mathnormal", "mathrm", "mathbf", "mathit", "boldsymbol", "mathbb",
                                                   "mathcal", "mathfrak", "mathsf", "mathtt"};
constexpr unsigned Fonts(int8_t a) { return 1u << a; }
constexpr unsigned Fonts(int8_t a, int8_t b) { return 1u << a | 1u << b; }
constexpr unsigned kAnyFont = (1u << kFontCount) - 1;

constexpr uint8_t kBlackboardLetter = kStyUpright | kScrDoubleStruck;
constexpr uint8_t kScriptLetter = kStyUpright | kScrScript;
constexpr uint8_t kFrakturLetter = kStyUpright | kScrFraktur;

struct PlainLetter {
    uint16_t cp;
    char letter;
    uint8_t style;
};
// The letters of the mathematical alphabets that Unicode had before them.
constexpr PlainLetter kLetterlike[] = {
    {0x2102, 'C', kBlackboardLetter}, {0x210A, 'g', kScriptLetter},     {0x210B, 'H', kScriptLetter},
    {0x210C, 'H', kFrakturLetter},    {0x210D, 'H', kBlackboardLetter}, {0x210E, 'h', kStyItalic},
    {0x2110, 'I', kScriptLetter},     {0x2112, 'L', kScriptLetter},     {0x2115, 'N', kBlackboardLetter},
    {0x2119, 'P', kBlackboardLetter}, {0x211A, 'Q', kBlackboardLetter}, {0x211B, 'R', kScriptLetter},
    {0x211D, 'R', kBlackboardLetter}, {0x2124, 'Z', kBlackboardLetter}, {0x2128, 'Z', kFrakturLetter},
    {0x212C, 'B', kScriptLetter},     {0x212D, 'C', kFrakturLetter},    {0x212F, 'e', kScriptLetter},
    {0x2130, 'E', kScriptLetter},     {0x2131, 'F', kScriptLetter},     {0x2133, 'M', kScriptLetter},
    {0x2134, 'o', kScriptLetter},     {0x2145, 'D', kStyUpright},       {0x2146, 'd', kStyUpright},
    {0x2147, 'e', kStyUpright},       {0x2148, 'i', kStyUpright},       {0x2149, 'j', kStyUpright}};

// The styles of the 13 Latin alphabets from U+1D400, the five Greek from U+1D6A8 and the five sets of
// digits from U+1D7CE.
constexpr uint8_t kLatinStyles[13] = {
    kStyBold, kStyItalic, kStyBoldItalic, kScriptLetter, kScriptLetter, kFrakturLetter, kBlackboardLetter,
    kFrakturLetter, kStyUpright | kScrSans, kStyBold | kScrSans, kStyItalic | kScrSans, kStyBoldItalic | kScrSans,
    kStyUpright | kScrMono};
constexpr uint8_t kGreekStyles[5] = {kStyBold, kStyItalic, kStyBoldItalic, kStyBold, kStyBoldItalic};
constexpr uint8_t kDigitStyles[5] = {kStyBold, kBlackboardLetter, kStyUpright | kScrSans, kStyBold | kScrSans,
                                     kStyUpright | kScrMono};
constexpr uint16_t kGreekTail[7] = {0x2202, 0x03F5, 0x03D1, 0x03F0, 0x03D5, 0x03F1, 0x03D6};

// A mathematical alphanumeric character as the character it is a form of, in that form's style.
void Plain(uint32_t& cp, uint8_t& style) {
    if (cp < 0x2102) return;
    if (cp <= 0x2149) {
        for (const PlainLetter& entry : kLetterlike) {
            if (entry.cp != cp) continue;
            cp = static_cast<unsigned char>(entry.letter);
            style = entry.style;
            return;
        }
        return;
    }
    if (cp < 0x1D400 || cp > 0x1D7FF) return;
    if (cp < 0x1D6A4) {
        const uint32_t at = cp - 0x1D400;
        style = kLatinStyles[at / 52];
        cp = at % 52 < 26 ? 'A' + at % 52 : 'a' + at % 52 - 26;
    } else if (cp < 0x1D6A8) {
        style = kStyItalic;
        cp = cp == 0x1D6A4 ? 0x0131 : 'j';
    } else if (cp < 0x1D7CA) {
        const uint32_t at = (cp - 0x1D6A8) % 58;
        style = kGreekStyles[(cp - 0x1D6A8) / 58];
        if (at < 25) cp = at == 17 ? 0x0398 : 0x0391 + at;
        else if (at == 25) cp = 0x2207;
        else if (at < 51) cp = 0x03B1 + at - 26;
        else cp = kGreekTail[at - 51];
    } else if (cp >= 0x1D7CE) {
        style = kDigitStyles[(cp - 0x1D7CE) / 10];
        cp = '0' + (cp - 0x1D7CE) % 10;
    }
}

bool IsAsciiLetter(uint32_t cp) { return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z'); }
bool IsDigit(uint32_t cp) { return cp >= '0' && cp <= '9'; }
bool IsLowerGreek(uint32_t cp) {
    return (cp >= 0x03B1 && cp <= 0x03C9) || cp == 0x03D1 || cp == 0x03D5 || cp == 0x03D6 || cp == 0x03F0 ||
        cp == 0x03F1 || cp == 0x03F5;
}
bool IsUpperGreek(uint32_t cp) { return cp >= 0x0391 && cp <= 0x03A9; }

struct Range {
    uint32_t first, last;
};
// Letters of alphabets the formula fonts lack, and the marks that go with letters.
constexpr Range kForeignLetters[] = {
    {0xAA, 0xAA},     {0xBA, 0xBA},     {0xC0, 0xD6},     {0xD8, 0xF6},     {0xF8, 0x02AF},     {0x0300, 0x0337},
    {0x0339, 0x0373}, {0x0376, 0x0377}, {0x037B, 0x037D}, {0x037F, 0x0386}, {0x0388, 0x1FFF},   {0x2C00, 0x2DFF},
    {0x3005, 0x3007}, {0x3040, 0x30FF}, {0x3105, 0x318E}, {0x3400, 0x4DBF}, {0x4E00, 0xABFF},   {0xAC00, 0xD7FF},
    {0xF900, 0xFDFF}, {0xFE70, 0xFEFC}, {0xFF21, 0xFF3A}, {0xFF41, 0xFF5A}, {0xFF66, 0xFFDC},   {0x10000, 0x10FFF},
    {0x20000, 0x3FFFF}};

bool IsForeignLetter(uint32_t cp) {
    if (cp < 0xAA) return false;
    for (const Range& range : kForeignLetters) {
        if (cp < range.first) return false;
        if (cp <= range.last) return !Engine::Symbols().Find(cp);
    }
    return false;
}

// Characters that TeX has no use for: what joins and separates, the invisible operators.
bool IsIgnored(uint32_t cp) {
    return cp == 0x00AD || cp == 0x200A || cp == 0x200C || cp == 0x200D || (cp >= 0x2060 && cp <= 0x2064) ||
        (cp >= 0xFE00 && cp <= 0xFE0F) || cp == 0xFEFF;
}

// The primes a character stands for; U+2032 in a line is TeX's \prime, a symbol.
int Primes(uint32_t cp) {
    switch (cp) {
    case '\'': case 0x2019: return 1;
    case 0x2033: return 2;
    case 0x2034: return 3;
    case 0x2057: return 4;
    default: return 0;
    }
}

// The operators the engine's writer makes an m:nary of.
bool IsNary(uint32_t cp) {
    return (cp >= 0x222B && cp <= 0x2230) || cp == 0x220F || cp == 0x2210 || cp == 0x2211;
}

struct AccentName {
    uint16_t cp;
    const char* name;
};
// Accents by the combining characters of Office Math and by the spacing ones of MathML.
constexpr AccentName kAccents[] = {
    {0x0302, "hat"},   {'^', "hat"},      {0x02C6, "hat"},   {0x030C, "check"}, {0x02C7, "check"},  {0x0303, "tilde"},
    {'~', "tilde"},    {0x02DC, "tilde"}, {0x223C, "tilde"}, {0x0301, "acute"}, {0x00B4, "acute"},  {0x02CA, "acute"},
    {0x0300, "grave"}, {'`', "grave"},    {0x02CB, "grave"}, {0x0307, "dot"},   {0x02D9, "dot"},    {0x0308, "ddot"},
    {0x00A8, "ddot"},  {0x20DB, "dddot"}, {0x0306, "breve"}, {0x02D8, "breve"}, {0x0305, "bar"},    {0x0304, "bar"},
    {0x00AF, "bar"},   {0x02C9, "bar"},   {0x030A, "mathring"}, {0x02DA, "mathring"}, {0x20D7, "vec"},
    {0x2192, "overrightarrow"}, {0x2190, "overleftarrow"}, {0x20D6, "overleftarrow"}, {0x2194, "overleftrightarrow"},
    {0x20E1, "overleftrightarrow"}, {'.', "dot"}};

struct SpaceName {
    int width;
    const char* tex;
};
constexpr SpaceName kSpaces[] = {{2000, "\\qquad"}, {1000, "\\quad"}, {500, "\\enspace"}, {278, "\\;"},
                                 {250, "~"},        {222, "\\:"},     {167, "\\,"},       {-167, "\\!"}};
constexpr int kSpaceTolerance = 12;

// Writes one formula. Every structure is one primary of the engine's grammar or stands in braces where
// it must be one; arguments of one character or symbol go without braces.
class Writer {
public:
    Writer(TexTree& tree, bool office) : tree_(tree), office_(office) { out_.reserve(tree.text.size() * 2 + 64); }

    std::string Formula(uint32_t head, bool display);

private:
    // How the characters of a list are read: '&' aligns, or the list is a script.
    enum : uint8_t { kPlainList, kAlignedList, kScriptList };

    // A matrix as an environment.
    struct Environment {
        const char* name = "matrix";
        char star = 0;             // the alignment of a starred form
        bool delimited = false;    // it draws the delimiters itself
        bool columns = false;      // array: a column specification
        bool display = false;      // its cells are in the style around it
        bool braced = false;       // \name{...} rather than \begin and \end
    };

    TexNode& N(uint32_t index) { return tree_.nodes[index]; }
    std::string_view TextOf(const TexNode& n) const { return std::string_view(tree_.text).substr(n.a, n.b); }
    bool Over() const { return out_.size() > kFormulaMaxTex; }

    // ---- output -------------------------------------------------------------------------------
    void Close() {
        if (font_ == kFontNone) return;
        font_ = kFontNone;
        out_ += '}';
    }

    void Word(const char* name) {
        out_ += '\\';
        out_ += name;
        word_ = out_.size();
    }

    void Command(int index) { Word(Engine::CommandName(index)); }

    // A character that stands for itself; a letter keeps a space from a control word before it.
    void Letter(char c) {
        if (word_ == out_.size() && IsAsciiLetter(static_cast<unsigned char>(c))) out_ += ' ';
        out_ += c;
    }

    void Open(const char* command) {
        Word(command);
        out_ += '{';
        fresh_ = out_.size();
    }

    // ---- the tree -----------------------------------------------------------------------------
    bool IsOnly(uint32_t head, TexKind kind) { return head != 0 && N(head).next == 0 && N(head).kind == kind; }
    // Nothing, or what Office Math holds in the place of nothing.
    bool IsBlank(uint32_t head) {
        return head == 0 || (IsOnly(head, TexKind::Run) && TextOf(N(head)) == kEmptyAtomText);
    }
    // The only character of a list, 0 when it holds more or less.
    uint32_t OnlyChar(uint32_t head) {
        if (!IsOnly(head, TexKind::Run)) return 0;
        const std::string_view text = TextOf(N(head));
        size_t at = 0;
        const uint32_t cp = NextChar(text, at);
        return at == text.size() ? cp : 0;
    }
    bool StartsWith(uint32_t head, std::string_view text) {
        return head != 0 && N(head).kind == TexKind::Run && TextOf(N(head)).substr(0, text.size()) == text;
    }
    // The list without the first bytes of its first run.
    uint32_t DropFront(uint32_t head, size_t bytes) {
        TexNode& n = N(head);
        n.a += static_cast<uint32_t>(bytes);
        n.b -= static_cast<uint32_t>(bytes);
        return n.b ? head : n.next;
    }

    bool CharTakes(uint32_t cp, uint8_t style);
    bool MayTake(uint32_t node);
    bool IsPrimary(uint32_t node);
    bool IsArgument(uint32_t node);
    int OperatorOf(uint32_t head, bool& limits);
    static bool IsBrace(const TexNode& n) {
        return n.kind == TexKind::OverUnder && n.a == (n.flags & kOver ? 0x23DEu : 0x23DFu);
    }

    // ---- lists --------------------------------------------------------------------------------
    void List(uint32_t head, bool display, uint32_t after = 0, uint8_t mode = kPlainList);
    uint32_t Item(uint32_t at, bool display, uint32_t next);
    bool HasStyles(uint32_t head);
    void Braced(uint32_t head, bool display, uint8_t mode = kPlainList);
    void Arg(uint32_t head, bool display, bool script = false);
    void Bracket(uint32_t head);

    // ---- characters ---------------------------------------------------------------------------
    uint32_t Run(uint32_t at, uint32_t next);
    size_t UprightWord(uint32_t& node, size_t begin, size_t end, uint32_t next);
    void Character(uint32_t cp, uint8_t style, bool negated);
    void Font(unsigned fonts, bool keep);
    void Space(int width);
    void Text(std::string_view text, uint8_t style);
    void TextWords(std::string_view text);

    // ---- structures ---------------------------------------------------------------------------
    int DropPrimes(uint32_t& sup);
    bool HasPrimes(uint32_t sup);
    int LargeOperator(uint32_t head, bool sure, bool& limits);
    void ScriptPair(uint32_t sub, uint32_t sup);
    void Scripts(const TexNode& n, bool display, uint32_t next);
    void Limits(const TexNode& n, bool display, uint32_t next);
    void LimitsMode(bool wanted, bool usual);
    void Nary(const TexNode& n, bool display, uint32_t next);
    void Function(const TexNode& n, bool display, uint32_t next);
    void Name(uint32_t head, bool display);
    void OperatorName(uint32_t head, bool display, bool star);
    void Argument(uint32_t head, bool display, uint32_t next);
    void Fraction(const TexNode& n);
    void Accent(const TexNode& n, bool display);
    void Decorated(const char* command, uint32_t cp, uint32_t body, bool display);
    void OverUnder(const TexNode& n, bool display);
    void Enclose(const TexNode& n, bool display);
    bool IsDelimiter(uint32_t cp) const;
    void Delimiter(uint32_t cp);
    void Delimited(const TexNode& n, bool display);
    Environment Plan(const TexNode& matrix, bool delimited, uint32_t left, uint32_t right, bool script);
    void Matrix(const TexNode& matrix, const Environment& environment, bool display);
    bool CutTag(uint32_t& head, std::string_view& tag);
    bool CutNumber(uint32_t& head, std::string& number);
    void Flatten(uint32_t head, std::string& text);
    void Tag(std::string_view number);

    TexTree& tree_;
    std::string out_;
    const bool office_;
    size_t word_ = std::string::npos;    // where the last control word ended
    size_t fresh_ = 0;                   // where the last list began that has nothing before its first item
    int8_t font_ = kFontNone;            // the font command whose braces are open
    int8_t ambient_ = kFontNormal;       // the font without one
    bool operatorName_ = false;
    bool pairBars_ = false;              // the list has two | (or two ‖), which would pair
    bool pairDoubleBars_ = false;
    uint8_t mode_ = kPlainList;
    uint32_t after_ = 0;                 // the node written after the list
    int taken_ = 0;                      // arguments without braces around what is written
    bool tagRows_ = false;               // the matrix written is the whole formula: its rows take \tag
};

// ------------------------------------------------------------------------------------------
// What a node is to the engine's grammar
// ------------------------------------------------------------------------------------------

// The fonts that give a character its style; the lowest one but \mathnormal is the one to open.
unsigned FontsOf(uint32_t cp, uint8_t style, const Symbol* symbol) {
    const uint8_t weight = style & kStyMask;
    const bool bold = (style & kStyBold) != 0;
    const bool letter = IsAsciiLetter(cp);
    if (letter || IsDigit(cp)) {
        switch (style & kScrMask) {
        case kScrDoubleStruck: return Fonts(kFontBlackboard);
        case kScrScript: if (letter) return Fonts(kFontCalligraphic); break;
        case kScrFraktur: if (letter) return Fonts(kFontFraktur); break;
        case kScrSans: return Fonts(kFontSans);
        case kScrMono: return Fonts(kFontMono);
        default: break;
        }
        if (!letter) return bold ? Fonts(kFontBold, kFontBoldItalic) : Fonts(kFontNormal, kFontRoman);
    } else if (symbol && symbol->command >= 0 && IsUpperGreek(cp)) {
        if (weight == kStyUpright) return Fonts(kFontNormal, kFontRoman);
        if (weight == kStyItalic) {
            return symbol->styled >= 0 ? Fonts(kFontNormal, kFontRoman) | Fonts(kFontItalic) : Fonts(kFontItalic);
        }
        if (weight == kStyBold || symbol->styled >= 0) return Fonts(kFontBold, kFontBoldItalic);
    } else if (!symbol || !IsLowerGreek(cp)) {
        if (!bold) return Fonts(kFontNormal, kFontRoman);
        const bool escaped = cp == '#' || cp == '$' || cp == '%' || cp == '&' || cp == '_';
        const bool bolder = symbol && ((symbol->flags & Engine::kSymbolBold) || symbol->styled >= 0);
        return escaped || bolder ? Fonts(kFontBoldItalic) : kAnyFont;
    }
    switch (weight) {
    case kStyItalic: return Fonts(kFontNormal, kFontItalic);
    case kStyUpright: return Fonts(kFontRoman);
    case kStyBold: return Fonts(kFontBold);
    default: return Fonts(kFontBoldItalic);
    }
}

// Whether an operator before this character takes it as its argument: no relation, punctuation,
// closing delimiter or space.
bool Writer::CharTakes(uint32_t cp, uint8_t style) {
    if (!office_ || Engine::SpaceWidth(cp) != 0 || (cp == '&' && mode_ == kAlignedList)) return false;
    Plain(cp, style);
    const Symbol* symbol = Engine::Symbols().Find(cp);
    if (!symbol || !(FontsOf(cp, style, symbol) >> ambient_ & 1)) return true;   // a font command makes a group
    return symbol->cls != MathClass::Rel && symbol->cls != MathClass::Punct && symbol->cls != MathClass::Close;
}

// The same of the node after an operator; true in doubt, which costs a pair of braces.
bool Writer::MayTake(uint32_t node) {
    if (!office_ || node == 0 || N(node).kind == TexKind::Space) return false;
    if (N(node).kind != TexKind::Run) return true;
    size_t at = 0;
    return CharTakes(NextChar(TextOf(N(node)), at), N(node).style);
}

int8_t FirstFont(unsigned fonts) {
    int8_t font = kFontRoman;
    while (font < kFontCount - 1 && !(fonts >> font & 1)) font++;
    return font;
}

// Whether the node is written as one primary, so that a script or an argument needs no braces.
bool Writer::IsPrimary(uint32_t node) {
    const TexNode& n = N(node);
    switch (n.kind) {
    case TexKind::Text: case TexKind::Fraction: case TexKind::Radical: case TexKind::Accent: case TexKind::OverUnder:
    case TexKind::Matrix: case TexKind::Phantom:
        return true;
    case TexKind::Enclose:
        return n.aux != 0;
    case TexKind::Function:   // a name alone
        return !office_ && n.child[1] == 0;
    case TexKind::Delimited:
        return IsDelimiter(n.a) && IsDelimiter(n.b);
    case TexKind::Run:
        break;
    default:
        return false;
    }
    const std::string_view text = TextOf(n);
    size_t at = 0;
    uint32_t cp = NextChar(text, at);
    if (IsIgnored(cp) || Primes(cp) || Engine::SpaceWidth(cp) || (cp == ',' && (n.style & kNumber))) return false;
    size_t after = at;
    if (at == text.size() || (NextChar(text, after) == kNegation && after == text.size())) return true;
    // Several characters: a word of the text font, or a group of one font.
    bool word = true, foreign = false;
    for (at = 0; word && at < text.size();) {
        cp = NextChar(text, at);
        const bool isForeign = IsForeignLetter(cp);
        foreign = foreign || isForeign;
        word = isForeign || IsAsciiLetter(cp);
    }
    if (word && foreign) return true;
    int8_t font = kFontNone;
    for (at = 0; at < text.size();) {
        cp = NextChar(text, at);
        if (IsIgnored(cp) || cp == kEmptyAtom || Primes(cp) || Engine::SpaceWidth(cp) || IsForeignLetter(cp)) return false;
        uint8_t style = n.style;
        Plain(cp, style);
        const unsigned fonts = FontsOf(cp, style, Engine::Symbols().Find(cp));
        const bool plain = (fonts >> ambient_ & 1) != 0;
        if (font == kFontNone) {
            if (plain) return false;
            font = FirstFont(fonts);
        } else if (!(fonts >> font & 1) || (plain && !(style & kStyBold))) {
            return false;
        }
    }
    return true;
}

// Whether the node is written as one item that the engine takes as an operator's argument.
bool Writer::IsArgument(uint32_t node) {
    const TexNode& n = N(node);
    switch (n.kind) {
    case TexKind::Function:
        return true;
    case TexKind::Nary: {
        const Symbol* symbol = Engine::Symbols().Find(n.a);
        return IsNary(n.a) && symbol && symbol->command >= 0 && (n.child[1] || n.child[2]);
    }
    case TexKind::Scripts: {
        const uint32_t base = OnlyChar(n.child[0]);
        return (n.child[1] || n.child[2]) && (base == 0 || CharTakes(base, N(n.child[0]).style));
    }
    case TexKind::Limits: {
        bool limits = false;
        return OperatorOf(n.child[0], limits) >= 0 || LargeOperator(n.child[0], true, limits) >= 0;
    }
    case TexKind::OverUnder:
        return n.a == 0 || IsBrace(n);
    case TexKind::Run: {
        const uint32_t cp = OnlyChar(node);
        if (cp != 0 && (cp == '|' || cp == 0x2016 || !CharTakes(cp, n.style))) return false;
        return IsPrimary(node);
    }
    default:
        return IsPrimary(node);
    }
}

// The command of an operator whose name is all of the list, else -1.
int Writer::OperatorOf(uint32_t head, bool& limits) {
    char name[12];
    size_t size = 0, split = 0;
    limits = false;
    for (uint32_t node = head; node; node = N(node).next) {
        const TexNode& n = N(node);
        if (n.kind != TexKind::Run || (n.style & kScrMask)) return -1;
        const std::string_view text = TextOf(n);
        for (size_t at = 0; at < text.size();) {
            const uint32_t cp = NextChar(text, at);
            if (IsIgnored(cp)) continue;
            if (Engine::SpaceWidth(cp) && split == 0 && size > 0) {
                split = size;
                continue;
            }
            if (!IsAsciiLetter(cp) || (n.style & kStyMask) != kStyUpright || size == sizeof(name)) return -1;
            name[size++] = static_cast<char>(cp);
        }
    }
    return size < 2 ? -1 : Engine::FindOperator(std::string_view(name, size), split, limits);
}

// ------------------------------------------------------------------------------------------
// Lists and arguments
// ------------------------------------------------------------------------------------------

// `after`: the node written after the list when nothing closes it, for an operator at its end.
void Writer::List(uint32_t head, bool display, uint32_t after, uint8_t mode) {
    const bool savedBars = pairBars_, savedDoubleBars = pairDoubleBars_;
    const uint8_t savedMode = mode_;
    mode_ = mode;
    const uint32_t savedAfter = after_;
    after_ = after;
    // Two bars of a list become a pair of delimiters in Office Math; braces keep them characters.
    int bars = 0, doubleBars = 0;
    for (uint32_t node = head; office_ && node && (bars < 2 || doubleBars < 2); node = N(node).next) {
        if (N(node).kind != TexKind::Run) continue;
        const std::string_view text = TextOf(N(node));
        for (size_t at = text.find('|'); at != std::string_view::npos && bars < 2; at = text.find('|', at + 1)) bars++;
        for (size_t at = text.find("\xE2\x80\x96"); at != std::string_view::npos && doubleBars < 2;
             at = text.find("\xE2\x80\x96", at + 1)) {
            doubleBars++;
        }
    }
    pairBars_ = bars > 1;
    pairDoubleBars_ = doubleBars > 1;
    for (uint32_t node = head; node && !Over();) {
        const uint32_t next = N(node).next;
        node = Item(node, display, next ? next : after);
    }
    Close();
    pairBars_ = savedBars;
    pairDoubleBars_ = savedDoubleBars;
    mode_ = savedMode;
    after_ = savedAfter;
}

// Writes the node; returns the one to write after it in its list.
uint32_t Writer::Item(uint32_t at, bool display, uint32_t next) {
    const TexNode& n = N(at);
    if (n.kind == TexKind::Run) return Run(at, next);
    Close();
    switch (n.kind) {
    case TexKind::Text: Text(TextOf(n), n.style); break;
    case TexKind::Space: Space(static_cast<int32_t>(n.a)); break;
    case TexKind::Fraction: Fraction(n); break;
    case TexKind::Radical:
        Word("sqrt");
        if (n.child[1]) Bracket(n.child[1]);
        Arg(n.child[0], display);
        break;
    case TexKind::Scripts: Scripts(n, display, next); break;
    case TexKind::PreScripts:
        if (fresh_ != out_.size()) out_ += "{}";
        ScriptPair(n.child[1], n.child[2]);
        List(n.child[0], display, next);
        break;
    case TexKind::Limits: Limits(n, display, next); break;
    case TexKind::Nary: Nary(n, display, next); break;
    case TexKind::Function: Function(n, display, next); break;
    case TexKind::Delimited: Delimited(n, display); break;
    case TexKind::Accent: Accent(n, display); break;
    case TexKind::OverUnder: OverUnder(n, display); break;
    case TexKind::Matrix: Matrix(n, Plan(n, false, 0, 0, mode_ == kScriptList), display); break;
    case TexKind::Enclose: Enclose(n, display); break;
    case TexKind::Phantom:
        Word(n.aux == kPhantomNoHeight ? "hphantom" : n.aux == kPhantomNoWidth ? "vphantom" : "phantom");
        Arg(n.child[0], display);
        break;
    case TexKind::Style: {
        const bool wanted = (n.flags & kDisplay) != 0;
        if (wanted == display || !HasStyles(n.child[0])) {
            List(n.child[0], display, next);
        } else if (wanted && IsOnly(n.child[0], TexKind::Fraction) && N(n.child[0]).aux == kFractionBar) {
            Word("dfrac");
            Arg(N(n.child[0]).child[0], false);
            Arg(N(n.child[0]).child[1], false);
        } else {
            out_ += '{';
            Word(wanted ? "displaystyle" : "textstyle");
            fresh_ = out_.size();
            List(n.child[0], wanted);
            out_ += '}';
        }
        break;
    }
    default:   // Run above; Row and Cell only inside a Matrix or a Delimited
        break;
    }
    return n.next;
}

// Whether display and text style set the list differently.
bool Writer::HasStyles(uint32_t head) {
    for (uint32_t node = head; node; node = N(node).next) {
        const TexNode& n = N(node);
        if (n.kind == TexKind::Fraction || n.kind == TexKind::Limits || n.kind == TexKind::Nary) return true;
        if (n.kind == TexKind::Run) {
            const std::string_view text = TextOf(n);
            for (size_t at = 0; at < text.size();) {
                const uint32_t cp = NextChar(text, at);
                const Symbol* symbol = cp < 0x80 ? nullptr : Engine::Symbols().Find(cp);
                if (symbol && symbol->cls == MathClass::Op) return true;
            }
            continue;
        }
        for (const uint32_t child : n.child) {
            if (HasStyles(child)) return true;
        }
    }
    return false;
}

void Writer::Braced(uint32_t head, bool display, uint8_t mode) {
    Close();
    out_ += '{';
    fresh_ = out_.size();
    List(head, display, 0, mode);
    out_ += '}';
}

// One character or a control word that is a symbol: what TeX takes as an argument without braces.
bool IsToken(std::string_view body) {
    if (body[0] == '\\') {
        if (body.size() == 2 && !IsAsciiLetter(static_cast<unsigned char>(body[1]))) {
            return std::strchr("%$&#_{}|", body[1]) != nullptr;
        }
        return Engine::IsSymbolCommand(body.substr(1));
    }
    size_t at = 0;
    const uint32_t cp = NextChar(body, at);
    return at == body.size() && (cp >= 0x80 || !std::strchr("[]'^_~", static_cast<char>(cp)));
}

// A list as an argument, its braces left out where TeX needs none. An empty `script` keeps its empty
// atom, as TeX attaches no empty script.
void Writer::Arg(uint32_t head, bool display, bool script) {
    Close();
    const size_t mark = out_.size();
    const bool afterWord = word_ == mark;
    if (!IsBlank(head)) {
        Braced(head, display, script ? kScriptList : kPlainList);
    } else {
        out_ += script && head ? "{{}}" : "{}";
        return;
    }
    constexpr size_t kLongestToken = 32;
    const size_t length = out_.size() - mark - 2;
    if (length == 0 || length > kLongestToken) return;
    const std::string_view body = std::string_view(out_).substr(mark + 1, length);
    if (!IsToken(body)) return;
    const bool word = word_ == mark + 1 + length;
    const bool space = afterWord && IsAsciiLetter(static_cast<unsigned char>(body[0]));
    out_.pop_back();
    if (space) out_[mark] = ' ';
    else out_.erase(mark, 1);
    word_ = word ? out_.size() : std::string::npos;
    fresh_ = std::string::npos;
}

// An optional argument; one that holds a "]" needs braces, as the first one ends it.
void Writer::Bracket(uint32_t head) {
    out_ += '[';
    const size_t mark = out_.size();
    fresh_ = mark;
    List(head, false, 0, kScriptList);
    if (out_.find(']', mark) != std::string::npos) {
        out_.insert(mark, 1, '{');
        out_ += '}';
    }
    out_ += ']';
}

// ------------------------------------------------------------------------------------------
// Characters
// ------------------------------------------------------------------------------------------

// A run's characters; returns the node after it, or after what a word that continues past it took.
uint32_t Writer::Run(uint32_t at, uint32_t next) {
    const uint8_t runStyle = N(at).style;
    const std::string_view text = TextOf(N(at));
    size_t looked = 0;   // the end of the word already looked at
    for (size_t i = 0; i < text.size() && !Over();) {
        const size_t begin = i;
        const uint32_t cp = NextChar(text, i);
        if (cp == '&' && mode_ == kAlignedList) {
            Close();
            out_ += '&';
            fresh_ = out_.size();
            continue;
        }
        if (cp == kEmptyAtom) {
            Close();
            out_ += "{}";
            continue;
        }
        if (IsIgnored(cp)) continue;
        if (int width = Engine::SpaceWidth(cp)) {
            size_t after = i;
            if (width == 1000 && Engine::SpaceWidth(NextChar(text, after)) == 1000) {
                width = 2000;
                i = after;
            }
            Close();
            Space(width);
            continue;
        }
        if (const int primes = Primes(cp)) {
            Close();
            out_.append(static_cast<size_t>(primes), '\'');
            continue;
        }
        if (cp == '|' || cp == 0x2016) {
            Close();
            const bool pair = cp == '|' ? pairBars_ : pairDoubleBars_;
            if (pair) out_ += '{';
            out_ += cp == '|' ? "|" : "\\|";
            if (pair) out_ += '}';
            continue;
        }
        if (begin >= looked && (IsAsciiLetter(cp) || IsForeignLetter(cp))) {
            bool foreign = !IsAsciiLetter(cp);
            for (looked = i; looked < text.size();) {
                size_t after = looked;
                const uint32_t letter = NextChar(text, after);
                if (!IsAsciiLetter(letter)) {
                    if (!IsForeignLetter(letter)) break;
                    foreign = true;
                }
                looked = after;
            }
            if (foreign) {
                Close();
                Text(text.substr(begin, looked - begin), runStyle & kStyBold ? kTextBold : 0);
                i = looked;
                continue;
            }
            if (looked - begin > 1 && (runStyle & (kStyMask | kScrMask)) == kStyUpright && ambient_ != kFontRoman) {
                uint32_t node = at;
                const size_t end = UprightWord(node, begin, looked, next);
                if (node != at) return end < N(node).b ? DropFront(node, end) : N(node).next;
                if (end != begin) {
                    i = looked = end;
                    continue;
                }
            }
        }
        size_t after = i;
        const bool negated = NextChar(text, after) == kNegation;
        if (negated) i = after;
        Character(cp, runStyle, negated);
    }
    return N(at).next;
}

// The upright word at [begin, end) of the run `node`: an operator's name as its command, words joined
// by a hyphen, which may go on in the runs after it, as the name of an operator. Returns where it
// ends, in `node` then; `begin` when it is neither.
size_t Writer::UprightWord(uint32_t& node, size_t begin, size_t end, uint32_t next) {
    const uint8_t style = N(node).style;
    const std::string_view word = TextOf(N(node)).substr(begin, end - begin);
    const uint32_t first = node;
    const size_t mark = out_.size() + (font_ != kFontNone ? 1 : 0);
    const auto letters = [this](uint32_t run, size_t at) {
        const std::string_view text = TextOf(N(run));
        size_t stop = at;
        while (stop < text.size() && IsAsciiLetter(static_cast<unsigned char>(text[stop]))) stop++;
        return stop - at > 1 ? text.substr(at, stop - at) : std::string_view();
    };
    bool joined = false;
    for (;;) {
        const std::string_view text = TextOf(N(node));
        char hyphen = 0;
        uint32_t part = node;
        size_t at = end + 1;
        if (end < text.size()) {
            hyphen = text[end];
        } else if (const uint32_t middle = N(node).next) {
            const TexNode& between = N(middle);
            part = between.next;
            at = 0;
            if (office_ && between.kind == TexKind::Run && between.b == 1 && part && N(part).kind == TexKind::Run &&
                N(part).style == style) {
                hyphen = TextOf(between)[0];
            }
        }
        if (hyphen != '-' && hyphen != '*') break;
        const std::string_view more = letters(part, at);
        if (more.empty()) break;
        if (!joined) {
            Close();
            Open("operatorname");
            out_ += word;
            joined = true;
        }
        out_ += hyphen;
        out_ += more;
        node = part;
        end = at + more.size();
    }
    bool limits = false;
    const int command = joined ? -1 : Engine::FindOperator(word, 0, limits);
    if (!joined && command < 0) return begin;
    const std::string_view text = TextOf(N(node));
    size_t at = end;
    const bool negated = !joined && NextChar(text, at) == kNegation;
    if (negated) end = at;
    at = end;
    const bool taken = end < text.size() ? CharTakes(NextChar(text, at), style)
                       : node == first   ? MayTake(next)
                       : N(node).next    ? MayTake(N(node).next)
                                         : MayTake(after_);
    Close();
    if (negated) Word("not");
    if (joined) out_ += '}';
    else Command(command);
    if (taken) {   // without an argument in Office Math, so in braces, or it would take one
        out_.insert(mark, 1, '{');
        out_ += '}';
    }
    return end;
}

// One character in its style; `negated`: struck through.
void Writer::Character(uint32_t cp, uint8_t style, bool negated) {
    Plain(cp, style);
    const bool alphanumeric = IsAsciiLetter(cp) || IsDigit(cp);
    const Symbol* const symbol = alphanumeric ? nullptr : Engine::Symbols().Find(cp);
    Font(FontsOf(cp, style, symbol), (style & kStyBold) != 0);
    if (negated && symbol && symbol->negated >= 0) {
        Command(symbol->negated);
        return;
    }
    if (negated) Word("not");
    if (alphanumeric) {
        Letter(static_cast<char>(cp));
        return;
    }
    switch (cp) {
    case '#': case '$': case '%': case '&': case '_': case '{': case '}':
        out_ += '\\';
        out_ += static_cast<char>(cp);
        return;
    case '^': out_ += "\\text{^}"; return;
    case '~': Word("sim"); return;
    case '-': case '*':
        out_ += static_cast<char>(cp);
        return;
    case ',':
        out_ += style & kNumber ? "{,}" : ",";
        return;
    default:
        break;
    }
    const bool italic = (style & kStyMask) == kStyItalic || (style & kStyMask) == kStyBoldItalic;
    const bool styled = symbol && symbol->styled >= 0 &&
        (IsUpperGreek(cp) ? italic && font_ != kFontItalic : (style & kStyBold) != 0 && font_ == kFontBoldItalic);
    if (styled) {
        Command(symbol->styled);
    } else if (symbol && symbol->ascii != 0 && !(operatorName_ && symbol->ascii == '*')) {
        out_ += symbol->ascii;
    } else if (symbol && symbol->command >= 0) {
        if (symbol->flags & Engine::kSymbolNot) Word("not");
        Command(symbol->command);
    } else {
        AppendUtf8(out_, cp);
    }
}

// Opens a font command for the next character unless the open one, or the font without one, does.
// `keep`: stay in the open one even when the character needs none.
void Writer::Font(unsigned fonts, bool keep) {
    const bool plain = (fonts >> ambient_ & 1) != 0;
    if (font_ != kFontNone && (fonts >> font_ & 1) && (keep || !plain)) return;
    Close();
    if (plain) return;
    const int8_t font = FirstFont(fonts);
    Open(kFontCommands[font]);
    font_ = font;
}

// A space of `width` 1/1000 em.
void Writer::Space(int width) {
    for (const SpaceName& space : kSpaces) {
        if (width < space.width - kSpaceTolerance || width > space.width + kSpaceTolerance) continue;
        if (space.tex[0] == '\\' && IsAsciiLetter(static_cast<unsigned char>(space.tex[1]))) Word(space.tex + 1);
        else out_ += space.tex;
        return;
    }
    if (width > -kSpaceTolerance && width < kSpaceTolerance) return;
    const unsigned size = static_cast<unsigned>(width < 0 ? -width : width);
    out_ += "\\hspace{";
    if (width < 0) out_ += '-';
    out_ += std::to_string(size / 1000);
    if (unsigned rest = size % 1000) {
        out_ += '.';
        for (unsigned unit = 100; rest != 0; rest %= unit, unit /= 10) out_ += static_cast<char>('0' + rest / unit);
    }
    out_ += "em}";
}

void Writer::Text(std::string_view text, uint8_t style) {
    const bool both = style == (kTextBold | kTextItalic);
    Open(style & kTextBold ? "textbf" : style & kTextItalic ? "textit" : "text");
    if (both) Open("textit");
    TextWords(text);
    if (both) out_ += '}';
    out_ += '}';
}

// Text inside \text{...}. A word of ASCII characters is typed as such, also where the text font's
// glyph for one stands for another character (the quote of "don't").
void Writer::TextWords(std::string_view text) {
    constexpr uint32_t kEllipsis = 0x2026;
    bool space = false;
    for (size_t i = 0; i < text.size() && !Over();) {
        if (text[i] == ' ') {
            out_ += space ? '~' : ' ';
            space = true;
            i++;
            continue;
        }
        space = false;
        size_t end = text.find(' ', i);
        if (end == std::string_view::npos) end = text.size();
        bool ascii = true;
        for (size_t at = i; ascii && at < end;) {
            const uint32_t cp = NextChar(text, at);
            ascii = cp < 0x80 || cp == kEllipsis || Engine::Symbols().TextAscii(cp) != 0;
        }
        while (i < end) {
            const size_t begin = i;
            const uint32_t cp = NextChar(text, i);
            if (cp >= 0x80) {
                if (!ascii) out_ += text.substr(begin, i - begin);
                else if (cp == kEllipsis) out_ += "\\ldots{}";
                else out_ += Engine::Symbols().TextAscii(cp);
                continue;
            }
            if (cp == '\\') {
                out_ += "\\textbackslash{}";
                continue;
            }
            if (std::strchr("%$&#_{}~", static_cast<char>(cp))) out_ += '\\';
            out_ += static_cast<char>(cp);
        }
    }
}

// ------------------------------------------------------------------------------------------
// Scripts, operators and functions
// ------------------------------------------------------------------------------------------

// The primes a superscript starts with, taken off it; none is left of one that holds nothing else.
int Writer::DropPrimes(uint32_t& sup) {
    if (sup == 0 || N(sup).kind != TexKind::Run) return 0;
    const std::string_view text = TextOf(N(sup));
    int primes = 0;
    size_t dropped = 0;
    for (size_t at = 0; at < text.size(); dropped = at) {
        const uint32_t cp = NextChar(text, at);
        const int count = cp == 0x2032 ? 1 : Primes(cp);
        if (count == 0) break;
        if (primes < kMaxPrimes) primes += count;
    }
    if (primes == 0) return 0;
    sup = DropFront(sup, dropped);
    if (IsBlank(sup)) sup = 0;
    return primes < kMaxPrimes ? primes : kMaxPrimes;
}

bool Writer::HasPrimes(uint32_t sup) {
    if (sup == 0 || N(sup).kind != TexKind::Run) return false;
    size_t at = 0;
    const uint32_t cp = NextChar(TextOf(N(sup)), at);
    return cp == 0x2032 || Primes(cp) != 0;
}

void Writer::ScriptPair(uint32_t sub, uint32_t sup) {
    const int primes = DropPrimes(sup);
    if (sub) {
        out_ += '_';
        Arg(sub, false, true);
    }
    out_.append(static_cast<size_t>(primes), '\'');
    if (sup) {
        out_ += '^';
        Arg(sup, false, true);
    }
}

// \limits or \nolimits where the engine would not do what is wanted.
void Writer::LimitsMode(bool wanted, bool usual) {
    if (wanted != usual) Word(wanted ? "limits" : "nolimits");
}

// The command of a list that is one large operator, else -1. `sure`: a character that is also a binary
// operator is the large one, as only that has limits, or scripts below and above.
int Writer::LargeOperator(uint32_t head, bool sure, bool& limits) {
    const Symbol* symbol = Engine::Symbols().Find(OnlyChar(head));
    if (!symbol || (N(head).style & kStyBold)) return -1;
    const bool large = symbol->cls != MathClass::Op && symbol->large >= 0;
    limits = large || (symbol->flags & Engine::kSymbolLimits);
    return large ? (sure ? symbol->large : -1) : symbol->cls == MathClass::Op ? symbol->command : -1;
}

void Writer::Scripts(const TexNode& n, bool display, uint32_t next) {
    const uint32_t base = n.child[0];
    if (!n.child[1] && !n.child[2]) {
        List(base, display, next);
        return;
    }
    const bool usual = display && !HasPrimes(n.child[2]);
    bool limits = false;
    if (IsBlank(base)) {
        if (fresh_ != out_.size()) out_ += "{}";
    } else if (const int command = OperatorOf(base, limits); command >= 0) {
        const bool taken = MayTake(next);
        if (taken) out_ += '{';
        Command(command);
        if (taken) out_ += '}';
        else LimitsMode(false, limits && usual);
    } else if (const int large = LargeOperator(base, n.child[1] && n.child[2], limits); large >= 0) {
        const bool nary = office_ && IsNary(OnlyChar(base));   // braces: with its scripts it would be an m:nary
        if (nary) out_ += '{';
        Command(large);
        if (nary) out_ += '}';
        else LimitsMode(false, limits && usual);
    } else if (N(base).next == 0 && IsPrimary(base) && !IsBrace(N(base))) {
        Item(base, display, 0);
        Close();
    } else {
        Braced(base, display);
    }
    ScriptPair(n.child[1], n.child[2]);
}

// Limits under and over a base: scripts of an operator or a brace, a labelled arrow, else \underset and
// \overset.
void Writer::Limits(const TexNode& n, bool display, uint32_t next) {
    const uint32_t base = n.child[0], under = n.child[1], over = n.child[2];
    if (!under && !over) {
        List(base, display, next);
        return;
    }
    if (!HasPrimes(over)) {
        const bool movable = (n.flags & kMovable) != 0;
        bool limits = false;
        if (const int command = OperatorOf(base, limits); command >= 0 && Engine::HasLimits(command)) {
            const bool taken = MayTake(next);
            if (taken) out_ += '{';
            Command(command);
            LimitsMode(!movable || !limits || display, limits && display);
            ScriptPair(under, over);
            if (taken) out_ += '}';
            return;
        }
        const int large = LargeOperator(base, true, limits);
        if (large >= 0 && !(office_ && IsNary(OnlyChar(base)))) {
            Command(large);
            LimitsMode(!movable || !limits || display, limits && display);
            ScriptPair(under, over);
            return;
        }
        if (base && N(base).next == 0 && IsBrace(N(base))) {
            Item(base, display, 0);
            ScriptPair(under, over);
            return;
        }
    }
    const uint32_t arrow = OnlyChar(base);
    if (arrow == 0x2192 || arrow == 0x2190) {
        Word(arrow == 0x2192 ? "xrightarrow" : "xleftarrow");
        if (under) Bracket(under);
        Arg(over, false, true);
        return;
    }
    if (over) {
        Word("overset");
        Arg(over, false, true);
    }
    if (under) {
        if (over) out_ += '{';
        Word("underset");
        Arg(under, false, true);
    }
    Arg(base, display);
    if (under && over) out_ += '}';
}

// An n-ary operator, its scripts and its argument. One without scripts, and one the engine's writer
// makes no m:nary of, is a symbol before the rest of its list.
void Writer::Nary(const TexNode& n, bool display, uint32_t next) {
    const uint32_t argument = n.child[0], sub = n.child[1], sup = n.child[2];
    const Symbol* symbol = Engine::Symbols().Find(n.a);
    const int command = !symbol ? -1 : symbol->large >= 0 ? symbol->large : symbol->command;
    const bool large = command >= 0 && (symbol->large >= 0 || symbol->cls == MathClass::Op);
    const bool scripts = sub || sup;
    const bool wanted = (n.flags & kUnderOver) != 0;
    const bool takes = office_ && scripts && large && IsNary(n.a) && !HasPrimes(sup);
    if (scripts && wanted && !large) Open("mathop");
    if (large) Command(command);
    else if (n.a != 0) Character(n.a, kStyItalic, false);
    Close();
    if (scripts && wanted && !large) out_ += '}';
    if (scripts && (large || wanted)) {
        LimitsMode(wanted, display && (!large || symbol->large >= 0 || (symbol->flags & Engine::kSymbolLimits)));
    }
    ScriptPair(sub, sup);
    if (takes) Argument(argument, display, next);
    else List(argument, display, next);
}

void Writer::Function(const TexNode& n, bool display, uint32_t next) {
    Name(n.child[0], display);
    if (IsBlank(n.child[1])) {
        if (n.child[1] || MayTake(next)) out_ += "{}";
        return;
    }
    // \bmod is a binary operator, or none at the start of a list: neither takes another one as it stands.
    bool limits = false;
    const int command = OperatorOf(n.child[0], limits);
    const Symbol* symbol = Engine::Symbols().Find(OnlyChar(n.child[1]));
    if (command >= 0 && !Engine::HasLimits(command) && symbol && symbol->cls == MathClass::Bin) Braced(n.child[1], display);
    else Argument(n.child[1], display, next);
}

// A function's name with its scripts or limits, so that TeX takes the next item as its argument.
void Writer::Name(uint32_t head, bool display) {
    const bool under = IsOnly(head, TexKind::Limits);
    const bool scripts = under || IsOnly(head, TexKind::Scripts);
    const uint32_t name = scripts ? N(head).child[0] : head;
    bool limits = false;
    const int command = OperatorOf(name, limits);
    if (command >= 0 && (!under || Engine::HasLimits(command))) {
        Command(command);
    } else {
        limits = under && display;
        Word("operatorname");
        if (limits) out_ += '*';
        const int8_t savedFont = ambient_;
        const bool saved = operatorName_;
        ambient_ = kFontRoman;
        operatorName_ = true;
        if (IsBlank(name)) out_ += "{}";
        else Braced(name, display);
        ambient_ = savedFont;
        operatorName_ = saved;
    }
    if (!scripts) return;
    const uint32_t sub = N(head).child[1], sup = N(head).child[2];
    if (sub || sup) LimitsMode(under, limits && display && !HasPrimes(sup));
    ScriptPair(sub, sup);
}

// The argument Office Math gives an operator: the one item TeX takes, more of them in braces. Arguments
// of arguments nest only as deep as the engine's writer follows them.
void Writer::Argument(uint32_t head, bool display, uint32_t next) {
    if (taken_ >= kMaxTaken) {
        if (!IsBlank(head)) List(head, display, next);
        return;
    }
    if (IsBlank(head)) {
        if (MayTake(next)) out_ += "{}";
        return;
    }
    taken_++;
    if (N(head).next == 0 && IsArgument(head)) {
        Item(head, display, next);
        Close();
    } else {
        Braced(head, display);
    }
    taken_--;
}

// ------------------------------------------------------------------------------------------
// Fractions, accents, boxes, delimiters
// ------------------------------------------------------------------------------------------

void Writer::Fraction(const TexNode& n) {
    if (n.aux == kFractionBar) {
        Word("frac");
        Arg(n.child[0], false);
        Arg(n.child[1], false);
        return;
    }
    out_ += '{';
    fresh_ = out_.size();
    if (n.aux == kFractionSkewed) {
        out_ += '^';
        Arg(n.child[0], false, true);
        out_ += "/{}_";
        Arg(n.child[1], false, true);
    } else {
        if (!IsBlank(n.child[0])) List(n.child[0], false);
        if (n.aux == kFractionLinear) out_ += '/';
        else Word("atop");
        fresh_ = n.aux == kFractionLinear ? std::string::npos : out_.size();
        if (!IsBlank(n.child[1])) List(n.child[1], false);
    }
    out_ += '}';
}

void Writer::Accent(const TexNode& n, bool display) {
    for (const AccentName& accent : kAccents) {
        if (accent.cp != n.a) continue;
        // One character has the accent of the font; a longer body one that grows.
        const bool wide = !IsBlank(n.child[0]) && OnlyChar(n.child[0]) == 0;
        if (wide && std::strcmp(accent.name, "hat") == 0) Word("widehat");
        else if (wide && std::strcmp(accent.name, "tilde") == 0) Word("widetilde");
        else Word(accent.name);
        Arg(n.child[0], display);
        return;
    }
    Decorated("overset", n.a, n.child[0], display);
}

// A character over or under a body that TeX has no command for.
void Writer::Decorated(const char* command, uint32_t cp, uint32_t body, bool display) {
    if (cp == 0) {
        Braced(body, display);
        return;
    }
    Open(command);
    Character(cp, kStyItalic, false);
    Close();
    out_ += '}';
    Arg(body, display);
}

void Writer::OverUnder(const TexNode& n, bool display) {
    const bool over = (n.flags & kOver) != 0;
    if (n.a == 0 || IsBrace(n)) {
        Word(n.a == 0 ? (over ? "overline" : "underline") : (over ? "overbrace" : "underbrace"));
        Arg(n.child[0], display);
    } else if (over && (n.a == 0x2190 || n.a == 0x2192 || n.a == 0x2194)) {
        Word(n.a == 0x2190 ? "overleftarrow" : n.a == 0x2192 ? "overrightarrow" : "overleftrightarrow");
        Arg(n.child[0], display);
    } else {
        Decorated(over ? "overset" : "underset", n.a, n.child[0], display);
    }
}

void Writer::Enclose(const TexNode& n, bool display) {
    size_t open = 0;
    const auto add = [&](const char* command) {
        Open(command);
        open++;
    };
    if (n.aux & kBox) add("boxed");
    if (n.aux & kLineOver) add("overline");
    if (n.aux & kLineUnder) add("underline");
    if ((n.aux & (kStrikeUp | kStrikeDown)) == (kStrikeUp | kStrikeDown)) add("xcancel");
    else if (n.aux & kStrikeUp) add("cancel");
    else if (n.aux & kStrikeDown) add("bcancel");
    if (!IsBlank(n.child[0])) List(n.child[0], display);
    out_.append(open, '}');
}

// Whether \left and \right take the character; 0 is their null delimiter.
bool Writer::IsDelimiter(uint32_t cp) const {
    if (cp == 0 || cp == '<' || cp == '>' || cp == 0x2223 || cp == 0x2225) return true;
    const Symbol* symbol = Engine::Symbols().Find(cp);
    return symbol && (symbol->flags & Engine::kSymbolDelimiter);
}

void Writer::Delimiter(uint32_t cp) {
    switch (cp) {
    case 0: out_ += '.'; return;
    case '{': out_ += "\\{"; return;
    case '}': out_ += "\\}"; return;
    case '<': Word("langle"); return;
    case '>': Word("rangle"); return;
    case 0x2223: out_ += '|'; return;
    case 0x2016: case 0x2225: out_ += "\\|"; return;
    default: break;
    }
    const Symbol* symbol = Engine::Symbols().Find(cp);
    if (symbol->ascii != 0) out_ += symbol->ascii;
    else Command(symbol->command);
}

void Writer::Delimited(const TexNode& n, bool display) {
    const uint32_t cell = n.child[0];
    if (cell && N(cell).next == 0) {
        const uint32_t content = N(cell).child[0];
        if (n.a == '(' && n.b == ')' && IsOnly(content, TexKind::Fraction) && N(content).aux == kFractionNoBar) {
            Word("binom");
            Arg(N(content).child[0], false);
            Arg(N(content).child[1], false);
            return;
        }
        if (IsOnly(content, TexKind::Matrix)) {
            const Environment environment = Plan(N(content), true, n.a, n.b, false);
            if (environment.delimited) {
                Matrix(N(content), environment, display);
                return;
            }
        }
    }
    // A character that is no delimiter stands beside the null one.
    const bool left = IsDelimiter(n.a), right = IsDelimiter(n.b);
    const bool fence = left || right;
    if (!left) {
        Character(n.a, kStyItalic, false);
        Close();
    }
    if (fence) {
        Word("left");
        Delimiter(left ? n.a : 0);
    }
    for (uint32_t part = cell; part && !Over(); part = N(part).next) {
        fresh_ = fence ? out_.size() : std::string::npos;
        if (!IsBlank(N(part).child[0])) List(N(part).child[0], display);
        if (N(part).next == 0) break;
        if (IsDelimiter(n.c) && fence) {
            Word("middle");
            Delimiter(n.c);
        } else if (n.c != 0) {
            Character(n.c, kStyItalic, false);
            Close();
        }
    }
    if (fence) {
        Word("right");
        Delimiter(right ? n.b : 0);
    }
    if (!right) {
        Character(n.b, kStyItalic, false);
        Close();
    }
}

// ------------------------------------------------------------------------------------------
// Matrices, equations, numbers
// ------------------------------------------------------------------------------------------

struct DelimitedMatrix {
    uint32_t left, right;
    const char* name;
    const char* starred;
};
constexpr DelimitedMatrix kDelimitedMatrices[] = {{'(', ')', "pmatrix", "pmatrix*"},
                                                  {'[', ']', "bmatrix", "bmatrix*"},
                                                  {'{', '}', "Bmatrix", "Bmatrix*"},
                                                  {'|', '|', "vmatrix", "vmatrix*"},
                                                  {0x2016, 0x2016, "Vmatrix", "Vmatrix*"}};

// The environment that a matrix is, between the delimiters `left` and `right` when `delimited`.
Writer::Environment Writer::Plan(const TexNode& matrix, bool delimited, uint32_t left, uint32_t right, bool script) {
    Environment environment;
    const char* cases = !delimited ? nullptr : left == '{' && right == 0 ? "cases" : left == 0 && right == '}' ? "rcases"
                                                                                                             : nullptr;
    if (matrix.flags & kEquations) {
        size_t columns = 1;
        for (uint32_t row = matrix.child[0]; row; row = N(row).next) {
            size_t marks = 1;
            for (uint32_t node = N(row).child[0] ? N(N(row).child[0]).child[0] : 0; node; node = N(node).next) {
                if (N(node).kind != TexKind::Run) continue;
                const std::string_view text = TextOf(N(node));
                marks += static_cast<size_t>(std::count(text.begin(), text.end(), '&'));
            }
            columns = std::max(columns, marks);
        }
        if (cases && columns <= 2) {
            environment.name = cases;
            environment.delimited = true;
        } else {
            environment.name = columns == 1 ? "gathered" : "aligned";
            environment.display = true;
        }
        return environment;
    }
    if (matrix.flags & (kPairs | kGathered)) {
        environment.name = matrix.flags & kPairs ? "aligned" : "gathered";
        environment.display = true;
        return environment;
    }
    const uint8_t first = matrix.b ? tree_.columns[matrix.a] : static_cast<uint8_t>(kColumnCentre);
    bool uniform = !(first & kColumnLine);
    for (uint32_t c = 1; c < matrix.b; c++) uniform = uniform && tree_.columns[matrix.a + c] == first;
    if (!uniform) {
        environment.name = "array";
        environment.columns = true;
        return environment;
    }
    if (cases && first == kColumnLeft && matrix.b > 1) {
        environment.name = cases;
        environment.delimited = true;
        return environment;
    }
    if (script && !delimited && matrix.b == 1 && first == kColumnCentre) {
        environment.name = "substack";
        environment.braced = true;
        return environment;
    }
    environment.star = first == kColumnLeft ? 'l' : first == kColumnRight ? 'r' : '\0';
    environment.name = environment.star ? "matrix*" : "matrix";
    if (!delimited) return environment;
    for (const DelimitedMatrix& entry : kDelimitedMatrices) {
        if (entry.left != left || entry.right != right) continue;
        environment.name = environment.star ? entry.starred : entry.name;
        environment.delimited = true;
    }
    return environment;
}

void Writer::Matrix(const TexNode& matrix, const Environment& environment, bool display) {
    const bool tags = tagRows_ && environment.display;
    tagRows_ = false;
    const bool pairs = (matrix.flags & kPairs) != 0;
    if (environment.braced) {
        Open(environment.name);
    } else {
        Open("begin");
        out_ += environment.name;
        out_ += '}';
    }
    if (environment.star) {
        out_ += '[';
        out_ += environment.star;
        out_ += ']';
    }
    // The columns there are: those declared, and those of a row that holds more. One row must hold them all.
    uint32_t columns = matrix.b, held = 0;
    for (uint32_t row = matrix.child[0]; row; row = N(row).next) {
        uint32_t cells = 0;
        for (uint32_t cell = N(row).child[0]; cell; cell = N(cell).next) {
            cells++;
            if (!IsBlank(N(cell).child[0])) held = std::max(held, cells);
        }
        columns = std::max(columns, cells);
    }
    if (environment.columns) {
        out_ += '{';
        for (uint32_t c = 0; c < columns; c++) {
            const uint8_t column = c < matrix.b ? tree_.columns[matrix.a + c] : static_cast<uint8_t>(kColumnCentre);
            if (column & kColumnLine) out_ += '|';
            const uint8_t align = column & kColumnMask;
            out_ += align == kColumnLeft ? 'l' : align == kColumnRight ? 'r' : 'c';
        }
        out_ += '}';
        held = columns;
    }
    for (uint32_t row = matrix.child[0]; row && !Over(); row = N(row).next) {
        const bool first = row == matrix.child[0];
        if (!first) out_ += "\\\\";
        uint32_t last = 0, count = 0;
        for (uint32_t cell = N(row).child[0]; cell; cell = N(cell).next) {
            count++;
            if (!IsBlank(N(cell).child[0])) last = count;
        }
        if (first && held < columns && !(matrix.flags & kEquations)) last = columns;
        uint32_t cell = N(row).child[0];
        const size_t begin = out_.size();
        for (uint32_t c = 0; c < last; c++) {
            if (c) out_ += '&';
            const size_t mark = out_.size();
            fresh_ = mark;
            if (cell) {
                uint32_t head = N(cell).child[0];
                cell = N(cell).next;
                if (IsBlank(head)) continue;
                // What aligned puts there itself: an empty atom before a left column, the gap before a pair.
                if (pairs && c % 2 == 1 && StartsWith(head, kEmptyAtomText)) {
                    head = DropFront(head, kEmptyAtomText.size());
                    fresh_ = std::string::npos;
                } else if (pairs && c >= 2 && c % 2 == 0 && StartsWith(head, kTwoQuads)) {
                    head = DropFront(head, kTwoQuads.size());
                }
                std::string_view tag;
                std::string number;
                bool tagged = false;
                if (tags && c + 1 == last) {
                    tagged = CutTag(head, tag);
                    if (!tagged && (matrix.flags & kNumbered) && CutNumber(head, number)) {
                        tagged = true;
                        tag = number;
                    }
                }
                List(head, environment.display && display, 0, matrix.flags & kEquations ? kAlignedList : kPlainList);
                if (tagged) Tag(tag);
            }
        }
        if (last == 0 && !first && N(row).next == 0) out_ += "{}";   // else TeX drops an empty last row
        // After "\\" a "[" would start a length, a "*" its star.
        if (!first && begin < out_.size() && (out_[begin] == '[' || out_[begin] == '*')) {
            out_.insert(begin, 1, ' ');
            if (word_ != std::string::npos) word_++;
        }
    }
    if (environment.braced) {
        out_ += '}';
    } else {
        Open("end");
        out_ += environment.name;
        out_ += '}';
    }
}

// The number at the end of a list as RayoMD writes TeX's \tag: two quads and "(1)" in the text font.
bool Writer::CutTag(uint32_t& head, std::string_view& tag) {
    uint32_t third = 0, second = 0, last = head;
    if (!last) return false;
    for (; N(last).next; last = N(last).next) {
        third = second;
        second = last;
    }
    if (!second || N(last).kind != TexKind::Text || N(last).style != 0 || N(second).kind != TexKind::Run) return false;
    const std::string_view text = TextOf(N(last)), gap = TextOf(N(second));
    if (text.size() < 3 || text.front() != '(' || text.back() != ')' || gap.size() < kTwoQuads.size() ||
        gap.substr(gap.size() - kTwoQuads.size()) != kTwoQuads) {
        return false;
    }
    tag = text;
    N(second).next = 0;
    N(second).b -= static_cast<uint32_t>(kTwoQuads.size());
    if (N(second).b == 0) {
        if (third) N(third).next = 0;
        else head = 0;
    }
    return true;
}

// The number of an equation that Word keeps in an equation array: what follows the "#".
bool Writer::CutNumber(uint32_t& head, std::string& number) {
    for (uint32_t node = head, before = 0; node; before = node, node = N(node).next) {
        if (N(node).kind != TexKind::Run) continue;
        const std::string_view text = TextOf(N(node));
        const size_t at = text.find('#');
        if (at == std::string_view::npos) continue;
        number = text.substr(at + 1);
        Flatten(N(node).next, number);
        N(node).next = 0;
        N(node).b = static_cast<uint32_t>(at);
        if (at == 0) {
            if (before) N(before).next = 0;
            else head = 0;
        }
        return !number.empty();
    }
    return false;
}

// The characters of a list and of what it holds.
void Writer::Flatten(uint32_t head, std::string& text) {
    for (uint32_t node = head; node; node = N(node).next) {
        const TexNode& n = N(node);
        if (n.kind == TexKind::Run || n.kind == TexKind::Text) {
            text += TextOf(n);
            continue;
        }
        if (n.kind == TexKind::Delimited && n.a) AppendUtf8(text, n.a);
        for (const uint32_t child : n.child) Flatten(child, text);
        if (n.kind == TexKind::Delimited && n.b) AppendUtf8(text, n.b);
    }
}

// \tag of a number, which writes its parentheses itself.
void Writer::Tag(std::string_view number) {
    const bool parentheses = number.size() > 2 && number.front() == '(' && number.back() == ')';
    Word("tag");
    out_ += parentheses ? "{" : "*{";
    TextWords(parentheses ? number.substr(1, number.size() - 2) : number);
    out_ += '}';
}

std::string Writer::Formula(uint32_t head, bool display) {
    std::string_view tag;
    std::string number;
    bool tagged = display && CutTag(head, tag);
    if (IsOnly(head, TexKind::Matrix) && display) {
        const TexNode& matrix = N(head);
        const uint32_t row = matrix.child[0];
        if (row && N(row).next) {
            tagRows_ = !tagged;
        } else if (const uint32_t cell = row ? N(row).child[0] : 0) {
            // An array of one row, as Word and MathJax write a numbered equation, needs no environment.
            const bool numbered = (matrix.flags & kNumbered) != 0 && CutNumber(N(cell).child[0], number);
            if (numbered) tag = number;
            if (numbered || (!tagged && N(cell).next == 0 && CutTag(N(cell).child[0], tag))) {
                tagged = true;
                const char* const name = Plan(matrix, false, 0, 0, false).name;
                if (std::strcmp(name, "aligned") != 0) head = N(cell).child[0];
            }
        }
    }
    List(head, display);
    if (tagged) Tag(tag);
    return Over() ? std::string() : std::move(out_);
}

} // namespace

bool IsAccent(uint32_t cp) {
    return std::any_of(std::begin(kAccents), std::end(kAccents), [cp](const AccentName& accent) { return accent.cp == cp; });
}

std::string WriteTex(TexTree& tree, uint32_t head, bool display, bool office) {
    return tree.full ? std::string() : Writer(tree, office).Formula(head, display);
}

} // namespace rgui::doc
