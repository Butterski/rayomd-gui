// SPDX-License-Identifier: Apache-2.0
#include "doc/css.h"

#include "doc/xml.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <unordered_map>

namespace rgui::doc {
namespace {

// ---- characters and words ---------------------------------------------------------------------------

bool IsSpace(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }
char Lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
bool IsNameByte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
           static_cast<unsigned char>(c) >= 0x80;
}

// Whether `text` is `word`, which is lower case, in any case.
bool Is(std::string_view text, std::string_view word) {
    if (text.size() != word.size()) return false;
    for (size_t i = 0; i < text.size(); i++) {
        if (Lower(text[i]) != word[i]) return false;
    }
    return true;
}

std::string_view Trimmed(std::string_view text) {
    while (!text.empty() && IsSpace(text.front())) text.remove_prefix(1);
    while (!text.empty() && IsSpace(text.back())) text.remove_suffix(1);
    return text;
}

// The end of the string whose opening quote is at text[at]: after its closing quote, or at the line's end,
// where an unclosed one ends.
size_t StringEnd(std::string_view text, size_t at) {
    const char quote = text[at];
    for (size_t i = at + 1; i < text.size(); i++) {
        if (text[i] == '\\') i++;
        else if (text[i] == quote) return i + 1;
        else if (text[i] == '\n') return i;
    }
    return text.size();
}

// The first of the characters `stops` from text[at] on that is in no string and in no brackets opened
// after `at`; text.size() for none.
size_t FindOutside(std::string_view text, size_t at, std::string_view stops) {
    size_t depth = 0;
    while (at < text.size()) {
        const char c = text[at];
        if (depth == 0 && stops.find(c) != std::string_view::npos) return at;
        if (c == '"' || c == '\'') {
            at = StringEnd(text, at);
            continue;
        }
        if (c == '\\') at++;
        else if (c == '(' || c == '[' || c == '{') depth++;
        else if ((c == ')' || c == ']' || c == '}') && depth > 0) depth--;
        at++;
    }
    return text.size();
}

// The next component of a value: a word, a string, a function with its arguments, "," or "/". Empty at
// the end.
std::string_view NextWord(std::string_view& rest) {
    size_t i = 0;
    while (i < rest.size() && IsSpace(rest[i])) i++;
    const size_t begin = i;
    if (i < rest.size() && (rest[i] == ',' || rest[i] == '/')) {
        i++;
    } else if (i < rest.size() && (rest[i] == '"' || rest[i] == '\'')) {
        i = StringEnd(rest, i);
    } else {
        i = FindOutside(rest, i, " \n\t\r\f,/");
    }
    const std::string_view word = rest.substr(begin, i - begin);
    rest.remove_prefix(i);
    return word;
}

// ---- colours ----------------------------------------------------------------------------------------

// The 148 named colours of CSS Color 4, sorted, and their values in the same order.
constexpr char kColorNames[] =
    "aliceblue antiquewhite aqua aquamarine azure beige bisque black blanchedalmond blue blueviolet "
    "brown burlywood cadetblue chartreuse chocolate coral cornflowerblue cornsilk crimson cyan "
    "darkblue darkcyan darkgoldenrod darkgray darkgreen darkgrey darkkhaki darkmagenta "
    "darkolivegreen darkorange darkorchid darkred darksalmon darkseagreen darkslateblue "
    "darkslategray darkslategrey darkturquoise darkviolet deeppink deepskyblue dimgray dimgrey "
    "dodgerblue firebrick floralwhite forestgreen fuchsia gainsboro ghostwhite gold goldenrod gray "
    "green greenyellow grey honeydew hotpink indianred indigo ivory khaki lavender lavenderblush "
    "lawngreen lemonchiffon lightblue lightcoral lightcyan lightgoldenrodyellow lightgray lightgreen "
    "lightgrey lightpink lightsalmon lightseagreen lightskyblue lightslategray lightslategrey "
    "lightsteelblue lightyellow lime limegreen linen magenta maroon mediumaquamarine mediumblue "
    "mediumorchid mediumpurple mediumseagreen mediumslateblue mediumspringgreen mediumturquoise "
    "mediumvioletred midnightblue mintcream mistyrose moccasin navajowhite navy oldlace olive "
    "olivedrab orange orangered orchid palegoldenrod palegreen paleturquoise palevioletred "
    "papayawhip peachpuff peru pink plum powderblue purple rebeccapurple red rosybrown royalblue "
    "saddlebrown salmon sandybrown seagreen seashell sienna silver skyblue slateblue slategray "
    "slategrey snow springgreen steelblue tan teal thistle tomato turquoise violet wheat white "
    "whitesmoke yellow yellowgreen";
constexpr uint32_t kColorValues[] = {
    0xf0f8ff, 0xfaebd7, 0x00ffff, 0x7fffd4, 0xf0ffff, 0xf5f5dc, 0xffe4c4, 0x000000, 0xffebcd, 0x0000ff, 0x8a2be2, 0xa52a2a,
    0xdeb887, 0x5f9ea0, 0x7fff00, 0xd2691e, 0xff7f50, 0x6495ed, 0xfff8dc, 0xdc143c, 0x00ffff, 0x00008b, 0x008b8b, 0xb8860b,
    0xa9a9a9, 0x006400, 0xa9a9a9, 0xbdb76b, 0x8b008b, 0x556b2f, 0xff8c00, 0x9932cc, 0x8b0000, 0xe9967a, 0x8fbc8f, 0x483d8b,
    0x2f4f4f, 0x2f4f4f, 0x00ced1, 0x9400d3, 0xff1493, 0x00bfff, 0x696969, 0x696969, 0x1e90ff, 0xb22222, 0xfffaf0, 0x228b22,
    0xff00ff, 0xdcdcdc, 0xf8f8ff, 0xffd700, 0xdaa520, 0x808080, 0x008000, 0xadff2f, 0x808080, 0xf0fff0, 0xff69b4, 0xcd5c5c,
    0x4b0082, 0xfffff0, 0xf0e68c, 0xe6e6fa, 0xfff0f5, 0x7cfc00, 0xfffacd, 0xadd8e6, 0xf08080, 0xe0ffff, 0xfafad2, 0xd3d3d3,
    0x90ee90, 0xd3d3d3, 0xffb6c1, 0xffa07a, 0x20b2aa, 0x87cefa, 0x778899, 0x778899, 0xb0c4de, 0xffffe0, 0x00ff00, 0x32cd32,
    0xfaf0e6, 0xff00ff, 0x800000, 0x66cdaa, 0x0000cd, 0xba55d3, 0x9370db, 0x3cb371, 0x7b68ee, 0x00fa9a, 0x48d1cc, 0xc71585,
    0x191970, 0xf5fffa, 0xffe4e1, 0xffe4b5, 0xffdead, 0x000080, 0xfdf5e6, 0x808000, 0x6b8e23, 0xffa500, 0xff4500, 0xda70d6,
    0xeee8aa, 0x98fb98, 0xafeeee, 0xdb7093, 0xffefd5, 0xffdab9, 0xcd853f, 0xffc0cb, 0xdda0dd, 0xb0e0e6, 0x800080, 0x663399,
    0xff0000, 0xbc8f8f, 0x4169e1, 0x8b4513, 0xfa8072, 0xf4a460, 0x2e8b57, 0xfff5ee, 0xa0522d, 0xc0c0c0, 0x87ceeb, 0x6a5acd,
    0x708090, 0x708090, 0xfffafa, 0x00ff7f, 0x4682b4, 0xd2b48c, 0x008080, 0xd8bfd8, 0xff6347, 0x40e0d0, 0xee82ee, 0xf5deb3,
    0xffffff, 0xf5f5f5, 0xffff00, 0x9acd32,
};

struct NameWord {
    uint16_t offset;
    uint8_t size;
};
constexpr std::array<NameWord, std::size(kColorValues)> MakeColorWords() {
    std::array<NameWord, std::size(kColorValues)> words{};
    size_t count = 0;
    size_t start = 0;
    for (size_t at = 0; at < sizeof kColorNames; at++) {
        if (kColorNames[at] != ' ' && kColorNames[at] != '\0') continue;
        words[count++] = {static_cast<uint16_t>(start), static_cast<uint8_t>(at - start)};
        start = at + 1;
    }
    return words;
}
constexpr auto kColorWords = MakeColorWords();

int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = Lower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

uint32_t Channel(double value, double scale) {
    value *= scale;
    return value >= 255 ? 255 : value > 0 ? static_cast<uint32_t>(value + 0.5) : 0;
}

// "rgb(...)" or "rgba(...)", with commas or without, numbers or percentages.
bool ParseRgb(std::string_view arguments, Color& color) {
    uint32_t channels[4] = {0, 0, 0, 255};
    size_t count = 0;
    while (true) {
        std::string_view word = NextWord(arguments);
        if (word == "," || word == "/") continue;
        if (word.empty()) break;
        size_t length = 0;
        const double value = ToDouble(word, &length);
        const std::string_view unit = word.substr(length);
        if (length == 0 || count == 4 || (!unit.empty() && unit != "%")) return false;
        channels[count] = Channel(value, unit.empty() ? (count == 3 ? 255 : 1) : 2.55);
        count++;
    }
    if (count < 3) return false;
    color = channels[3] << 24 | channels[0] << 16 | channels[1] << 8 | channels[2];
    return true;
}

bool ParseColor(std::string_view word, Color& color) {
    if (word.empty()) return false;
    if (word[0] == '#') {
        uint32_t value = 0;
        for (size_t i = 1; i < word.size(); i++) {
            const int digit = HexDigit(word[i]);
            if (digit < 0 || word.size() > 9) return false;
            value = value << 4 | static_cast<uint32_t>(digit);
        }
        const auto twice = [&](int shift) { return (value >> shift & 15) * 17; };
        switch (word.size()) {
        case 4: color = kBlack | twice(8) << 16 | twice(4) << 8 | twice(0); return true;
        case 5: color = twice(0) << 24 | twice(12) << 16 | twice(8) << 8 | twice(4); return true;
        case 7: color = kBlack | value; return true;
        case 9: color = value << 24 | value >> 8; return true;
        default: return false;
        }
    }
    const size_t open = word.find('(');
    if (open != std::string_view::npos) {
        if (word.back() != ')' || (!Is(word.substr(0, open), "rgb") && !Is(word.substr(0, open), "rgba"))) return false;
        return ParseRgb(word.substr(open + 1, word.size() - open - 2), color);
    }
    if (Is(word, "transparent")) {
        color = 0;
        return true;
    }
    char lower[24];
    if (word.size() > sizeof lower) return false;
    for (size_t i = 0; i < word.size(); i++) lower[i] = Lower(word[i]);
    const std::string_view name(lower, word.size());
    const auto text = [](const NameWord& w) { return std::string_view(kColorNames + w.offset, w.size); };
    const auto found = std::lower_bound(kColorWords.begin(), kColorWords.end(), name,
                                        [&](const NameWord& w, std::string_view wanted) { return text(w) < wanted; });
    if (found == kColorWords.end() || text(*found) != name) return false;
    color = kBlack | kColorValues[found - kColorWords.begin()];
    return true;
}

// ---- declarations -----------------------------------------------------------------------------------

// The longhands the cascade picks a value for; the four sides of one follow each other in the order top,
// right, bottom, left.
enum Property : uint8_t {
    kFamily, kSize, kWeight, kSlant, kColor, kAlign, kLineHeight, kIndent, kWhiteSpace, kListStyle, kDecoration, kDisplay,
    kBackground, kVerticalAlign, kWidth, kHeight, kMaxWidth, kMinWidth, kRatio, kGap, kWrap, kBreakBefore, kBreakAfter, kCollapse,
    kDirection,
    // Where a line starts and ends: its left or right by the direction.
    kMarginStart, kMarginEnd, kPaddingStart, kPaddingEnd, kBorderWidthStart, kBorderWidthEnd,
    kMargin, kPadding = kMargin + 4, kBorderWidth = kPadding + 4, kBorderStyle = kBorderWidth + 4,
    kBorderColor = kBorderStyle + 4, kProperties = kBorderColor + 4, kVariable = kProperties,
};
Property Side(Property first, size_t side) { return static_cast<Property>(first + side); }

struct Value {
    // Formula: a length to be worked out for the element (Calculator).
    enum class Kind : uint8_t { Keyword, Length, Color, Family, Current, Formula, Inherit, Initial, Unset };
    Kind kind = Kind::Keyword;
    uint8_t keyword = 0;       // the property's enumerator, flag or level
    Length length;             // Unit::None: a number without a unit
    Color color = 0;
    std::string_view text;     // a font-family's list, a formula or a variable's value as written
};

struct Declaration {
    Property property = kFamily;
    bool important = false;
    Value value;
    std::string_view name;     // a variable's
};

Value Keyword(uint8_t keyword) {
    Value value;
    value.keyword = keyword;
    return value;
}
template <typename Enum>
Value KeywordOf(Enum keyword) { return Keyword(static_cast<uint8_t>(keyword)); }

struct Word {
    const char* name;
    uint8_t keyword;
};
template <size_t N>
bool FindKeyword(const Word (&words)[N], std::string_view text, Value& value) {
    for (const Word& word : words) {
        if (Is(text, word.name)) {
            value = Keyword(word.keyword);
            return true;
        }
    }
    return false;
}

constexpr uint8_t U(Display v) { return static_cast<uint8_t>(v); }
constexpr uint8_t U(WhiteSpace v) { return static_cast<uint8_t>(v); }
constexpr uint8_t U(ListStyle v) { return static_cast<uint8_t>(v); }
constexpr uint8_t U(Align v) { return static_cast<uint8_t>(v); }

constexpr uint8_t kFlex = 0x80;   // beside a Display: its items lie `gap` apart
constexpr Word kDisplays[] = {
    {"block", U(Display::Block)}, {"inline", U(Display::Inline)}, {"none", U(Display::None)},
    {"list-item", U(Display::ListItem)}, {"inline-block", U(Display::InlineBlock)}, {"table", U(Display::Table)},
    {"inline-table", U(Display::Table)}, {"table-row", U(Display::TableRow)}, {"table-cell", U(Display::TableCell)},
    {"table-row-group", U(Display::TableGroup)}, {"table-footer-group", U(Display::TableGroup)},
    {"table-header-group", U(Display::TableHeader)}, {"table-caption", U(Display::Block)},
    {"table-column", U(Display::None)}, {"table-column-group", U(Display::None)}, {"flow-root", U(Display::Block)},
    {"flex", U(Display::Block) | kFlex}, {"grid", U(Display::Block)}, {"inline-flex", U(Display::InlineBlock) | kFlex},
    {"inline-grid", U(Display::InlineBlock)}, {"run-in", U(Display::Inline)}, {"contents", U(Display::Inline)},
};
constexpr Word kWhiteSpaces[] = {
    {"normal", U(WhiteSpace::Normal)}, {"nowrap", U(WhiteSpace::NoWrap)}, {"pre", U(WhiteSpace::Pre)},
    {"pre-wrap", U(WhiteSpace::PreWrap)}, {"pre-line", U(WhiteSpace::PreWrap)}, {"break-spaces", U(WhiteSpace::PreWrap)},
};
constexpr Word kListStyles[] = {
    {"none", U(ListStyle::None)}, {"disc", U(ListStyle::Disc)}, {"circle", U(ListStyle::Circle)},
    {"square", U(ListStyle::Square)}, {"decimal", U(ListStyle::Decimal)}, {"lower-alpha", U(ListStyle::LowerAlpha)},
    {"lower-latin", U(ListStyle::LowerAlpha)}, {"upper-alpha", U(ListStyle::UpperAlpha)},
    {"upper-latin", U(ListStyle::UpperAlpha)}, {"lower-roman", U(ListStyle::LowerRoman)},
    {"upper-roman", U(ListStyle::UpperRoman)}, {"decimal-leading-zero", U(ListStyle::Decimal)},
};
constexpr uint8_t kStart = 0x10, kEnd = 0x20;
constexpr Word kAligns[] = {
    {"left", U(Align::Left)}, {"start", kStart}, {"center", U(Align::Center)}, {"right", U(Align::Right)},
    {"end", kEnd}, {"justify", U(Align::Justify)},
};
constexpr Word kDirections[] = {{"ltr", 0}, {"rtl", 1}};
constexpr Word kWraps[] = {{"normal", 0}, {"break-word", 0}, {"anywhere", 1}};
constexpr Word kWeights[] = {{"normal", 0}, {"bold", 1}, {"bolder", 1}, {"lighter", 0}};
constexpr Word kSlants[] = {{"normal", 0}, {"italic", 1}, {"oblique", 1}};
// Sizes in sixteenths of the root's; the last two are steps from the parent's.
constexpr uint8_t kSmaller = 254, kLarger = 255;
constexpr Word kSizes[] = {
    {"xx-small", 9}, {"x-small", 10}, {"small", 13}, {"medium", 16}, {"large", 18}, {"x-large", 24}, {"xx-large", 32},
    {"xxx-large", 48}, {"smaller", kSmaller}, {"larger", kLarger},
};
enum : uint8_t { kBaseline, kSub, kSuper, kTop, kMiddle, kBottom };
constexpr Word kVerticals[] = {
    {"baseline", kBaseline}, {"sub", kSub}, {"super", kSuper}, {"top", kTop}, {"text-top", kTop}, {"middle", kMiddle},
    {"bottom", kBottom}, {"text-bottom", kBottom},
};
enum : uint8_t { kBreakAuto, kBreakAlways, kBreakAvoid };
constexpr Word kBreaks[] = {
    {"auto", kBreakAuto}, {"always", kBreakAlways}, {"page", kBreakAlways}, {"left", kBreakAlways}, {"right", kBreakAlways},
    {"recto", kBreakAlways}, {"verso", kBreakAlways}, {"avoid", kBreakAvoid}, {"avoid-page", kBreakAvoid},
};
constexpr Word kBorderStyles[] = {
    {"none", 0}, {"hidden", 0}, {"solid", 1}, {"dotted", 1}, {"dashed", 1}, {"double", 1}, {"groove", 1}, {"ridge", 1},
    {"inset", 1}, {"outset", 1},
};
// In quarters of a point.
constexpr Word kBorderWidths[] = {{"thin", 3}, {"medium", 9}, {"thick", 15}};
enum : uint8_t { kUnderline = 1, kStrike = 2 };

constexpr float kMaxLength = 100000;
constexpr double kMaxSize = 1000;      // a font size, in points

float Clamped(double value, double low, double high) {
    return static_cast<float>(value >= high ? high : value > low ? value : low);
}

// A number with a unit or none, or "auto".
bool ParseLength(std::string_view word, Length& length) {
    if (Is(word, "auto")) {
        length = {0, Length::Unit::Auto};
        return true;
    }
    size_t digits = 0;
    double value = ToDouble(word, &digits);
    if (digits == 0) return false;
    const std::string_view unit = word.substr(digits);
    Length::Unit kind = Length::Unit::Points;
    if (unit.empty()) kind = value == 0 ? Length::Unit::Points : Length::Unit::None;
    else if (Is(unit, "em")) kind = Length::Unit::Em;
    else if (unit == "%") kind = Length::Unit::Percent;
    else if (Is(unit, "px")) value *= 0.75;
    else if (Is(unit, "pt")) value *= 1;
    else if (Is(unit, "rem")) kind = Length::Unit::Rem;
    else if (Is(unit, "ex") || Is(unit, "ch")) kind = Length::Unit::Em, value *= 0.5;
    else if (Is(unit, "in")) value *= 72;
    else if (Is(unit, "cm")) value *= 72 / 2.54;
    else if (Is(unit, "mm")) value *= 72 / 25.4;
    else if (Is(unit, "pc")) value *= 12;
    else return false;
    length = {Clamped(value, -kMaxLength, kMaxLength), kind};
    return true;
}

// Whether `word` is a length that depends on more than a font size.
bool IsFormula(std::string_view word) {
    if (word.size() > 2 && Is(word.substr(word.size() - 2), "vw")) return true;
    const size_t open = word.find('(');
    if (open == std::string_view::npos || word.back() != ')') return false;
    const std::string_view name = word.substr(0, open);
    return Is(name, "calc") || Is(name, "min") || Is(name, "max") || Is(name, "clamp") || Is(name, "var");
}

// Works out formulas: calc(), min(), max() and clamp() of numbers and lengths, with var().
class Calculator {
public:
    // Points for 1em, 1rem and 1vw, and for 100%.
    Calculator(const CssVariables* variables, double em, double rem, double vw, double whole)
        : variables_(variables), em_(em), rem_(rem), vw_(vw), whole_(whole) {}

    // False for what is no formula, mixes numbers with lengths or takes too much work.
    bool Of(std::string_view text, Value& value) {
        Amount amount;
        if (!Sum(text, 0, amount) || !(amount.value >= -kMaxLength && amount.value <= kMaxLength)) return false;
        value = Value();
        value.kind = Value::Kind::Length;
        value.length = {static_cast<float>(amount.value), amount.length ? Length::Unit::Points : Length::Unit::None};
        return true;
    }

private:
    struct Amount {
        double value = 0;
        bool length = false;
    };
    static constexpr int kMaxDepth = 16;

    bool Sum(std::string_view text, int depth, Amount& sum) {
        Amount product;
        char sign = '+', times = 0;
        bool any = false;
        for (;;) {
            text = Trimmed(text);
            Amount term;
            if (steps_++ > 256 || depth > kMaxDepth || !Term(text, depth, term)) return false;
            if (times == 0) {
                product = term;
            } else if (times == '*') {
                if (product.length && term.length) return false;
                product = {product.value * term.value, product.length || term.length};
            } else {
                if (term.length || term.value == 0) return false;
                product.value /= term.value;
            }
            text = Trimmed(text);
            times = !text.empty() && (text[0] == '*' || text[0] == '/') ? text[0] : 0;
            if (times == 0) {
                if (any && sum.length != product.length) return false;
                sum = {sum.value + (sign == '-' ? -product.value : product.value), product.length};
                any = true;
                if (text.empty()) return true;
                sign = text[0];
                if (sign != '+' && sign != '-') return false;
            }
            text.remove_prefix(1);
        }
    }

    // The number, length, function or bracket `text` begins with, which is taken off it.
    bool Term(std::string_view& text, int depth, Amount& term) {
        size_t open = 0;
        while (open < text.size() && IsNameByte(text[open])) open++;
        if (open < text.size() && text[open] == '(' && (open == 0 || !(text[0] >= '0' && text[0] <= '9'))) {
            const std::string_view name = text.substr(0, open);
            const size_t close = FindOutside(text, open + 1, ")");
            if (close == text.size()) return false;
            const std::string_view inside = text.substr(open + 1, close - open - 1);
            text.remove_prefix(close + 1);
            return Function(name, inside, depth + 1, term);
        }
        size_t digits = 0;
        term.value = ToDouble(text, &digits);
        if (digits == 0) return false;
        size_t end = digits;
        while (end < text.size() && (IsNameByte(text[end]) || text[end] == '%') && text[end] != '-') end++;
        const std::string_view word = text.substr(0, end), unit = text.substr(digits, end - digits);
        text.remove_prefix(end);
        if (unit.empty()) return true;
        term.length = true;
        if (Is(unit, "vw")) {
            term.value *= vw_;
            return true;
        }
        Length length;
        if (!ParseLength(word, length)) return false;
        term.value = length.value * (length.unit == Length::Unit::Em        ? em_
                                     : length.unit == Length::Unit::Rem     ? rem_
                                     : length.unit == Length::Unit::Percent ? whole_ / 100
                                                                            : 1.0);
        return true;
    }

    bool Function(std::string_view name, std::string_view inside, int depth, Amount& result) {
        if (Is(name, "var")) {
            const size_t comma = FindOutside(inside, 0, ",");
            const std::string_view wanted = Trimmed(inside.substr(0, comma));
            if (variables_) {
                for (const auto& variable : *variables_) {
                    if (variable.first == wanted) return Sum(variable.second, depth, result);
                }
            }
            return comma < inside.size() && Sum(inside.substr(comma + 1), depth, result);
        }
        if (name.empty() || Is(name, "calc")) return Sum(inside, depth, result);
        const bool least = Is(name, "min"), most = Is(name, "max"), clamp = Is(name, "clamp");
        if (!least && !most && !clamp) return false;
        Amount low;
        size_t count = 0;
        for (size_t at = 0; at <= inside.size(); count++) {
            const size_t end = FindOutside(inside, at, ",");
            Amount one;
            if (!Sum(inside.substr(at, end - at), depth, one) || (count > 0 && one.length != result.length)) return false;
            at = end + 1;
            if (count == 0) low = one;
            // clamp(a, b, c) is max(a, min(b, c)).
            if (count == 0 || (clamp && count == 1) || ((least || clamp) ? one.value < result.value : one.value > result.value)) result = one;
        }
        if (clamp && low.value > result.value) result = low;
        return !clamp || count == 3;
    }

    const CssVariables* variables_;
    double em_, rem_, vw_, whole_;
    int steps_ = 0;
};

bool ParseSize(std::string_view word, Value& value) {
    if (FindKeyword(kSizes, word, value)) return true;
    value.kind = Value::Kind::Length;
    return ParseLength(word, value.length) && value.length.value >= 0 && value.length.unit != Length::Unit::None &&
           value.length.unit != Length::Unit::Auto;
}

bool ParseWeight(std::string_view word, Value& value) {
    if (FindKeyword(kWeights, word, value)) return true;
    size_t digits = 0;
    const double weight = ToDouble(word, &digits);
    if (digits == 0 || digits != word.size() || weight < 1 || weight > 1000) return false;
    value = Keyword(weight >= 600);
    return true;
}

bool ParseLineHeight(std::string_view word, Value& value) {
    value.kind = Value::Kind::Length;
    if (Is(word, "normal")) {
        value.length = {1.2f, Length::Unit::None};
        return true;
    }
    if (!ParseLength(word, value.length) || value.length.unit == Length::Unit::Auto || value.length.value < 0) return false;
    // "0" is a number here, as "1.2" is.
    if (value.length.value == 0) value.length.unit = Length::Unit::None;
    return true;
}

bool ParseColorValue(std::string_view word, Value& value) {
    if (Is(word, "currentcolor")) {
        value.kind = Value::Kind::Current;
        return true;
    }
    value.kind = Value::Kind::Color;
    return ParseColor(word, value.color);
}

// One value of a property that takes a single word.
bool ParseWord(Property property, std::string_view word, Value& value) {
    const bool length = property == kSize || property == kLineHeight || property == kIndent || property == kWidth || property == kHeight ||
                        property == kMaxWidth || property == kMinWidth || property == kGap || (property >= kMarginStart && property < kBorderStyle);
    if (length && IsFormula(word)) {
        value.kind = Value::Kind::Formula;
        value.text = word;
        return true;
    }
    switch (property) {
    case kSize: return ParseSize(word, value);
    case kWeight: return ParseWeight(word, value);
    case kSlant: return FindKeyword(kSlants, word, value);
    case kColor:
    case kBackground: return ParseColorValue(word, value);
    case kAlign: return FindKeyword(kAligns, word, value);
    case kLineHeight: return ParseLineHeight(word, value);
    case kWhiteSpace: return FindKeyword(kWhiteSpaces, word, value);
    case kDisplay: return FindKeyword(kDisplays, word, value);
    case kBreakBefore:
    case kBreakAfter: return FindKeyword(kBreaks, word, value);
    case kWrap: return FindKeyword(kWraps, word, value);
    case kDirection: return FindKeyword(kDirections, word, value);
    case kCollapse:
        value = Keyword(Is(word, "collapse"));
        return value.keyword != 0 || Is(word, "separate");
    case kListStyle:
        if (!FindKeyword(kListStyles, word, value)) value = KeywordOf(ListStyle::Decimal);
        return true;
    case kVerticalAlign:
        if (FindKeyword(kVerticals, word, value)) return true;
        value.kind = Value::Kind::Length;
        return ParseLength(word, value.length) && value.length.unit != Length::Unit::Auto &&
               value.length.unit != Length::Unit::None;
    default: break;
    }
    if (property >= kBorderColor) return ParseColorValue(word, value);
    if (property >= kBorderStyle) return FindKeyword(kBorderStyles, word, value);
    if (property >= kBorderWidth || property == kBorderWidthStart || property == kBorderWidthEnd) {
        if (FindKeyword(kBorderWidths, word, value)) {
            value.kind = Value::Kind::Length;
            value.length = {static_cast<float>(value.keyword) * 0.25f, Length::Unit::Points};
            return true;
        }
        value.kind = Value::Kind::Length;
        return ParseLength(word, value.length) && value.length.value >= 0 &&
               (value.length.unit == Length::Unit::Points || value.length.unit == Length::Unit::Em ||
                value.length.unit == Length::Unit::Rem);
    }
    // Lengths: text-indent, width, height, max-width, min-width, gap, margins, paddings.
    value.kind = Value::Kind::Length;
    if (property == kMaxWidth && Is(word, "none")) {
        value.length = {0, Length::Unit::Auto};
        return true;
    }
    if (!ParseLength(word, value.length) || value.length.unit == Length::Unit::None) return false;
    const bool margin = (property >= kMargin && property < kPadding) || property == kMarginStart || property == kMarginEnd;
    if (value.length.unit == Length::Unit::Auto) return margin || property == kWidth || property == kHeight || property == kMinWidth;
    return margin || property == kIndent || value.length.value >= 0;
}

enum Shorthand : uint8_t {
    kLonghand, kFourSides, kOneBorder, kAllBorders, kFont, kBackgrounds, kListStyles_, kDecorations, kFamilies, kRatios, kGaps,
};
struct PropertyName {
    const char* name;
    Property property;
    Shorthand shorthand;
};
// Sorted by name.
constexpr PropertyName kNames[] = {
    {"aspect-ratio", kRatio, kRatios},
    {"background", kBackground, kBackgrounds},
    {"background-color", kBackground, kLonghand},
    {"border", kBorderWidth, kAllBorders},
    {"border-bottom", Property(kBorderWidth + 2), kOneBorder},
    {"border-bottom-color", Property(kBorderColor + 2), kLonghand},
    {"border-bottom-style", Property(kBorderStyle + 2), kLonghand},
    {"border-bottom-width", Property(kBorderWidth + 2), kLonghand},
    {"border-collapse", kCollapse, kLonghand},
    {"border-color", kBorderColor, kFourSides},
    {"border-inline-end-width", kBorderWidthEnd, kLonghand},
    {"border-inline-start-width", kBorderWidthStart, kLonghand},
    {"border-left", Property(kBorderWidth + 3), kOneBorder},
    {"border-left-color", Property(kBorderColor + 3), kLonghand},
    {"border-left-style", Property(kBorderStyle + 3), kLonghand},
    {"border-left-width", Property(kBorderWidth + 3), kLonghand},
    {"border-right", Property(kBorderWidth + 1), kOneBorder},
    {"border-right-color", Property(kBorderColor + 1), kLonghand},
    {"border-right-style", Property(kBorderStyle + 1), kLonghand},
    {"border-right-width", Property(kBorderWidth + 1), kLonghand},
    {"border-style", kBorderStyle, kFourSides},
    {"border-top", kBorderWidth, kOneBorder},
    {"border-top-color", kBorderColor, kLonghand},
    {"border-top-style", kBorderStyle, kLonghand},
    {"border-top-width", kBorderWidth, kLonghand},
    {"border-width", kBorderWidth, kFourSides},
    {"break-after", kBreakAfter, kLonghand},
    {"break-before", kBreakBefore, kLonghand},
    {"color", kColor, kLonghand},
    {"column-gap", kGap, kLonghand},
    {"direction", kDirection, kLonghand},
    {"display", kDisplay, kLonghand},
    {"font", kFamily, kFont},
    {"font-family", kFamily, kFamilies},
    {"font-size", kSize, kLonghand},
    {"font-style", kSlant, kLonghand},
    {"font-weight", kWeight, kLonghand},
    {"gap", kGap, kGaps},
    {"height", kHeight, kLonghand},
    {"line-height", kLineHeight, kLonghand},
    {"list-style", kListStyle, kListStyles_},
    {"list-style-type", kListStyle, kLonghand},
    {"margin", kMargin, kFourSides},
    {"margin-bottom", Property(kMargin + 2), kLonghand},
    {"margin-inline-end", kMarginEnd, kLonghand},
    {"margin-inline-start", kMarginStart, kLonghand},
    {"margin-left", Property(kMargin + 3), kLonghand},
    {"margin-right", Property(kMargin + 1), kLonghand},
    {"margin-top", kMargin, kLonghand},
    {"max-width", kMaxWidth, kLonghand},
    {"min-width", kMinWidth, kLonghand},
    {"overflow-wrap", kWrap, kLonghand},
    {"padding", kPadding, kFourSides},
    {"padding-bottom", Property(kPadding + 2), kLonghand},
    {"padding-inline-end", kPaddingEnd, kLonghand},
    {"padding-inline-start", kPaddingStart, kLonghand},
    {"padding-left", Property(kPadding + 3), kLonghand},
    {"padding-right", Property(kPadding + 1), kLonghand},
    {"padding-top", kPadding, kLonghand},
    {"page-break-after", kBreakAfter, kLonghand},
    {"page-break-before", kBreakBefore, kLonghand},
    {"text-align", kAlign, kLonghand},
    {"text-decoration", kDecoration, kDecorations},
    {"text-decoration-line", kDecoration, kDecorations},
    {"text-indent", kIndent, kLonghand},
    {"vertical-align", kVerticalAlign, kLonghand},
    {"white-space", kWhiteSpace, kLonghand},
    {"width", kWidth, kLonghand},
    {"word-wrap", kWrap, kLonghand},
};

const PropertyName* FindProperty(std::string_view name) {
    char lower[26];
    if (name.empty() || name.size() > sizeof lower) return nullptr;
    for (size_t i = 0; i < name.size(); i++) lower[i] = Lower(name[i]);
    const std::string_view wanted(lower, name.size());
    const auto found = std::lower_bound(std::begin(kNames), std::end(kNames), wanted,
                                        [](const PropertyName& entry, std::string_view n) { return entry.name < n; });
    return found != std::end(kNames) && found->name == wanted ? &*found : nullptr;
}

class DeclarationParser {
public:
    explicit DeclarationParser(std::vector<Declaration>& out) : out_(out) {}
    static constexpr size_t kMaxVariable = 64;   // bytes of a variable's name, and of its value

    // The declarations of a rule's block or a style attribute. `css` holds no comments, and must outlive
    // what is parsed. A declaration that is not valid is passed over whole.
    void Parse(std::string_view css) {
        ForEach(css, [this](std::string_view name, std::string_view value, bool important) {
            important_ = important;
            if (name.size() > 2 && name.size() <= kMaxVariable && name.substr(0, 2) == "--" && value.size() <= kMaxVariable) {
                Value written;
                written.text = value;
                out_.push_back({kVariable, important, written, name});
                return;
            }
            const PropertyName* property = FindProperty(name);
            if (!property) return;
            const size_t before = out_.size();
            if (!Expand(*property, value)) out_.resize(before);
        });
    }

    // fn(name, value, important) for each declaration of `css`.
    template <typename Fn>
    static void ForEach(std::string_view css, const Fn& fn) {
        size_t at = 0;
        while (at < css.size()) {
            const size_t end = FindOutside(css, at, ";");
            const std::string_view declaration = css.substr(at, end - at);
            at = end + 1;
            const size_t colon = declaration.find(':');
            if (colon == std::string_view::npos) continue;
            std::string_view value = Trimmed(declaration.substr(colon + 1));
            bool important = false;
            const size_t bang = value.rfind('!');
            if (bang != std::string_view::npos && Is(Trimmed(value.substr(bang + 1)), "important")) {
                important = true;
                value = Trimmed(value.substr(0, bang));
            }
            fn(Trimmed(declaration.substr(0, colon)), value, important);
        }
    }

private:
    void Add(Property property, const Value& value) { out_.push_back({property, important_, value, {}}); }
    void AddInitial(Property property) {
        Value value;
        value.kind = Value::Kind::Initial;
        Add(property, value);
    }

    // The longhands a shorthand sets.
    template <typename Fn>
    static void ForLonghands(const PropertyName& name, const Fn& fn) {
        switch (name.shorthand) {
        case kFourSides:
            for (size_t side = 0; side < 4; side++) fn(Side(name.property, side));
            break;
        case kOneBorder:
            for (size_t part = 0; part < 3; part++) fn(Side(name.property, part * 4));
            break;
        case kAllBorders:
            for (size_t part = 0; part < 12; part++) fn(Side(kBorderWidth, part));
            break;
        case kFont:
            for (const Property property : {kFamily, kSize, kWeight, kSlant, kLineHeight}) fn(property);
            break;
        default: fn(name.property); break;
        }
    }

    bool Expand(const PropertyName& name, std::string_view text) {
        std::string_view rest = text;
        const std::string_view first = NextWord(rest);
        if (first.empty()) return false;
        if (Trimmed(rest).empty()) {
            Value value;
            if (Is(first, "inherit")) value.kind = Value::Kind::Inherit;
            else if (Is(first, "initial")) value.kind = Value::Kind::Initial;
            else if (Is(first, "unset") || Is(first, "revert")) value.kind = Value::Kind::Unset;
            if (value.kind != Value::Kind::Keyword) {
                ForLonghands(name, [&](Property property) { Add(property, value); });
                return true;
            }
        }
        switch (name.shorthand) {
        case kLonghand: {
            Value value;
            if (!Trimmed(rest).empty() || !ParseWord(name.property, first, value)) return false;
            Add(name.property, value);
            return true;
        }
        case kFourSides: return ExpandSides(name.property, text);
        case kOneBorder:
        case kAllBorders: return ExpandBorder(name, text);
        case kFont: return ExpandFont(text);
        case kFamilies: return AddFamily(text);
        case kBackgrounds: {
            Value value;
            value.kind = Value::Kind::Color;
            for (rest = text; !rest.empty();) {
                Value color;
                if (ParseColorValue(NextWord(rest), color)) value = color;
            }
            Add(kBackground, value);
            return true;
        }
        case kListStyles_: {
            Value value;
            bool none = false;
            for (rest = text; !rest.empty();) {
                const std::string_view word = NextWord(rest);
                if (Is(word, "none")) none = true;
                else if (FindKeyword(kListStyles, word, value)) return Add(kListStyle, value), true;
            }
            Add(kListStyle, KeywordOf(none ? ListStyle::None : ListStyle::Disc));
            return true;
        }
        case kDecorations: {
            uint8_t lines = 0;
            for (rest = text; !rest.empty();) {
                const std::string_view word = NextWord(rest);
                if (Is(word, "underline")) lines |= kUnderline;
                else if (Is(word, "line-through")) lines |= kStrike;
            }
            Add(kDecoration, Keyword(lines));
            return true;
        }
        case kRatios: {   // "3/2", "auto 3 / 2", "1.5"
            double sides[2] = {0, 1};
            size_t count = 0;
            for (rest = text; !Trimmed(rest).empty() && count < 2;) {
                size_t digits = 0;
                const std::string_view word = NextWord(rest);
                const double side = ToDouble(word, &digits);
                if (digits > 0 && digits == word.size()) sides[count++] = side;
            }
            const double ratio = sides[0] > 0 && sides[1] > 0 ? sides[0] / sides[1] : 0;
            Value value;
            value.kind = Value::Kind::Length;
            value.length = {ratio >= 0.001 && ratio <= 1000 ? static_cast<float>(ratio) : 0, Length::Unit::None};
            Add(kRatio, value);
            return true;
        }
        case kGaps: {     // of rows, then of columns; one for both
            Value value;
            for (rest = text; !Trimmed(rest).empty();) {
                value = Value();
                if (!ParseWord(kGap, NextWord(rest), value)) return false;
            }
            Add(kGap, value);
            return true;
        }
        }
        return false;
    }

    bool ExpandSides(Property property, std::string_view rest) {
        Value values[4];
        size_t count = 0;
        while (true) {
            const std::string_view word = NextWord(rest);
            if (word.empty()) break;
            if (count == 4 || !ParseWord(property, word, values[count])) return false;
            count++;
        }
        if (count == 0) return false;
        if (count < 2) values[1] = values[0];
        if (count < 3) values[2] = values[0];
        if (count < 4) values[3] = values[1];
        for (size_t side = 0; side < 4; side++) Add(Side(property, side), values[side]);
        return true;
    }

    bool ExpandBorder(const PropertyName& name, std::string_view rest) {
        Value parts[3];   // width, style, colour
        for (Value& part : parts) part.kind = Value::Kind::Initial;
        while (true) {
            const std::string_view word = NextWord(rest);
            if (word.empty()) break;
            Value value;
            size_t part = 0;
            constexpr Property kParts[3] = {kBorderWidth, kBorderStyle, kBorderColor};
            for (; part < 3; part++) {
                value = Value();
                if (parts[part].kind == Value::Kind::Initial && ParseWord(kParts[part], word, value)) break;
            }
            if (part == 3) return false;
            parts[part] = value;
        }
        for (size_t side = 0; side < 4; side++) {
            const size_t only = name.property - kBorderWidth;
            if (name.shorthand == kOneBorder && side != only) continue;
            Add(Side(kBorderWidth, side), parts[0]);
            Add(Side(kBorderStyle, side), parts[1]);
            Add(Side(kBorderColor, side), parts[2]);
        }
        return true;
    }

    bool ExpandFont(std::string_view rest) {
        AddInitial(kWeight);
        AddInitial(kSlant);
        AddInitial(kLineHeight);
        std::string_view word;
        while (true) {
            word = NextWord(rest);
            if (word.empty()) return false;   // no size: not valid, or a system font
            Value value;
            if (Is(word, "normal") || Is(word, "small-caps")) continue;
            if (FindKeyword(kSlants, word, value)) Add(kSlant, value);
            else if (ParseWeight(word, value)) Add(kWeight, value);
            else break;
        }
        Value value;
        if (!ParseSize(word, value)) return false;
        Add(kSize, value);
        std::string_view after = rest;
        if (NextWord(after) == "/") {
            value = Value();
            if (!ParseLineHeight(NextWord(after), value)) return false;
            Add(kLineHeight, value);
            rest = after;
        }
        return AddFamily(rest);
    }

    bool AddFamily(std::string_view text) {
        Value value;
        value.kind = Value::Kind::Family;
        value.text = Trimmed(text);
        if (value.text.empty()) return false;
        Add(kFamily, value);
        return true;
    }

    std::vector<Declaration>& out_;
    bool important_ = false;
};

// ---- the sheet browsers have of their own -----------------------------------------------------------

constexpr char kBrowserSheet[] =
    "html,body,address,article,aside,blockquote,center,dd,details,dialog,dir,div,dl,dt,fieldset,figcaption,figure,footer,"
    "form,h1,h2,h3,h4,h5,h6,header,hgroup,hr,legend,main,menu,nav,ol,p,pre,search,section,summary,ul{display:block}"
    "head,link,meta,script,style,template,title,base,param,noscript,iframe,embed,audio,video,canvas,source,track,map,area,"
    "input,select,textarea,button,datalist,progress,meter,rp,col,colgroup{display:none}"
    "li{display:list-item}"
    "h1{font-size:2em;margin:.67em 0}h2{font-size:1.5em;margin:.83em 0}h3{font-size:1.17em;margin:1em 0}"
    "h4{margin:1.33em 0}h5{font-size:.83em;margin:1.67em 0}h6{font-size:.67em;margin:2.33em 0}"
    "h1,h2,h3,h4,h5,h6,b,strong,th{font-weight:bold}"
    "p,ul,ol,menu,dir,dl,pre{margin:1em 0}blockquote,figure{margin:1em 30pt}dd{margin-inline-start:30pt}"
    "ul,ol,menu,dir{padding-inline-start:30pt}"
    "ul ul,ul ol,ol ul,ol ol{margin-top:0;margin-bottom:0}"
    "ol{list-style-type:decimal}ul,menu,dir{list-style-type:disc}"
    "ul ul,ol ul{list-style-type:circle}ul ul ul,ul ol ul,ol ul ul,ol ol ul{list-style-type:square}"
    "pre,code,kbd,samp,tt{font-family:monospace}pre{white-space:pre}"
    "em,i,cite,dfn,var,address{font-style:italic}u,ins,a{text-decoration:underline}a{color:#0563c1}"
    "s,strike,del{text-decoration:line-through}mark{background:#ff0;color:#000}"
    "small{font-size:smaller}big{font-size:larger}center,caption{text-align:center}"
    "sub{vertical-align:sub}sup{vertical-align:super}"
    "hr{margin:.5em auto;border-top:.75pt solid gray}"
    "table{display:table;vertical-align:middle}caption{display:block}thead{display:table-header-group}"
    "tbody,tfoot{display:table-row-group}tr{display:table-row}td,th{display:table-cell;padding:.75pt}"
    "thead,tbody,tfoot,tr,td,th{vertical-align:inherit}th{text-align:center}";

// ---- selectors --------------------------------------------------------------------------------------

struct Test {
    enum class On : uint8_t { Class, Id, Type };
    enum class Kind : uint8_t { Given, Equals, Includes };
    On on = On::Class;
    Kind kind = Kind::Includes;
    std::string_view value;
};

// What a selector asks of one element.
struct Compound {
    std::string_view name;     // empty for any
    uint32_t tests = 0;        // Sheet::tests
    uint32_t testsEnd = 0;
    bool child = false;        // the compound left of it is the parent's, not an ancestor's
    bool last = false;         // ":last-child"
    uint64_t after = 0;        // the bits of CssElement::after it needs
};

struct Rule {
    uint32_t compounds = 0;    // Sheet::compounds, the element's own first
    uint32_t compoundsEnd = 0;
    uint32_t declarations = 0; // Sheet::declarations
    uint32_t declarationsEnd = 0;
    uint32_t specificity = 0;  // ids, then classes and attributes, then names: a byte each
    bool last = false;         // for the last element of a parent alone
};

// Whether `list`, words parted by white space, has `word`.
bool HasWord(std::string_view list, std::string_view word) {
    size_t at = 0;
    while ((at = list.find(word, at)) != std::string_view::npos) {
        const size_t end = at + word.size();
        if ((at == 0 || IsSpace(list[at - 1])) && (end == list.size() || IsSpace(list[end]))) return true;
        at = end;
    }
    return false;
}

// A selector asks this many elements at most; a longer one matches nothing.
constexpr size_t kMaxCompounds = 32;
// Tests of compounds and declarations applied for one element at most: rules past them do not count.
constexpr size_t kMaxSteps = 1 << 15;

struct Winner {
    const Declaration* declaration = nullptr;
    uint64_t priority = 0;
};
struct Winners {
    static constexpr size_t kMaxVariables = 16;
    std::array<Winner, kProperties> of{};
    Winner lastBelow;                  // the margin below by rules with ":last-child"
    std::vector<Winner> variables;
};

// Where a declaration comes from, weakest first.
enum Origin : uint64_t { kBrowser, kHint, kAuthor, kInline };

uint64_t Priority(const Declaration& declared, Origin origin, uint64_t specificity, uint64_t order) {
    return (declared.important ? uint64_t(1) << 60 : 0) | (origin + 1) << 56 | specificity << 32 | order;
}
void Take(const Declaration& declared, uint64_t priority, Winner& winner) {
    if (priority >= winner.priority) winner = {&declared, priority};
}

void Apply(const Declaration* first, const Declaration* last, Origin origin, uint64_t specificity, uint64_t order,
           Winners& winners) {
    for (; first != last; ++first) {
        const uint64_t priority = Priority(*first, origin, specificity, order);
        if (first->property == kVariable) {
            auto known = winners.variables.begin();
            while (known != winners.variables.end() && known->declaration->name != first->name) ++known;
            if (known == winners.variables.end()) {
                if (winners.variables.size() < Winners::kMaxVariables) winners.variables.push_back({first, priority});
            } else if (priority >= known->priority) {
                *known = {first, priority};
            }
            continue;
        }
        Take(*first, priority, winners.of[first->property]);
    }
}

// The variables an element declares, and those of its parent it does not.
std::shared_ptr<const CssVariables> VariablesOf(const Winners& winners, const CssStyle& parent) {
    auto variables = std::make_shared<CssVariables>();
    for (const Winner& own : winners.variables) variables->emplace_back(own.declaration->name, own.declaration->value.text);
    if (!parent.variables) return variables;
    const size_t declared = variables->size();
    for (const auto& variable : *parent.variables) {
        const auto end = variables->begin() + static_cast<std::ptrdiff_t>(declared);
        const bool over = std::any_of(variables->begin(), end, [&](const auto& own) { return own.first == variable.first; });
        if (!over && variables->size() < Winners::kMaxVariables) variables->push_back(variable);
    }
    return variables;
}

// Whether a rule block "@media <query> {" counts: for every medium or for screens, without conditions.
bool TakesMedia(std::string_view query) {
    query = Trimmed(query);
    if (query.empty()) return true;
    for (size_t at = 0; at < query.size();) {
        const size_t end = FindOutside(query, at, ",");
        std::string_view medium = Trimmed(query.substr(at, end - at));
        if (medium.size() > 5 && Is(medium.substr(0, 4), "only") && IsSpace(medium[4])) medium = Trimmed(medium.substr(5));
        if (Is(medium, "all") || Is(medium, "screen")) return true;
        at = end + 1;
    }
    return false;
}

// The first url() of a font's src that is no web font package, else its first.
std::string FontSource(std::string_view src) {
    std::string first;
    while (true) {
        const std::string_view word = NextWord(src);
        if (word.empty()) return first;
        if (word.size() < 5 || !Is(word.substr(0, 4), "url(") || word.back() != ')') continue;
        std::string_view url = Trimmed(word.substr(4, word.size() - 5));
        if (url.size() >= 2 && (url[0] == '"' || url[0] == '\'') && url.back() == url[0]) {
            url = url.substr(1, url.size() - 2);
        }
        const size_t dot = url.rfind('.');
        const std::string_view extension = dot == std::string_view::npos ? std::string_view() : url.substr(dot + 1);
        if (!Is(extension, "woff") && !Is(extension, "woff2") && !Is(extension, "eot")) return std::string(url);
        if (first.empty()) first = url;
    }
}

// A font-family's list without quotes and the spaces around its commas.
std::string FamilyList(std::string_view text) {
    std::string list;
    while (!text.empty()) {
        const size_t comma = FindOutside(text, 0, ",");
        std::string_view name = Trimmed(text.substr(0, comma));
        text.remove_prefix(std::min(comma + 1, text.size()));
        if (!name.empty() && (name[0] == '"' || name[0] == '\'')) {
            name.remove_prefix(1);
            if (!name.empty() && (name.back() == '"' || name.back() == '\'')) name.remove_suffix(1);
            name = Trimmed(name);
        }
        // What a name cannot have goes, a quote too many as well; one of nothing else is none.
        std::string clean;
        for (const char c : name) {
            if (c != ',' && c != '\\' && c != '"') clean += IsSpace(c) ? ' ' : c;
        }
        const std::string_view kept = Trimmed(clean);
        if (kept.empty()) continue;
        if (!list.empty()) list += ',';
        list += kept;
    }
    return list;
}

} // namespace

struct StyleSheet::Impl {
    std::vector<std::shared_ptr<const std::string>> texts;   // what the views below point into
    size_t bytes = 0;
    std::vector<Test> tests;
    std::vector<Compound> compounds;
    std::vector<Compound> siblings;   // what stands left of a '+', once each: bit i + 1 of CssElement::after
    uint64_t asked = 0;               // the bits of it selectors ask for
    std::vector<Rule> rules;
    std::vector<Declaration> declarations;
    // The rules by what their selector asks of the element itself: its id, else a class, else its name.
    using Index = std::unordered_map<std::string_view, std::vector<uint32_t>>;
    Index byId, byClass, byName;
    std::vector<uint32_t> byNothing;
    bool anyId = false;        // a selector asks whether there is an id, or for one outside byId's
    std::vector<std::string_view> ids;   // the ids selectors name

    std::string_view Keep(std::string text) {
        texts.push_back(std::make_shared<const std::string>(std::move(text)));
        return *texts.back();
    }

    void Parse(std::string_view css, std::vector<FontFace>* fonts);
    void AddRule(std::string_view selectors, std::string_view block);
    bool AddSelector(std::string_view selector, Rule& rule);
    // The ids, the classes and attributes, and the names a selector asks for.
    using Specificity = std::array<uint32_t, 3>;
    bool ParseCompound(std::string_view text, size_t& at, Compound& compound, Specificity& specificity);
    std::string_view Name(std::string_view text, size_t& at);
    uint64_t SiblingBit(const Compound& compound);

    bool Matches(const Compound& compound, const CssElement& element, size_t& steps) const;
    bool Matches(const Rule& rule, const CssElement& element, size_t& steps) const;
    void Cascade(const CssElement& element, Origin origin, Winners& winners, size_t& steps) const;

    static const Impl& Browser() {
        static const Impl sheet = [] {
            Impl impl;
            impl.Parse(kBrowserSheet, nullptr);
            return impl;
        }();
        return sheet;
    }
};

// The name at text[at], its escapes decoded; empty for none.
std::string_view StyleSheet::Impl::Name(std::string_view text, size_t& at) {
    size_t begin = at;
    std::string name;
    bool escaped = false;
    for (; at < text.size(); at++) {
        if (IsNameByte(text[at])) continue;
        if (text[at] != '\\' || at + 1 == text.size()) break;
        escaped = true;
        name.append(text, begin, at - begin);
        // Up to six hexadecimal digits and a space that ends them, or the character itself.
        uint32_t code = 0;
        size_t digits = 0;
        for (int digit; digits < 6 && at + 1 < text.size() && (digit = HexDigit(text[at + 1])) >= 0; at++, digits++) {
            code = code << 4 | static_cast<uint32_t>(digit);
        }
        if (digits == 0) name += text[++at];
        else AppendDecoded(name, "&#" + std::to_string(code) + ";");
        if (digits > 0 && at + 1 < text.size() && IsSpace(text[at + 1])) at++;
        begin = at + 1;
    }
    if (!escaped) return text.substr(begin, at - begin);
    name.append(text, begin, at - begin);
    return Keep(std::move(name));
}

// The compound selector at text[at], as far as it goes. False for one that matches nothing here: a
// pseudo class or element, an attribute elements are not known by, or no selector at all.
bool StyleSheet::Impl::ParseCompound(std::string_view text, size_t& at, Compound& compound, Specificity& specificity) {
    const size_t begin = at;
    compound.tests = static_cast<uint32_t>(tests.size());
    const auto add = [&](Test::On on, Test::Kind kind, std::string_view value) {
        tests.push_back({on, kind, value});
        specificity[on == Test::On::Id && kind == Test::Kind::Includes ? 0 : 1]++;
        if (on != Test::On::Id) return;
        if (kind == Test::Kind::Given) anyId = true;
        else ids.push_back(value);
    };
    if (text[at] == '*') {
        at++;
    } else if (IsNameByte(text[at]) || text[at] == '\\') {
        compound.name = Name(text, at);
        specificity[2]++;
    }
    if (at + 1 < text.size() && text[at] == '|' && text[at + 1] != '=') {   // a namespace, which is not looked at
        at++;
        compound.name = {};
        if (text[at] == '*') at++;
        else compound.name = Name(text, at);
    }
    if (std::any_of(compound.name.begin(), compound.name.end(), [](char c) { return c >= 'A' && c <= 'Z'; })) {
        std::string lower(compound.name);
        for (char& c : lower) c = Lower(c);
        compound.name = Keep(std::move(lower));
    }
    while (at < text.size()) {
        const char c = text[at];
        if (c == '.' || c == '#') {
            at++;
            const std::string_view name = Name(text, at);
            if (name.empty()) return false;
            add(c == '.' ? Test::On::Class : Test::On::Id, Test::Kind::Includes, name);
        } else if (c == '[') {
            const size_t close = FindOutside(text, at + 1, "]");
            std::string_view inside = Trimmed(text.substr(at + 1, close - at - 1));
            at = std::min(close + 1, text.size());
            size_t i = 0;
            if (!inside.empty() && inside[0] == '*') i++;
            else Name(inside, i);
            std::string_view name = inside.substr(0, i);
            if (i + 1 < inside.size() && inside[i] == '|' && inside[i + 1] != '=') {
                const size_t local = ++i;
                Name(inside, i);
                name = inside.substr(local, i - local);
                if (name != "type") return false;
                name = "epub:type";
            }
            Test::On on = Test::On::Class;
            if (name == "id") on = Test::On::Id;
            else if (name == "epub:type" || name == "epub\\:type") on = Test::On::Type;
            else if (name != "class") return false;
            inside = Trimmed(inside.substr(i));
            if (inside.empty()) {
                add(on, Test::Kind::Given, {});
                continue;
            }
            const bool includes = inside[0] == '~';
            if (includes) inside.remove_prefix(1);
            if (inside.empty() || inside[0] != '=') return false;
            inside = Trimmed(inside.substr(1));
            if (inside.empty()) return false;
            std::string_view value;
            size_t end = 0;
            if (inside[0] == '"' || inside[0] == '\'') {
                end = StringEnd(inside, 0);
                if (end < 2 || inside[end - 1] != inside[0]) return false;
                value = inside.substr(1, end - 2);
            } else {
                value = Name(inside, end);
            }
            if (!Trimmed(inside.substr(end)).empty()) return false;
            if (includes && (value.empty() || std::any_of(value.begin(), value.end(), IsSpace))) return false;
            add(on, includes ? Test::Kind::Includes : Test::Kind::Equals, value);
            if (includes && on == Test::On::Id) specificity[0]--, specificity[1]++;
        } else if (c == ':') {
            size_t end = at + 1;
            const std::string_view name = Name(text, end);
            if (Is(name, "first-child")) compound.after |= CssElement::kFirst;
            else if (Is(name, "last-child")) compound.last = true;
            else return false;
            if (end < text.size() && text[end] == '(') return false;
            specificity[1]++;
            at = end;
        } else {
            break;
        }
    }
    compound.testsEnd = static_cast<uint32_t>(tests.size());
    if (at < text.size() && !IsSpace(text[at]) && text[at] != '>' && text[at] != '+') return false;
    return at > begin;
}

// The bit of CssElement::after for an element after one `compound` matches; 0 when there are none left.
uint64_t StyleSheet::Impl::SiblingBit(const Compound& compound) {
    const auto same = [&](const Compound& other) {
        if (other.name != compound.name || other.after != compound.after || other.testsEnd - other.tests != compound.testsEnd - compound.tests) return false;
        for (uint32_t i = 0; i < compound.testsEnd - compound.tests; i++) {
            const Test &a = tests[other.tests + i], &b = tests[compound.tests + i];
            if (a.on != b.on || a.kind != b.kind || a.value != b.value) return false;
        }
        return true;
    };
    size_t index = 0;
    while (index < siblings.size() && !same(siblings[index])) index++;
    if (index == 63) return 0;
    if (index == siblings.size()) siblings.push_back(compound);
    return uint64_t(2) << index;
}

// Adds the compounds of one selector, the rightmost first.
bool StyleSheet::Impl::AddSelector(std::string_view selector, Rule& rule) {
    Compound parsed[kMaxCompounds];
    size_t count = 0;
    size_t at = 0;
    Specificity specificity{};
    bool child = false;
    uint64_t after = 0;
    selector = Trimmed(selector);
    while (at < selector.size()) {
        if (count == kMaxCompounds || !ParseCompound(selector, at, parsed[count], specificity)) return false;
        parsed[count].child = child;
        parsed[count].after |= after;
        count++;
        child = false;
        after = 0;
        char combinator = ' ';
        while (at < selector.size() && (IsSpace(selector[at]) || selector[at] == '>' || selector[at] == '+')) {
            if (!IsSpace(selector[at])) {
                if (combinator != ' ') return false;
                combinator = selector[at];
            }
            at++;
        }
        // Only the element a rule is for may be the last of its parent.
        if (at < selector.size() && parsed[count - 1].last) return false;
        if (combinator == '>') {
            child = true;
        } else if (combinator == '+') {
            // What asks for the element before is a test of the one after it, in the same parent.
            count--;
            child = parsed[count].child;
            after = SiblingBit(parsed[count]);
            parsed[count] = Compound();
            if (after == 0) return false;
        }
    }
    if (count == 0 || child || after != 0) return false;
    rule.last = parsed[count - 1].last;
    for (size_t i = 0; i < count; i++) asked |= parsed[i].after;
    for (const Compound& sibling : siblings) asked |= sibling.after;
    rule.compounds = static_cast<uint32_t>(compounds.size());
    while (count > 0) compounds.push_back(parsed[--count]);
    rule.compoundsEnd = static_cast<uint32_t>(compounds.size());
    rule.specificity = 0;
    for (const uint32_t part : specificity) rule.specificity = rule.specificity << 8 | std::min(part, 255u);
    return true;
}

void StyleSheet::Impl::AddRule(std::string_view selectors, std::string_view block) {
    Rule rule;
    rule.declarations = static_cast<uint32_t>(declarations.size());
    DeclarationParser(declarations).Parse(block);
    rule.declarationsEnd = static_cast<uint32_t>(declarations.size());
    if (rule.declarations == rule.declarationsEnd) return;
    for (size_t at = 0; at <= selectors.size() && rules.size() < kMaxRules;) {
        const size_t end = FindOutside(selectors, at, ",");
        const size_t testsBefore = tests.size(), siblingsBefore = siblings.size();
        const bool added = AddSelector(selectors.substr(at, end - at), rule);
        at = end + 1;
        if (!added) {
            tests.resize(testsBefore);
            siblings.resize(siblingsBefore);
            continue;
        }
        const uint32_t index = static_cast<uint32_t>(rules.size());
        rules.push_back(rule);
        const Compound& own = compounds[rule.compounds];
        const Test* id = nullptr;
        const Test* className = nullptr;
        for (uint32_t t = own.tests; t < own.testsEnd; t++) {
            if (tests[t].kind != Test::Kind::Includes) continue;
            if (tests[t].on == Test::On::Id && !id) id = &tests[t];
            if (tests[t].on == Test::On::Class && !className) className = &tests[t];
        }
        if (id) byId[id->value].push_back(index);
        else if (className) byClass[className->value].push_back(index);
        else if (!own.name.empty()) byName[own.name].push_back(index);
        else byNothing.push_back(index);
    }
}

void StyleSheet::Impl::Parse(std::string_view css, std::vector<FontFace>* fonts) {
    // A copy without comments, which the rules' views point into.
    std::string clean;
    clean.reserve(css.size());
    size_t copied = 0;
    for (size_t i = 0; i < css.size();) {
        if (css[i] == '"' || css[i] == '\'') {
            i = StringEnd(css, i);
        } else if (css[i] == '/' && i + 1 < css.size() && css[i + 1] == '*') {
            clean.append(css, copied, i - copied);
            clean += ' ';
            const size_t end = css.find("*/", i + 2);
            i = copied = end == std::string_view::npos ? css.size() : end + 2;
        } else {
            i++;
        }
    }
    clean.append(css, copied, css.size() - copied);
    const std::string_view text = Keep(std::move(clean));

    size_t media = 0;   // the blocks of @media rules that are open
    size_t at = text.substr(0, 3) == "\xEF\xBB\xBF" ? 3 : 0;
    while (at < text.size() && rules.size() < kMaxRules) {
        const char c = text[at];
        if (IsSpace(c) || c == ';') {
            at++;
        } else if (c == '}') {
            if (media > 0) media--;
            at++;
        } else if (text.compare(at, 4, "<!--") == 0) {
            at += 4;
        } else if (text.compare(at, 3, "-->") == 0) {
            at += 3;
        } else if (c == '@') {
            size_t nameEnd = at + 1;
            while (nameEnd < text.size() && IsNameByte(text[nameEnd])) nameEnd++;
            const std::string_view name = text.substr(at + 1, nameEnd - at - 1);
            const size_t open = FindOutside(text, nameEnd, ";{}");
            if (open == text.size()) break;
            at = open;
            if (text[open] == '}') continue;
            at++;
            if (text[open] == ';') continue;
            if (Is(name, "media") && TakesMedia(text.substr(nameEnd, open - nameEnd))) {
                media++;
                continue;
            }
            const size_t close = FindOutside(text, at, "}");
            const std::string_view block = text.substr(at, close - at);
            at = std::min(close + 1, text.size());
            if (!fonts || !Is(name, "font-face") || fonts->size() >= kMaxRules) continue;
            FontFace face;
            DeclarationParser::ForEach(block, [&](std::string_view property, std::string_view value, bool) {
                Value parsed;
                if (Is(property, "font-family")) face.family = FamilyList(value);
                else if (Is(property, "font-weight")) face.bold = ParseWeight(value, parsed) && parsed.keyword != 0;
                else if (Is(property, "font-style")) face.italic = FindKeyword(kSlants, value, parsed) && parsed.keyword;
                else if (Is(property, "src") && face.source.empty()) face.source = FontSource(value);
            });
            if (!face.family.empty() && !face.source.empty()) fonts->push_back(std::move(face));
        } else {
            const size_t open = FindOutside(text, at, media > 0 ? "{}" : "{");
            if (open == text.size()) break;
            if (text[open] == '}') {
                at = open;
                continue;
            }
            const size_t close = FindOutside(text, open + 1, "}");
            AddRule(text.substr(at, open - at), text.substr(open + 1, close - open - 1));
            at = std::min(close + 1, text.size());
        }
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
}

bool StyleSheet::Impl::Matches(const Compound& compound, const CssElement& element, size_t& steps) const {
    steps += 1 + (compound.testsEnd - compound.tests) * (1 + element.classes.size() / 64);
    if (steps > kMaxSteps) return false;
    if (!compound.name.empty() && compound.name != element.name) return false;
    if ((element.after & compound.after) != compound.after) return false;
    for (uint32_t t = compound.tests; t < compound.testsEnd; t++) {
        const Test& test = tests[t];
        const std::string_view value = test.on == Test::On::Class ? element.classes
                                       : test.on == Test::On::Id  ? element.id
                                                                  : element.type;
        switch (test.kind) {
        case Test::Kind::Given:
            if (value.empty()) return false;
            break;
        case Test::Kind::Equals:
            if (value != test.value) return false;
            break;
        case Test::Kind::Includes:
            if (test.on == Test::On::Id ? value != test.value : !HasWord(value, test.value)) return false;
            break;
        }
    }
    return true;
}

// Compounds joined by '>' are a chain that holds at one place; the nearest ancestor where a chain holds
// leaves the most ancestors to the chains left of it, so no choice is ever taken back.
bool StyleSheet::Impl::Matches(const Rule& rule, const CssElement& element, size_t& steps) const {
    const CssElement* at = &element;
    uint32_t chain = rule.compounds;
    bool first = true;
    while (chain < rule.compoundsEnd) {
        uint32_t chainEnd = chain + 1;
        while (compounds[chainEnd - 1].child) chainEnd++;
        const CssElement* place = first ? at : at->parent;
        for (;; place = place->parent) {
            if (!place) return false;
            const CssElement* e = place;
            uint32_t c = chain;
            for (; c < chainEnd && e; c++, e = e->parent) {
                if (!Matches(compounds[c], *e, steps)) break;
                at = e;
            }
            if (c == chainEnd) break;
            if (first) return false;
        }
        chain = chainEnd;
        first = false;
    }
    return true;
}

void StyleSheet::Impl::Cascade(const CssElement& element, Origin origin, Winners& winners, size_t& steps) const {
    const auto take = [&](const std::vector<uint32_t>& list) {
        for (const uint32_t index : list) {
            const Rule& rule = rules[index];
            if (steps > kMaxSteps) return;
            if (!Matches(rule, element, steps)) continue;
            steps += rule.declarationsEnd - rule.declarations;
            if (rule.last) {
                for (uint32_t d = rule.declarations; d < rule.declarationsEnd; d++) {
                    const Declaration& declared = declarations[d];
                    if (declared.property == Side(kMargin, 2)) Take(declared, Priority(declared, origin, rule.specificity, index), winners.lastBelow);
                }
                continue;
            }
            Apply(declarations.data() + rule.declarations, declarations.data() + rule.declarationsEnd, origin,
                  rule.specificity, index, winners);
        }
    };
    const auto takeFrom = [&](const Index& index, std::string_view key) {
        const auto found = index.find(key);
        if (found != index.end()) take(found->second);
    };
    take(byNothing);
    if (!byName.empty()) takeFrom(byName, element.name);
    if (!byClass.empty()) {
        const std::string_view classes = element.classes;
        for (size_t at = 0; at < classes.size();) {
            while (at < classes.size() && IsSpace(classes[at])) at++;
            const size_t begin = at;
            while (at < classes.size() && !IsSpace(classes[at])) at++;
            if (at > begin) takeFrom(byClass, classes.substr(begin, at - begin));
        }
    }
    if (!byId.empty() && !element.id.empty()) takeFrom(byId, element.id);
}

// ---- the sheet --------------------------------------------------------------------------------------

StyleSheet::StyleSheet() : impl_(std::make_shared<Impl>()) {}

void StyleSheet::Add(std::string_view css) {
    if (impl_.use_count() > 1) impl_ = std::make_shared<Impl>(*impl_);   // a copy of this sheet stays as it is
    css = css.substr(0, kMaxBytes - impl_->bytes);
    impl_->bytes += css.size();
    impl_->Parse(css, &fonts_);
}

bool StyleSheet::NamesId(std::string_view id) const {
    return impl_->anyId || std::binary_search(impl_->ids.begin(), impl_->ids.end(), id);
}

uint64_t StyleSheet::Following(const CssElement& element, size_t* work) const {
    uint64_t after = 0;
    size_t steps = 0;
    for (size_t i = 0; i < impl_->siblings.size() && steps <= kMaxSteps; i++) {
        if (impl_->Matches(impl_->siblings[i], element, steps)) after |= uint64_t(2) << i;
    }
    if (work) *work += steps;
    return after;
}

uint64_t StyleSheet::AskedOfSiblings() const { return impl_->asked; }

CssStyle StyleSheet::Resolve(const CssElement& element, const CssStyle& parent, std::string_view inlineStyle, float rootSize,
                             float width, size_t* work) const {
    Winners winners;
    size_t steps = 0;
    Impl::Browser().Cascade(element, kBrowser, winners, steps);
    std::vector<Declaration> own;
    DeclarationParser(own).Parse(element.hints);
    const size_t hints = own.size();
    DeclarationParser(own).Parse(inlineStyle);
    Apply(own.data(), own.data() + hints, kHint, 0, 0, winners);
    impl_->Cascade(element, kAuthor, winners, steps);
    Apply(own.data() + hints, own.data() + own.size(), kInline, 0, 0, winners);
    if (work) *work += steps;

    using Kind = Value::Kind;
    using Unit = Length::Unit;
    const CssStyle initial;
    CssStyle style;
    style.family = parent.family;
    style.size = parent.size;
    style.bold = parent.bold;
    style.italic = parent.italic;
    style.color = parent.color;
    style.align = parent.align;
    style.side = parent.side;
    style.fromRight = parent.fromRight;
    style.lineHeight = parent.lineHeight;
    style.indent = parent.indent;
    style.whiteSpace = parent.whiteSpace;
    style.listStyle = parent.listStyle;
    style.anywhere = parent.anywhere;
    style.variables = winners.variables.empty() ? parent.variables : VariablesOf(winners, parent);
    style.underline = parent.underline;
    style.strike = parent.strike;

    // The value `property` got, a formula worked out in `room`; null for none.
    const auto given = [&](Property property, const Winner& winner, Value& room) -> const Value* {
        if (!winner.declaration) return nullptr;
        const Value& value = winner.declaration->value;
        if (value.kind != Kind::Formula) return &value;
        const double em = property == kSize ? parent.size : style.size;
        const double whole = property == kSize || property == kLineHeight ? em : width;
        // A page is wider than its text: by the margins browsers and reading systems have.
        Calculator calculator(style.variables.get(), em, rootSize, width * 0.0115, whole);
        if (!calculator.Of(value.text, room)) return nullptr;
        if (room.length.unit == Unit::None && property != kLineHeight) {
            if (room.length.value != 0) return nullptr;
            room.length.unit = Unit::Points;
        }
        const bool signless = (property < kMargin && property != kIndent) || property >= kPadding;
        if (signless) room.length.value = std::max(room.length.value, 0.0f);
        return &room;
    };
    // fn(value) with the value `property` got, where it is one of its own; `field` of the parent's or the
    // initial style for "inherit" and "initial".
    const auto take = [&](Property property, auto field, const auto& fn) {
        if (!winners.of[property].declaration) return;
        Value room;
        const Value* const value = given(property, winners.of[property], room);
        if (!value || value->kind == Kind::Unset) return;
        if (value->kind == Kind::Inherit) style.*field = parent.*field;
        else if (value->kind == Kind::Initial) style.*field = initial.*field;
        else fn(*value);
    };
    const auto points = [&](const Length& length, float percentOf) {
        switch (length.unit) {
        case Unit::Points: return length.value;
        case Unit::Em: return Clamped(double{length.value} * style.size, -kMaxLength, kMaxLength);
        case Unit::Rem: return Clamped(double{length.value} * rootSize, -kMaxLength, kMaxLength);
        case Unit::Percent: return Clamped(double{length.value} * percentOf / 100, -kMaxLength, kMaxLength);
        default: return 0.0f;
        }
    };

    take(kFamily, &CssStyle::family, [&](const Value& v) { style.family = FamilyList(v.text); });
    // Relative sizes count from the parent's.
    bool relative = true;
    take(kSize, &CssStyle::size, [&](const Value& v) {
        if (v.kind == Kind::Length) {
            relative = v.length.unit == Unit::Em || v.length.unit == Unit::Percent;
            style.size = Clamped(points(v.length, parent.size), 0, kMaxSize);
        } else if (v.keyword == kSmaller || v.keyword == kLarger) {
            style.size = Clamped(v.keyword == kSmaller ? parent.size / 1.2 : parent.size * 1.2, 0, kMaxSize);
        } else {
            relative = false;
            style.size = rootSize * static_cast<float>(v.keyword) / 16;
        }
    });
    // Browsers' default size is 13 px for text in "monospace" alone, 16 px for any other.
    if (relative && (style.family == "monospace") != (parent.family == "monospace")) {
        style.size = Clamped(style.family == "monospace" ? style.size * 0.8125 : style.size / 0.8125, 0, kMaxSize);
    }
    take(kWeight, &CssStyle::bold, [&](const Value& v) { style.bold = v.keyword != 0; });
    take(kSlant, &CssStyle::italic, [&](const Value& v) { style.italic = v.keyword != 0; });
    take(kColor, &CssStyle::color, [&](const Value& v) {
        if (v.kind == Kind::Color) style.color = v.color;   // "currentcolor" is the parent's
    });
    take(kDirection, &CssStyle::fromRight, [&](const Value& v) { style.fromRight = v.keyword != 0; });
    if (const Declaration* align = winners.of[kAlign].declaration) {
        const Value& v = align->value;
        if (v.kind == Kind::Initial) {
            style.side = LineSide::Start;
        } else if (v.kind == Kind::Keyword) {
            style.side = v.keyword == kStart ? LineSide::Start : v.keyword == kEnd ? LineSide::End : LineSide::None;
            if (style.side == LineSide::None) style.align = static_cast<Align>(v.keyword);
        }
    }
    if (style.side != LineSide::None) style.align = (style.side == LineSide::End) != style.fromRight ? Align::Right : Align::Left;
    take(kLineHeight, &CssStyle::lineHeight, [&](const Value& v) {
        if (v.length.unit == Unit::None) style.lineHeight = Clamped(v.length.value, 0, 100);
        else if (style.size > 0) style.lineHeight = Clamped(points(v.length, style.size) / style.size, 0, 100);
    });
    take(kIndent, &CssStyle::indent, [&](const Value& v) { style.indent = points(v.length, width); });
    take(kWhiteSpace, &CssStyle::whiteSpace, [&](const Value& v) { style.whiteSpace = static_cast<WhiteSpace>(v.keyword); });
    take(kListStyle, &CssStyle::listStyle, [&](const Value& v) { style.listStyle = static_cast<ListStyle>(v.keyword); });
    take(kWrap, &CssStyle::anywhere, [&](const Value& v) { style.anywhere = v.keyword != 0; });
    if (const Declaration* lines = winners.of[kDecoration].declaration; lines && lines->value.kind == Kind::Keyword) {
        style.underline = style.underline || (lines->value.keyword & kUnderline) != 0;
        style.strike = style.strike || (lines->value.keyword & kStrike) != 0;
    }

    bool flex = false;
    take(kDisplay, &CssStyle::display, [&](const Value& v) {
        flex = (v.keyword & kFlex) != 0;
        style.display = static_cast<Display>(v.keyword & ~kFlex);
    });
    if (flex) take(kGap, &CssStyle::gap, [&](const Value& v) { style.gap = std::max(0.0f, points(v.length, width)); });
    take(kRatio, &CssStyle::ratio, [&](const Value& v) { style.ratio = v.length.value; });
    take(kBackground, &CssStyle::background, [&](const Value& v) {
        style.background = v.kind == Kind::Current ? style.color : v.color;
    });
    const auto length = [&](Property property, Length CssStyle::*field) {
        take(property, field, [&](const Value& v) {
            const bool keep = v.length.unit == Unit::Percent || v.length.unit == Unit::Auto;
            style.*field = keep ? v.length : Length{points(v.length, 0), Unit::Points};
        });
    };
    length(kWidth, &CssStyle::width);
    length(kHeight, &CssStyle::height);
    length(kMaxWidth, &CssStyle::maxWidth);
    length(kMinWidth, &CssStyle::minWidth);
    if (const Declaration* vertical = winners.of[kVerticalAlign].declaration) {
        const Value& v = vertical->value;
        if (v.kind == Kind::Inherit) {
            style.script = parent.script;
            style.rise = parent.rise;
            style.valign = parent.valign;
        } else if (v.kind == Kind::Length) {
            style.rise = points(v.length, style.lineHeight * style.size);
        } else if (v.kind == Kind::Keyword) {
            style.script = v.keyword == kSuper ? 1 : v.keyword == kSub ? -1 : 0;
            style.valign = v.keyword == kMiddle ? 1 : v.keyword == kBottom ? 2 : 0;
        }
    }
    take(kBreakBefore, &CssStyle::breakBefore, [&](const Value& v) { style.breakBefore = v.keyword == kBreakAlways; });
    take(kBreakAfter, &CssStyle::breakAfter, [&](const Value& v) {
        style.breakAfter = v.keyword == kBreakAlways;
        style.keepNext = v.keyword == kBreakAvoid;
    });
    take(kCollapse, &CssStyle::collapse, [&](const Value& v) { style.collapse = v.keyword != 0; });

    // The boxes' sides, in the order of Property.
    constexpr float Sides::*kSides[4] = {&Sides::top, &Sides::right, &Sides::bottom, &Sides::left};
    constexpr Edge Borders::*kEdges[4] = {&Borders::top, &Borders::right, &Borders::bottom, &Borders::left};
    for (size_t side = 0; side < 4; side++) {
        // Where it is the line's start or end, what was said of that counts if it was said later or with more weight.
        const auto winner = [&](Property first, Property start) -> const Winner& {
            const Winner& plain = winners.of[Side(first, side)];
            if (side != 1 && side != 3) return plain;
            const Winner& other = winners.of[start + ((side == 3) == style.fromRight ? 1 : 0)];
            // Of one rule's the one that stands later.
            const bool later = other.priority != plain.priority ? other.priority > plain.priority : other.declaration > plain.declaration;
            return other.declaration && later ? other : plain;
        };
        const auto sideOf = [&](Property first, Property start, const Sides& inherited, bool parentAuto, Sides& sides, bool* automatic) {
            const Winner& said = winner(first, start);
            if (!said.declaration) return;
            Value room;
            const Value* const value = given(Side(first, side), said, room);
            if (!value) return;
            const Value& v = *value;
            if (v.kind == Kind::Inherit) {
                sides.*kSides[side] = inherited.*kSides[side];
                if (automatic) *automatic = parentAuto;
            } else if (v.kind == Kind::Length) {
                sides.*kSides[side] = points(v.length, width);
                if (automatic) *automatic = v.length.unit == Unit::Auto;
            }
        };
        bool* const automatic = side == 1 ? &style.autoRight : side == 3 ? &style.autoLeft : nullptr;
        sideOf(kMargin, kMarginStart, parent.margin, side == 1 ? parent.autoRight : parent.autoLeft, style.margin, automatic);
        sideOf(kPadding, kPaddingStart, parent.padding, false, style.padding, nullptr);

        const Declaration* line = winners.of[Side(kBorderStyle, side)].declaration;
        const Edge& above = parent.borders.*kEdges[side];
        const bool inheritLine = line && line->value.kind == Kind::Inherit;
        const bool drawn = inheritLine ? above.width > 0 : line && line->value.kind == Kind::Keyword && line->value.keyword;
        if (!drawn) continue;
        Edge& edge = style.borders.*kEdges[side];
        Value room;
        const Value* const thick = given(Side(kBorderWidth, side), winner(kBorderWidth, kBorderWidthStart), room);
        edge.width = thick && thick->kind == Kind::Length    ? points(thick->length, 0)
                     : thick && thick->kind == Kind::Inherit ? above.width
                                                             : 2.25f;
        const Declaration* color = winners.of[Side(kBorderColor, side)].declaration;
        edge.color = color && color->value.kind == Kind::Color     ? color->value.color
                     : color && color->value.kind == Kind::Inherit ? above.color
                                                                   : style.color;
        if (edge.width <= 0) edge = {};
    }
    style.lastBelow = style.margin.bottom;
    if (winners.lastBelow.declaration && winners.lastBelow.priority >= winners.of[Side(kMargin, 2)].priority) {
        Value room;
        const Value* const below = given(Side(kMargin, 2), winners.lastBelow, room);
        if (below && below->kind == Kind::Length) style.lastBelow = points(below->length, width);
    }
    return style;
}

} // namespace rgui::doc
