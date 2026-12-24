// SPDX-License-Identifier: Apache-2.0
#include "doc/epub_blocks.h"

#include "doc/formula.h"
#include "doc/hash.h"
#include "doc/pictures.h"

#include "common/text_utils.h"
#include "core/inline_markdown.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <tuple>

#include <emmintrin.h>

namespace rgui::doc::epub {
namespace {

bool IsSpace(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }
bool AllSpace(std::string_view text) { return std::all_of(text.begin(), text.end(), IsSpace); }

std::string_view Trimmed(std::string_view text) {
    while (!text.empty() && IsSpace(text.front())) text.remove_prefix(1);
    while (!text.empty() && IsSpace(text.back())) text.remove_suffix(1);
    return text;
}

std::string LowerCase(std::string_view text) {
    std::string lower(text);
    for (char& c : lower) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    }
    return lower;
}

// Writes `cp` in UTF-8 at `p`, at most 4 bytes, and gives the end.
char* PutUtf8(char* p, uint32_t cp) {
    if (cp < 0x80) {
        *p++ = static_cast<char>(cp);
    } else if (cp < 0x800) {
        *p++ = static_cast<char>(0xC0 | cp >> 6);
        *p++ = static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        *p++ = static_cast<char>(0xE0 | cp >> 12);
        *p++ = static_cast<char>(0x80 | (cp >> 6 & 0x3F));
        *p++ = static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        *p++ = static_cast<char>(0xF0 | cp >> 18);
        *p++ = static_cast<char>(0x80 | (cp >> 12 & 0x3F));
        *p++ = static_cast<char>(0x80 | (cp >> 6 & 0x3F));
        *p++ = static_cast<char>(0x80 | (cp & 0x3F));
    }
    return p;
}

// The character at text[at], a reference where `references` lets one be, and the bytes it takes: U+FFFD
// for a byte that is not UTF-8.
uint32_t CharacterAt(std::string_view text, size_t at, bool references, size_t& length) {
    uint32_t cp = static_cast<unsigned char>(text[at]);
    length = 1;
    if (cp == '&' && references) {
        const size_t taken = TinyPdf::Internal::MatchCharacterReference(text, at, cp);
        if (taken == 0) return '&';
        length = taken;
    } else if (cp >= 0x80 && !RayoMd::Text::DecodeUtf8(text, at, cp, length)) {
        length = 1;
        return 0xFFFD;
    }
    return cp;
}

uint64_t Mix(uint64_t hash, uint64_t value) {
    hash = (hash ^ value) * 0x9E3779B97F4A7C15u;
    return hash ^ hash >> 32;
}
uint64_t Bits(float value) {
    uint32_t bits;
    value += 0.0f;   // -0 is 0
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

// `on` as a bit of a key.
uint64_t Flag(bool on, int bit) { return static_cast<uint64_t>(on) << bit; }

} // namespace

// ".../math/m12.svg": where RayoMD put an EPUB's formulas before 6.1.
bool IsFormulaFile(std::string_view path) {
    const size_t folder = path.rfind("math/m");
    if (folder == std::string_view::npos || folder == 0 || (path[folder - 1] != '/' && path[folder - 1] != '#')) return false;
    const std::string_view name = path.substr(folder + 6), digits = name.substr(0, name.find('.'));
    return !digits.empty() && digits.find_first_not_of("0123456789") == std::string_view::npos && name.substr(digits.size()) == ".svg";
}

std::string DecodedValue(std::string_view text) {
    text = Trimmed(text);
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80 && c != '&') {
            if (c >= 0x20) out += text[i];
            else if (IsSpace(text[i])) out += ' ';
            i++;
            continue;
        }
        size_t length;
        const uint32_t cp = CharacterAt(text, i, true, length);
        char bytes[4];
        if (cp >= 0x20 || cp == '\n') out.append(bytes, PutUtf8(bytes, cp));
        i += length;
    }
    return out;
}

float AttributeLength(std::string_view text, bool& percent) {
    text = Trimmed(text);
    size_t digits = 0;
    const double value = ToDouble(text, &digits);
    percent = digits > 0 && text.substr(digits, 1) == "%";
    return digits == 0 || !(value > 0) ? 0 : value > 100000 ? 100000 : static_cast<float>(value);
}

bool HasToken(std::string_view list, std::string_view word) {
    for (size_t at = 0; at < list.size();) {
        while (at < list.size() && IsSpace(list[at])) at++;
        const size_t begin = at;
        while (at < list.size() && !IsSpace(list[at])) at++;
        if (list.substr(begin, at - begin) == word) return !word.empty();
    }
    return false;
}

std::string LinkTarget(std::string_view part, std::string_view href) {
    std::string target = DecodedValue(href);
    // A scheme: letters, digits and "+-." before the first colon.
    const auto inScheme = [](char c, bool first) {
        const char letter = static_cast<char>(c | 0x20);
        return (letter >= 'a' && letter <= 'z') || (!first && ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.'));
    };
    size_t i = 0;
    while (i < target.size() && inScheme(target[i], i == 0)) i++;
    if ((i > 0 && i < target.size() && target[i] == ':') || target.compare(0, 2, "//") == 0) return target;
    const size_t hash = target.find('#');
    const std::string_view path = std::string_view(target).substr(0, hash);
    std::string place = "#";
    if (path.empty()) {
        if (hash == std::string::npos) return {};
        place += part;
    } else {
        const std::string resolved = ResolvePart(part, path);
        if (resolved.empty()) return {};
        place += resolved;
    }
    if (hash == std::string::npos || hash + 1 == target.size()) return place;
    place += '#';
    for (size_t at = hash + 1; at < target.size(); at++) {
        const auto digit = [&](size_t d) {
            const char c = d < target.size() ? target[d] : ' ';
            return c >= '0' && c <= '9' ? c - '0' : (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10 : -1;
        };
        if (target[at] == '%' && digit(at + 1) >= 0 && digit(at + 2) >= 0) {
            place += static_cast<char>(digit(at + 1) * 16 + digit(at + 2));
            at += 2;
        } else {
            place += target[at];
        }
    }
    return place;
}

// ---- styles -----------------------------------------------------------------------------------------

StyleTable::StyleTable() : styles_(std::make_shared<Styles>()) {
    styles_->tabs.emplace_back();
    styles_->defaultTab = 24;   // four characters of code at its usual size
    Family("serif");
    Char(CharStyle());
}

Styles& StyleTable::Edit() {
    if (shared_) styles_ = std::make_shared<Styles>(*styles_);
    shared_ = false;
    return *styles_;
}

bool StyleTable::NearlyFull() const {
    return overflowed_ || std::max({styles_->chars.size(), styles_->paragraphs.size(), styles_->families.size()}) > 50000;
}

namespace {

// The number of `style` in `all`, added when it is new and there is a number left.
template <typename Style, typename Add>
uint16_t Numbered(const Style& style, uint64_t hash, std::unordered_map<uint64_t, uint16_t>& numbers,
                  const std::vector<Style>& all, bool& overflowed, const Add& add) {
    for (;; hash++) {
        const auto found = numbers.find(hash);
        if (found == numbers.end()) break;
        if (all[found->second] == style) return found->second;
    }
    if (all.size() > 0xFFFF) {
        overflowed = true;
        return 0;
    }
    const uint16_t number = static_cast<uint16_t>(all.size());
    numbers.emplace(hash, number);
    add(style);
    return number;
}

} // namespace

uint16_t StyleTable::Char(const CharStyle& s) {
    uint64_t hash = Mix(s.family, static_cast<uint64_t>(s.script + 1) | Flag(s.bold, 2) | Flag(s.italic, 3) | Flag(s.underline, 4) |
                                      Flag(s.strike, 5) | Flag(s.code, 6) | Flag(s.mark, 7) | Flag(s.keep, 8) | Bits(s.size) << 32);
    hash = Mix(hash, static_cast<uint64_t>(s.color) << 32 | s.fill);
    return Numbered(s, hash, chars_, styles_->chars, overflowed_,
                    [&](const CharStyle& style) { Edit().chars.push_back(style); });
}

uint16_t StyleTable::Paragraph(const ParagraphStyle& s) {
    uint64_t hash = Mix(static_cast<uint64_t>(s.role) | s.level << 8 | static_cast<uint64_t>(s.align) << 16 |
                            static_cast<uint64_t>(s.rule) << 20 | Flag(s.keepNext, 24) | Flag(s.keepLines, 25) |
                            Flag(s.widowControl, 26) | Flag(s.breakBefore, 27) | Flag(s.preserve, 28) | Flag(s.fromRight, 29),
                        static_cast<uint64_t>(s.tabs) << 16 | s.mark);
    hash = Mix(hash, Bits(s.line) << 32 | Bits(s.left));
    hash = Mix(hash, Bits(s.right) << 32 | Bits(s.first));
    hash = Mix(hash, Bits(s.before) << 32 | Bits(s.after));
    return Numbered(s, hash, paragraphs_, styles_->paragraphs, overflowed_,
                    [&](const ParagraphStyle& style) { Edit().paragraphs.push_back(style); });
}

uint16_t StyleTable::Family(std::string_view list) {
    const auto found = families_.find(std::string(list));
    if (found != families_.end()) return found->second;
    if (styles_->families.size() > 0xFFFF) {
        overflowed_ = true;
        return 0;
    }
    // Each name once: "monospace, monospace" is a way to ask browsers for a size, not for a font.
    std::string names;
    for (size_t at = 0; at < list.size();) {
        const size_t end = std::min(list.find(',', at), list.size());
        const std::string_view name = list.substr(at, end - at);
        at = end + 1;
        const size_t last = names.rfind(',');
        if (std::string_view(names).substr(last == std::string::npos ? 0 : last + 1) == name) continue;
        if (!names.empty()) names += ',';
        names += name;
    }
    uint16_t number = static_cast<uint16_t>(styles_->families.size());
    if (names != list) number = Family(names);
    else Edit().families.push_back(std::move(names));
    families_.emplace(std::string(list), number);
    return number;
}

// ---- pictures ---------------------------------------------------------------------------------------

uint32_t MediaTable::Add(std::string name) {
    const uint32_t index = static_cast<uint32_t>(media_.size());
    index_.emplace(name, index);
    media_.emplace_back();
    media_.back().name = std::move(name);
    inline_.push_back(false);
    return index;
}

uint32_t MediaTable::Part(const std::string& name) {
    const auto found = index_.find(name);
    return found != index_.end() ? found->second : Add(name);
}

uint32_t MediaTable::Inline(std::string_view markup) {
    const uint64_t key = HashBytes(markup);
    char name[32] = "inline-";
    for (int digit = 0; digit < 16; digit++) name[7 + digit] = "0123456789abcdef"[key >> (60 - 4 * digit) & 15];
    const auto found = index_.find(name);
    if (found != index_.end()) return found->second;
    const uint32_t index = Add(name);
    media_[index].bytes = std::make_shared<const std::string>(markup);
    media_[index].key = key;
    inline_[index] = true;
    return index;
}

void MediaTable::Refresh(Package& package) {
    for (size_t i = 0; i < media_.size(); i++) {
        if (inline_[i]) continue;
        Media& media = media_[i];
        std::shared_ptr<const std::string> bytes = package.Part(media.name);
        if (bytes == media.bytes || (bytes && media.bytes && *bytes == *media.bytes)) continue;
        media.key = bytes ? HashBytes(*bytes) : 0;
        // The same bytes in a DOCX are shown another way, and so have another key.
        media.turn = bytes ? PictureTurn(*bytes) : 1;
        media.key ^= static_cast<uint64_t>(media.turn - 1) << 56;
        media.bytes = std::move(bytes);
    }
}

// ---- elements ---------------------------------------------------------------------------------------

void Element::Read(const XmlReader& reader) {
    static_cast<Attributes&>(*this) = Attributes();
    tag = reader.Name();
    local = reader.LocalName();
    std::string_view name;   // an <a name="...">, the older way to give an id
    const bool sized = local == "td" || local == "th" || local == "tr" || local == "table" || local == "hr";
    const auto hint = [this](Hint what, std::string_view given) {
        if (hintCount < std::size(hints)) hints[hintCount++] = {what, given};
    };
    for (const XmlReader::Pair& pair : reader.Attributes()) {
        const std::string_view n = pair.name;
        const std::string_view v = pair.value;
        switch (n.size()) {
        case 2:
            if (n == "id") id = v;
            break;
        case 3:
            if (n == "src") src = v;
            else if (n == "alt") alt = v;
            else if (n == "dir") hint(Hint::Dir, v);
            break;
        case 4:
            if (n == "href") href = v;
            else if (n == "role") role = v;
            else if (n == "type") hint(Hint::Type, v);
            else if (n == "name") name = v;
            else if (n == "face") hint(Hint::Face, v);
            else if (n == "size") hint(Hint::Size, v);
            else if (n == "text") hint(Hint::Text, v);
            break;
        case 5:
            if (n == "class") classes = v;
            else if (n == "style") style = v;
            else if (n == "width") sized ? hint(Hint::Width, v) : void(width = v);
            else if (n == "start") start = v;
            else if (n == "value") value = v;
            else if (n == "align") hint(Hint::Align, v);
            else if (n == "color") hint(Hint::Color, v);
            break;
        case 6:
            if (n == "height") sized ? hint(Hint::Height, v) : void(height = v);
            else if (n == "hidden") hidden = true;
            else if (n == "valign") hint(Hint::Valign, v);
            else if (n == "border") hint(Hint::Border, v);
            else if (n == "xml:id") id = v;
            break;
        case 7:
            if (n == "colspan") colspan = v;
            else if (n == "rowspan") rowspan = v;
            else if (n == "display") display = v;
            else if (n == "bgcolor") hint(Hint::Bgcolor, v);
            break;
        case 9:
            if (n == "epub:type") type = v;
            break;
        case 10:
            if (n == "aria-label") label = v;
            break;
        case 11:
            if (n == "cellpadding") hint(Hint::Cellpadding, v);
            break;
        default: break;
        }
    }
    if (id.empty() && local == "a") id = name;
}

namespace {

// Declarations for a presentational attribute of `name`; what a table's say of its cells goes to `cells`.
void AddHint(const std::string& name, Element::Hint hint, std::string_view written, std::string& hints, std::string& cells) {
    using Hint = Element::Hint;
    const std::string value = DecodedValue(written);
    const auto pixels = [&](const char* property) {
        bool percent = false;
        const float length = AttributeLength(value, percent);
        if (length <= 0 && value != "0") return std::string();
        return property + std::to_string(length) + (percent ? "%;" : "px;");
    };
    switch (hint) {
    case Hint::Align: {
        const std::string side = LowerCase(value);
        if (name == "table" || name == "hr") {
            if (side == "center" || side == "right") hints += "margin-left:auto;";
            if (side == "center" || side == "left") hints += "margin-right:auto;";
            if (side == "left" && name == "hr") hints += "margin-left:0;";
            if (side == "right" && name == "hr") hints += "margin-right:0;";
        } else if (name != "img") {
            hints += "text-align:" + side + ";";
        }
        break;
    }
    case Hint::Valign: hints += "vertical-align:" + value + ";"; break;
    case Hint::Bgcolor: hints += "background-color:" + value + ";"; break;
    case Hint::Border:
        if (name == "table" && ToInt(value, 1) > 0) cells += "border:.75pt solid gray;";
        break;
    case Hint::Cellpadding:
        if (name == "table") cells += pixels("padding:");
        break;
    case Hint::Color: hints += "color:" + value + ";"; break;
    case Hint::Dir: hints += "direction:" + value + ";"; break;
    case Hint::Text:
        if (name == "body") hints += "color:" + value + ";";
        break;
    case Hint::Face: hints += "font-family:" + value + ";"; break;
    case Hint::Size: {
        if (name != "font") break;
        const int number = ToInt(value, 3);
        const bool step = !value.empty() && (value[0] == '+' || value[0] == '-');
        constexpr const char* kSizes[7] = {"x-small", "small", "medium", "large", "x-large", "xx-large", "xxx-large"};
        const int size = std::clamp(step ? 3 + std::clamp(number, -9, 9) : number, 1, 7);
        hints += std::string("font-size:") + kSizes[size - 1] + ";";
        break;
    }
    case Hint::Type:
        if (name != "ol" && name != "ul" && name != "li") break;
        hints += "list-style-type:";
        hints += value == "a"   ? "lower-alpha"
                 : value == "A" ? "upper-alpha"
                 : value == "i" ? "lower-roman"
                 : value == "I" ? "upper-roman"
                 : value == "1" ? "decimal"
                                : LowerCase(value);
        hints += ';';
        break;
    case Hint::Width: hints += pixels("width:"); break;
    case Hint::Height: hints += pixels("height:"); break;
    }
}

bool Any(const Sides& s) { return s.top != 0 || s.left != 0 || s.bottom != 0 || s.right != 0; }
bool Any(const Borders& b) { return b.top.width > 0 || b.left.width > 0 || b.bottom.width > 0 || b.right.width > 0; }

// The width a block asks for, in points; 0 for none, or none narrower than its container.
float GivenWidth(const CssStyle& style) {
    float width = 0;
    for (const Length* length : {&style.width, &style.maxWidth}) {
        const float points = length->unit == Length::Unit::Points    ? length->value
                             : length->unit == Length::Unit::Percent ? length->value * ChapterStyles::kWidth / 100
                                                                     : 0;
        if (points > 0 && (width == 0 || points < width)) width = points;
    }
    return width < ChapterStyles::kWidth ? width : 0;
}

Kind KindOf(const std::string& name, Display display) {
    if (name == "html" || name == "body") return display == Display::None ? Kind::Skip : Kind::Page;
    if (display == Display::None ||
        HasToken("script style template head title meta link base noscript iframe input select textarea button audio video "
                 "canvas embed param source track map area datalist progress meter rp", name)) {
        return Kind::Skip;
    }
    if (name == "br") return Kind::Break;
    if (name == "hr") return Kind::Rule;
    if (name == "img") return Kind::Picture;
    if (name == "svg") return Kind::Svg;
    if (name == "math") return Kind::Math;
    switch (display) {
    case Display::Table: return Kind::Table;
    case Display::TableRow: return Kind::TableRow;
    case Display::TableCell: return Kind::TableCell;
    case Display::TableGroup: return Kind::TableGroup;
    case Display::TableHeader: return Kind::TableHeader;
    case Display::Block:
    case Display::ListItem:
        if (name == "ul" || name == "ol" || name == "menu" || name == "dir") return Kind::List;
        return name == "li" && display == Display::ListItem ? Kind::Item : Kind::Block;
    default: return Kind::Inline;
    }
}

const StyleSheet& BrowserSheet() {
    static const StyleSheet sheet;
    return sheet;
}

} // namespace

// ---- a chapter's styles -----------------------------------------------------------------------------

ChapterStyles::ChapterStyles(std::vector<Source> sources, StyleTable& table) : sources_(std::move(sources)), table_(table) {
    for (const Source& source : sources_) {
        const size_t before = sheet_.Fonts().size();
        sheet_.Add(*source.text);
        bytes_ += source.text->size();
        for (size_t i = before; i < sheet_.Fonts().size(); i++) fonts_.push_back({sheet_.Fonts()[i], source.part});
    }
    asked_ = sheet_.AskedOfSiblings();
    root_.hash = 1;
    root_.kind = Kind::Page;
    root_.block = true;
    root_.style.size = kRootSize;
    CharStyle chars;
    chars.family = table_.Family(root_.style.family);
    chars.size = kRootSize;
    root_.chars = table_.Char(chars);
    slots_.resize(256);
}

bool ChapterStyles::Same(const std::vector<Source>& sources) {
    if (sources.size() != sources_.size()) return false;
    for (size_t i = 0; i < sources.size(); i++) {
        if (sources[i].part != sources_[i].part) return false;
        if (sources[i].text != sources_[i].text && *sources[i].text != *sources_[i].text) return false;
    }
    // The next chapter's are most likely the same strings.
    for (size_t i = 0; i < sources.size(); i++) sources_[i].text = sources[i].text;
    return true;
}

void ChapterStyles::Grow() {
    std::vector<StyleNode*> slots(slots_.size() * 2);
    for (StyleNode* node : slots_) {
        if (!node) continue;
        size_t at = node->hash & (slots.size() - 1);
        while (slots[at]) at = (at + 1) & (slots.size() - 1);
        slots[at] = node;
    }
    slots_ = std::move(slots);
}

const StyleNode* ChapterStyles::Child(const StyleNode* parent, const Element& element, uint64_t after,
                                      std::unique_ptr<StyleNode>& spare) {
    const bool idCounts = !element.id.empty() && sheet_.NamesId(element.id);
    key_.assign(element.tag);
    key_ += element.href.data() ? '\2' : '\1';
    key_ += element.classes;
    key_ += '\1';
    key_ += element.style;
    key_ += '\1';
    key_ += element.type;
    for (size_t i = 0; i < element.hintCount; i++) {
        key_ += '\1';
        key_ += static_cast<char>('A' + static_cast<int>(element.hints[i].hint));
        key_ += element.hints[i].value;
    }
    if (idCounts) {
        key_ += '\3';
        key_ += element.id;
    }
    if (after != 0) {
        key_ += '\4';
        key_.append(reinterpret_cast<const char*>(&after), sizeof after);
    }
    uint64_t hash = 0;
    size_t slot = 0;
    if (Kept(parent)) {
        hash = HashBytes(key_, parent->hash) | 1;
        for (slot = hash & (slots_.size() - 1); slots_[slot]; slot = (slot + 1) & (slots_.size() - 1)) {
            const StyleNode* node = slots_[slot];
            if (node->hash == hash && node->parent == parent && node->key == key_) return node;
        }
    }
    if (hash == 0 || nodes_.size() >= kMaxNodes) {
        spare = std::make_unique<StyleNode>();
        Make(*spare, parent, element, after, idCounts);
        return spare.get();
    }
    nodes_.emplace_back();
    StyleNode& node = nodes_.back();
    node.hash = hash;
    node.key = key_;
    Make(node, parent, element, after, idCounts);
    slots_[slot] = &node;
    if (nodes_.size() * 2 > slots_.size()) Grow();
    return &node;
}

void ChapterStyles::Make(StyleNode& node, const StyleNode* parent, const Element& element, uint64_t after, bool idCounts) {
    node.parent = parent;
    node.tag = element.tag;
    node.name = LowerCase(element.local);
    if (idCounts) node.id = DecodedValue(element.id);
    node.classes = DecodedValue(element.classes);
    node.type = DecodedValue(element.type);
    if (node.name == "td" || node.name == "th") {
        const StyleNode* table = parent;
        while (table && table->name != "table") table = table->parent;
        if (table) node.hints = table->cellHints;
    }
    if (node.name == "a" && !element.href.data()) node.hints = "color:inherit;text-decoration:none;";
    for (size_t i = 0; i < element.hintCount; i++) {
        AddHint(node.name, element.hints[i].hint, element.hints[i].value, node.hints, node.cellHints);
    }
    node.element = {node.name, node.id, node.classes, node.type, node.hints, &parent->element, after};
    const StyleSheet& sheet = Exhausted() ? BrowserSheet() : sheet_;
    node.following = sheet.Following(node.element, &work_);
    node.style = sheet.Resolve(node.element, parent->style, DecodedValue(element.style), kRootSize, kWidth, &work_);
    CssStyle& style = node.style;

    node.kind = KindOf(node.name, style.display);
    const bool picture = node.kind == Kind::Picture || node.kind == Kind::Svg || node.kind == Kind::Math;
    node.block = picture ? style.display == Display::Block
                         : node.kind != Kind::Inline && node.kind != Kind::Skip && node.kind != Kind::Break;
    node.pre = parent->pre || node.name == "pre";
    node.preserve = style.whiteSpace == WhiteSpace::Pre || style.whiteSpace == WhiteSpace::PreWrap;
    node.role = parent->role;
    node.level = parent->level;
    if (node.name.size() == 2 && node.name[0] == 'h' && node.name[1] >= '1' && node.name[1] <= '6') {
        node.role = Role::Heading;
        node.level = static_cast<uint8_t>(node.name[1] - '0');
    } else if (node.name == "pre") {
        node.role = node.boxRole = Role::Code;
        node.level = 0;
    } else if (node.name == "blockquote") {
        node.boxRole = Role::Quote;
    } else if (node.name == "div" && HasToken(node.classes, "alert")) {
        for (char kind = '1'; kind <= '7'; kind++) {
            const char name[2] = {'a', kind};
            if (HasToken(node.classes, std::string_view(name, 2))) node.alert = static_cast<uint8_t>(kind - '0');
        }
        if (node.alert != 0) node.boxRole = Role::Quote;
    }
    node.displayMath = (node.name == "p" && HasToken(node.classes, "math")) ||
                       (node.name == "span" && HasToken(node.classes, "md"));
    node.formula = (node.kind == Kind::Svg || node.kind == Kind::Picture) && HasToken(node.classes, "mi");

    if (node.block) {
        if (node.kind == Kind::List || node.kind == Kind::Item) {
            float& start = style.fromRight ? style.padding.right : style.padding.left;
            (style.fromRight ? node.listRight : node.listLeft) = start;
            start = 0;
        }
        node.align = style.align;
        const bool automatic = style.autoLeft || style.autoRight;
        if (picture && style.autoLeft) node.align = style.autoRight ? Align::Center : Align::Right;
        else if (picture && style.autoRight) node.align = Align::Left;
        if (node.kind != Kind::Page && !picture) {
            node.hard = Any(style.borders) || style.background != 0 || Any(style.padding) || node.boxRole != Role::Body ||
                        (automatic && GivenWidth(style) > 0);
        }
        node.soft = node.kind != Kind::Page && (Any(style.margin) || style.lastBelow != 0);
    } else {
        node.code = !node.pre && (parent->code || node.name == "code");
        node.mark = parent->mark || node.name == "mark";
        node.fill = style.background != 0 && !picture ? style.background : parent->fill;
        node.script = parent->script;
        if (!picture) {
            const float raised = style.size > 0 ? style.rise / style.size : 0;
            const int8_t script = style.script != 0 ? style.script : raised >= 0.2f ? 1 : raised <= -0.1f ? -1 : 0;
            if (script != 0) {
                node.script = script;
                style.size = parent->style.size;   // the layout makes scripts smaller
            }
        }
    }
    CharStyle chars;
    chars.family = table_.Family(style.family);
    chars.script = node.script;
    chars.bold = style.bold;
    chars.italic = style.italic;
    chars.underline = style.underline;
    chars.strike = style.strike;
    chars.code = node.code;
    chars.mark = node.mark;
    chars.keep = style.whiteSpace == WhiteSpace::NoWrap;
    chars.size = std::max(style.size, 1.0f);
    chars.color = style.color;
    chars.fill = node.fill;
    node.chars = table_.Char(chars);
}

// ---- notes ------------------------------------------------------------------------------------------

namespace {

bool IsReference(const Element& element) {
    return element.local == "a" && element.href.data() &&
           (HasToken(element.type, "noteref") || HasToken(element.role, "doc-noteref"));
}

} // namespace

void Notes::Scan(const std::string& part, std::string_view xhtml) {
    XmlReader reader(xhtml);
    Element element;
    std::vector<std::string_view> ids;   // of the open elements
    size_t list = 0;                     // the depth of an open section of notes
    const auto place = [&](std::string_view id) { return part + '#' + DecodedValue(id); };
    for (;;) {
        const XmlReader::Token token = reader.Next();
        if (token == XmlReader::Token::Done || token == XmlReader::Token::Error) return;
        if (token == XmlReader::Token::End) {
            if (reader.Depth() < list) list = 0;
            ids.resize(reader.Depth());
        }
        if (token != XmlReader::Token::Start) continue;
        element.Read(reader);
        const size_t depth = reader.Depth();
        const std::string_view above = ids.empty() ? std::string_view() : ids.back();
        ids.push_back(element.id);
        if (IsReference(element)) {
            const std::string target = LinkTarget(part, element.href);
            if (target.size() < 2 || target[0] != '#') continue;
            for (const std::string_view id : {element.id, above}) {
                if (!id.empty()) references.insert(place(id));
            }
            std::string label;
            while (reader.Depth() >= depth) {
                const XmlReader::Token inner = reader.Next();
                if (inner == XmlReader::Token::Error || inner == XmlReader::Token::Done) return;
                if (inner != XmlReader::Token::Text || label.size() >= 32) continue;
                label += DecodedValue(reader.Text().substr(0, 256));
            }
            ids.resize(reader.Depth());
            Note& note = byName[target.substr(1)];
            if (!note.referred) note.label = std::move(label);
            note.referred = true;
            continue;
        }
        const auto typed = [&](std::string_view type, std::string_view role) {
            return HasToken(element.type, type) || HasToken(element.role, role);
        };
        const bool note = typed("footnote", "doc-footnote") || typed("endnote", "doc-endnote") ||
                          HasToken(element.type, "rearnote") || HasToken(element.type, "note") ||
                          (list != 0 && element.local == "li");
        if (note && !element.id.empty()) byName[place(element.id)].note = true;
        const bool section = typed("footnotes", "doc-endnotes") || HasToken(element.type, "endnotes") ||
                             HasToken(element.type, "rearnotes");
        if (list == 0 && section) list = depth;
    }
}

// ---- the builder: chunks ----------------------------------------------------------------------------

void TextBuffer::Grow(size_t size) {
    capacity_ = std::max(capacity_ * 2, size_ + size + 4096);
    std::unique_ptr<char[]> data(new char[capacity_]);
    if (size_ > 0) std::memcpy(data.get(), data_.get(), size_);
    data_ = std::move(data);
}

void TextBuffer::Append(std::string_view text) {
    if (text.empty()) return;
    std::memcpy(Room(text.size()), text.data(), text.size());
    size_ += text.size();
}

void BlockBuilder::Scratch::Clear() {
    text.Cut(0);
    side.clear();
    nodes.clear();
    paragraphs.clear();
    runs.clear();
    objects.clear();
    boxes.clear();
    tables.clear();
    rows.clear();
    cells.clear();
    links.clear();
    anchors.clear();
    lists.clear();
    counters = 0;
}

size_t BlockBuilder::Units(const Chunk& chunk) {
    return chunk.nodes.size() + chunk.paragraphs.size() + chunk.runs.size() + chunk.anchors.size() + chunk.links.size() +
           chunk.lists.size() * 8 + chunk.text.size() / 64;
}

std::shared_ptr<const Chunk> BlockBuilder::Finish(size_t end) {
    auto chunk = std::make_shared<Chunk>();
    const uint32_t side = static_cast<uint32_t>(out_.text.Size());
    chunk->text.reserve(side + out_.side.size());
    chunk->text.append(out_.text.View());
    chunk->text += out_.side;
    for (Object& object : out_.objects) {
        object.textBegin += side;
        object.textEnd += side;
    }
    for (Link& link : out_.links) {
        link.begin += side;
        link.end += side;
    }
    const uint32_t last = out_.paragraphs.empty() ? 0 : static_cast<uint32_t>(out_.paragraphs.size() - 1);
    for (Anchor& anchor : out_.anchors) {
        anchor.begin += side;
        anchor.end += side;
        anchor.paragraph = std::min(anchor.paragraph, last);
    }
    chunk->nodes.assign(out_.nodes.begin(), out_.nodes.end());
    chunk->paragraphs.assign(out_.paragraphs.begin(), out_.paragraphs.end());
    chunk->runs.assign(out_.runs.begin(), out_.runs.end());
    chunk->objects.assign(out_.objects.begin(), out_.objects.end());
    chunk->boxes.assign(out_.boxes.begin(), out_.boxes.end());
    chunk->tables.assign(out_.tables.begin(), out_.tables.end());
    chunk->rows.assign(out_.rows.begin(), out_.rows.end());
    chunk->cells.assign(out_.cells.begin(), out_.cells.end());
    chunk->links.assign(out_.links.begin(), out_.links.end());
    chunk->anchors.assign(out_.anchors.begin(), out_.anchors.end());
    chunk->lists.assign(out_.lists.begin(), out_.lists.end());
    chunk->markup = end - chunkAt_;
    out_.Clear();
    for (Frame& frame : frames_) {
        frame.nodes = 0;
        frame.last = nullptr;
    }
    return chunk;
}

void BlockBuilder::CutChunk(size_t at, size_t tagEnd, const StyleNode* state, uint64_t after) {
    chapter_->chunks.push_back(Finish(at));
    chapter_->starts.push_back({at, tagEnd, sheets_->Kept(state) ? state : nullptr, after});
    chunkAt_ = at;
}

// At the start tag of a block in transparent elements alone: ends the chunk here when it is long enough, and
// goes on with the chunks of the earlier reading where they fit. `after`: the block's CssElement::after.
void BlockBuilder::MaybeCut(uint64_t after) {
    const size_t at = reader_.TokenAt();
    const bool enough = at - chunkAt_ >= chunkMarkup_;
    // An anchor before this block stands with its text.
    const bool waiting = !out_.anchors.empty() && out_.anchors.back().paragraph == out_.paragraphs.size();
    const StyleNode* const state = frames_.back().node;
    const size_t ends = old_ ? old_->starts.size() : 0;
    if (tail_ < ends) {
        const ChunkStart& start = old_->starts[tail_];
        const size_t place = start.at + shift_;
        if (at < changedEnd_ && at < place) {
            if (enough && !waiting) CutChunk(at, reader_.At(), state, after);
            return;
        }
        if (at < place) return;   // the old chunks are met ahead
        if (at > place || start.state != state || !state || start.after != after) {
            tail_ = ends;         // the markup around them is another now
        } else if (!enough || waiting) {
            tail_++;
            return;
        } else {
            chapter_->chunks.push_back(Finish(at));
            for (size_t i = tail_; i < ends; i++) {
                const ChunkStart& taken = old_->starts[i];
                chapter_->starts.push_back({taken.at + shift_, taken.tagEnd + shift_, taken.state, taken.after});
                chapter_->chunks.push_back(old_->chunks[i]);
            }
            ended_ = true;
            return;
        }
    }
    if (enough && !waiting) CutChunk(at, reader_.At(), state, after);
}

namespace {

size_t CommonStart(std::string_view a, std::string_view b) {
    const size_t size = std::min(a.size(), b.size());
    constexpr size_t kStep = 1024;
    size_t at = 0;
    while (at + kStep <= size && std::memcmp(a.data() + at, b.data() + at, kStep) == 0) at += kStep;
    while (at < size && a[at] == b[at]) at++;
    return at;
}

// At most `limit` bytes.
size_t CommonEnd(std::string_view a, std::string_view b, size_t limit) {
    constexpr size_t kStep = 1024;
    const char* const aEnd = a.data() + a.size();
    const char* const bEnd = b.data() + b.size();
    size_t at = 0;
    while (at + kStep <= limit && std::memcmp(aEnd - at - kStep, bEnd - at - kStep, kStep) == 0) at += kStep;
    while (at < limit && a[a.size() - at - 1] == b[b.size() - at - 1]) at++;
    return at;
}

} // namespace

// The frames and the reader for going on at `at` inside the elements of `state`, `after` the next one's CssElement::after.
void BlockBuilder::Open(size_t at, const StyleNode* state, uint64_t after) {
    out_.Clear();
    lists_.clear();
    tableDepth_ = 0;
    opaque_ = 0;
    itemPending_ = open_ = ended_ = wayBack_ = false;
    chunkAt_ = at;
    std::vector<const StyleNode*> path;
    for (const StyleNode* node = state; node; node = node->parent) path.push_back(node);
    reader_ = XmlReader(xhtml_, at);
    frames_.clear();
    for (size_t i = path.size(); i-- > 0;) {
        Frame frame;
        frame.node = path[i];
        frame.kind = path[i]->kind == Kind::Inline ? Kind::Inline : Kind::Block;
        frame.block = frame.kind == Kind::Inline ? frames_.back().block : static_cast<uint32_t>(frames_.size());
        frame.transparent = true;
        frame.used = true;
        frame.after = i > 0 ? path[i - 1]->following : after;
        frames_.push_back(frame);
        if (path[i]->parent) reader_.Enter(path[i]->tag);
    }
}

bool BlockBuilder::Read(Chapter& chapter, size_t at, const StyleNode* state, const Chapter* old, size_t chunkMarkup,
                        const std::atomic<bool>* cancel) {
    chapter_ = &chapter;
    sheets_ = chapter.styles.get();
    xhtml_ = *chapter.bytes;
    chunkMarkup_ = chunkMarkup;
    cancel_ = cancel;
    inNote_ = false;
    old_ = nullptr;
    tail_ = 0;
    chapter.starts.clear();
    chapter.chunks.clear();
    uint64_t after = CssElement::kFirst & sheets_->Asked();
    if (old && !old->starts.empty() && old->starts[0].state == state && sheets_->Kept(state)) {
        const size_t from = old->starts[0].at;
        const std::string_view before = std::string_view(*old->bytes).substr(from);
        const std::string_view now = xhtml_.substr(at);
        const size_t same = CommonStart(before, now);
        const size_t count = old->starts.size();
        // The chunks up to the one where the change is; all, when there is none.
        size_t kept = same == before.size() && same == now.size() ? count : 0;
        while (kept + 1 < count && old->starts[kept + 1].state && old->starts[kept + 1].tagEnd - from <= same) kept++;
        for (size_t i = 0; i < kept; i++) {
            const ChunkStart& start = old->starts[i];
            chapter.starts.push_back({start.at - from + at, start.tagEnd - from + at, start.state, start.after});
            chapter.chunks.push_back(old->chunks[i]);
        }
        if (kept == count) return true;
        at = old->starts[kept].at - from + at;
        state = old->starts[kept].state;
        after = old->starts[kept].after;
        const size_t end = CommonEnd(before, now, std::min(before.size(), now.size()) - same);
        old_ = old;
        shift_ = xhtml_.size() - old->bytes->size();
        changedEnd_ = xhtml_.size() - end;
        tail_ = kept + 1;
        while (tail_ < count && old->starts[tail_].at < old->bytes->size() - end) tail_++;
    }
    Open(at, state, after);
    chapter.starts.push_back({at, at, sheets_->Kept(state) ? state : nullptr, after});
    if (chapter.chunks.empty()) AddAnchor({});
    if (!ReadTokens()) return false;
    if (chapter.chunks.size() == chapter.starts.size()) return true;   // went over to the old chunks
    while (!frames_.empty()) End();
    chapter.chunks.push_back(Finish(xhtml_.size()));
    return true;
}

// Reads tokens until the chapter, the note or what is wanted of them ends. False when cancelled.
bool BlockBuilder::ReadTokens() {
    const size_t depth = reader_.Depth();
    for (size_t tokens = 1; !ended_; tokens++) {
        if ((tokens & 1023) == 0) {
            if (cancel_ && cancel_->load(std::memory_order_relaxed)) return false;
            const size_t units = out_.nodes.size() + out_.paragraphs.size() + out_.runs.size() + out_.lists.size() * 8;
            if (units > kMaxUnits) return true;
        }
        switch (reader_.Next()) {
        case XmlReader::Token::Start: Start(); break;
        case XmlReader::Token::End:
            End();
            if (inNote_ && reader_.Depth() <= depth) return true;
            break;
        case XmlReader::Token::Text: Text(reader_.Text(), !reader_.Cdata()); break;
        default: return true;
        }
    }
    return true;
}

// ---- the builder: elements --------------------------------------------------------------------------

void BlockBuilder::Start() {
    element_.Read(reader_);
    if (spares_.size() <= frames_.size()) spares_.resize(frames_.size() + 1);
    Frame& parent = frames_.back();
    const uint64_t after = parent.after & sheets_->Asked();
    const StyleNode* const node = sheets_->Child(parent.node, element_, after, spares_[frames_.size()]);
    parent.after = node->following;
    parent.last = nullptr;
    if (node->kind == Kind::Skip || element_.hidden || (notes_ && !element_.id.empty() && TakeNote(after))) {
        reader_.Skip();
        return;
    }
    if (node->block) {
        CloseParagraph();
        if (opaque_ == 0) MaybeCut(after);
        if (ended_) return;
    }
    if (!element_.id.empty()) AddAnchor(element_.id);
    const bool textless =
        node->kind == Kind::Rule || node->kind == Kind::List || node->kind == Kind::Item || node->kind == Kind::Table;
    if (itemPending_ && textless) FlushItem();
    const Kind within = Block().kind;
    const bool inTable = within == Kind::Table || within == Kind::TableGroup;
    switch (node->kind) {
    case Kind::Break:
        AddBreak();
        reader_.Skip();
        return;
    case Kind::Rule:
        AddRule(node);
        reader_.Skip();
        return;
    case Kind::Picture:
    case Kind::Svg:
    case Kind::Math:
        if (node->block) StartBlock(node, Kind::Block);
        if (node->kind == Kind::Picture) AddPicture(node);
        else if (node->kind == Kind::Svg) AddSvg(node);
        else AddMath(node);
        if (node->block) EndBlock();
        return;
    case Kind::Inline: {
        if (node->name == "a" && element_.href.data()) {
            if (notes_ && (TakeReference() || IsWayBack())) {
                reader_.Skip();
                return;
            }
            Push(node, Kind::Inline);
            frames_.back().link = AddLink(element_.href);
            return;
        }
        Push(node, Kind::Inline);
        if (node->name == "rt") {
            Text("(", false);
            frames_.back().closer = ")";
        } else if (node->name == "q") {
            Text("\xE2\x80\x9C", false);
            frames_.back().closer = "\xE2\x80\x9D";
        }
        return;
    }
    case Kind::List: {
        StartBlock(node, Kind::List);
        OpenList list;
        list.level = static_cast<uint8_t>(std::min<size_t>(lists_.size(), 8));
        list.start = ToInt(DecodedValue(element_.start), 1);
        lists_.push_back(list);
        return;
    }
    case Kind::Item: StartItem(node); return;
    case Kind::Table: StartTable(node); return;
    case Kind::TableGroup:
    case Kind::TableHeader:
        if (within != Kind::Table) break;
        EndRow(TableNow());
        TableNow().group = node;
        Push(node, Kind::TableGroup);
        return;
    case Kind::TableRow:
        if (!inTable) break;
        StartRow(TableNow(), node);
        Push(node, Kind::TableRow);
        return;
    case Kind::TableCell: {
        if (!inTable && within != Kind::TableRow) break;
        const int rows = ToInt(DecodedValue(element_.rowspan), 1);
        StartCell(TableNow(), node, static_cast<uint32_t>(std::clamp(ToInt(DecodedValue(element_.colspan), 1), 1, 1000)),
                  static_cast<uint32_t>(rows == 0 ? 65534 : std::clamp(rows, 1, 65534)));
        Push(node, Kind::TableCell);
        return;
    }
    default: break;
    }
    StartBlock(node, Kind::Block);
    return;
}

void BlockBuilder::End() {
    const Frame& frame = frames_.back();
    if (frame.closer) Text(frame.closer, false);
    switch (frame.kind) {
    case Kind::Inline: BoxText(); break;
    case Kind::Table: EndTable(); break;
    case Kind::TableGroup: {
        CloseParagraph();
        OpenTable& table = TableNow();
        EndRow(table);
        for (OpenTable::Cover& cover : table.cover) cover.rows = 0;
        table.group = nullptr;
        break;
    }
    case Kind::TableRow:
        CloseParagraph();
        EndRow(TableNow());
        break;
    case Kind::TableCell:
        CloseParagraph();
        SettleLast(frames_.back());
        break;   // it ends where the next begins, or its row ends
    default:
        if (frame.node->kind == Kind::Page && frame.node->name == "body") ended_ = true;
        EndBlock();
        return;
    }
    PopFrame();
}

// The innermost element ends: its parent notes the block it made.
void BlockBuilder::PopFrame() {
    const Frame& frame = frames_.back();
    opaque_ -= !frame.transparent;
    const StyleNode* const node = frame.node;
    const uint32_t begin = frame.nodes;
    frames_.pop_back();
    if (frames_.empty() || begin >= out_.nodes.size() || out_.nodes[begin].end != out_.nodes.size()) return;
    frames_.back().last = node;
    frames_.back().lastNode = begin;
}

// The last element in `frame` is known to be that now: the margin below its block is what the sheet says for one.
void BlockBuilder::SettleLast(Frame& frame) {
    if (!frame.last) return;
    const CssStyle& style = frame.last->style;
    const float below = style.margin.bottom;
    if (below == style.lastBelow || frame.last->kind == Kind::TableCell) return;
    const Node& node = out_.nodes[frame.lastNode];
    if (node.kind == Node::Kind::Paragraph) {
        ParagraphStyle own = styles_.ParagraphAt(out_.paragraphs[node.index].style);
        if (own.after != below) return;
        own.after = style.lastBelow;
        out_.paragraphs[node.index].style = styles_.Paragraph(own);
    } else if (node.kind == Node::Kind::Box) {
        out_.boxes[node.index].margin.bottom = style.lastBelow;
    } else if (node.kind == Node::Kind::Table) {
        out_.tables[node.index].after = style.lastBelow;
    }
}

void BlockBuilder::Push(const StyleNode* node, Kind kind) {
    const Frame& top = frames_.back();
    Frame frame;
    frame.node = node;
    frame.kind = kind;
    frame.block = kind == Kind::Inline ? top.block : static_cast<uint32_t>(frames_.size());
    frame.link = top.link;
    frame.list = top.list;
    frame.level = top.level;
    frame.tag = reader_.TokenAt();
    frame.nodes = static_cast<uint32_t>(out_.nodes.size());
    frame.text = out_.text.Size();
    frames_.push_back(frame);
    opaque_++;
}

void BlockBuilder::StartBlock(const StyleNode* node, Kind kind) {
    PrepareChild();
    const float left = Block().inLeft, right = Block().inRight;
    Push(node, kind);
    Frame& frame = frames_.back();
    frame.left = left;
    frame.right = right;
    frame.hard = node->hard;
    frame.soft = node->soft && !node->hard;
    frame.inLeft = left + node->listLeft;
    frame.inRight = right + node->listRight;
    if (frame.hard) {
        frame.box = AddBox(node, frame);
        frame.inLeft = node->listLeft;
        frame.inRight = node->listRight;
    }
    if (kind == Kind::Block && !frame.hard && !frame.soft) {
        frame.transparent = true;
        opaque_--;
    }
}

void BlockBuilder::EndBlock() {
    CloseParagraph();
    Frame& frame = frames_.back();
    if (frame.kind == Kind::Item && itemPending_) FlushItem();
    if (frame.kind == Kind::List) lists_.pop_back();
    SettleLast(frame);
    if (frame.box != kNone) EndBox(frame);
    PopFrame();
}

namespace {

// Two margins that meet: the larger of each sign.
float Collapse(float a, float b) { return std::max({a, b, 0.0f}) + std::min({a, b, 0.0f}); }

} // namespace

void BlockBuilder::EndBox(Frame& frame) {
    const size_t content = out_.nodes.size() - frame.box - 1;
    if (content == 0 && (frame.soft || frame.lostNote)) {
        out_.nodes.pop_back();
        out_.boxes.pop_back();
        return;
    }
    if (content == 1 && frame.soft && out_.nodes.back().kind == Node::Kind::Paragraph) {
        // Margins around a single paragraph are its own.
        const uint32_t index = out_.nodes.back().index;
        const Sides margin = out_.boxes.back().margin;
        out_.nodes.pop_back();
        out_.nodes.pop_back();
        out_.boxes.pop_back();
        AddNode(Node::Kind::Paragraph, index);
        ParagraphStyle style = styles_.ParagraphAt(out_.paragraphs[index].style);
        style.left += margin.left;
        style.right += margin.right;
        style.before = Collapse(style.before, margin.top);
        style.after = Collapse(style.after, margin.bottom);
        out_.paragraphs[index].style = styles_.Paragraph(style);
        return;
    }
    out_.nodes[frame.box].end = static_cast<uint32_t>(out_.nodes.size());
}

// Before a block in the innermost one: a cell for it in a table, a box when that has margins, which are now
// around several blocks.
void BlockBuilder::PrepareChild() {
    Frame& parent = Block();
    parent.used = true;
    if (parent.kind == Kind::Table || parent.kind == Kind::TableGroup || parent.kind == Kind::TableRow) {
        OpenTable& table = TableNow();
        if (table.table != kNone && table.cellNode == kNone) StartCell(table, table.node, 1, 1);
    } else if (parent.soft && parent.box == kNone) {
        WrapInBox(parent);
    }
}

void BlockBuilder::WrapInBox(Frame& frame) {
    const uint32_t paragraph = frame.paragraph == kNone ? kNone : out_.nodes.back().index;
    if (paragraph != kNone) out_.nodes.pop_back();
    frame.box = AddBox(frame.node, frame);
    frame.inLeft = frame.node->listLeft;
    frame.inRight = frame.node->listRight;
    if (paragraph == kNone) return;
    AddNode(Node::Kind::Paragraph, paragraph);
    out_.paragraphs[paragraph].style = ParagraphStyleOf(frame.node, frame.inLeft, frame.inRight, false);
}

uint32_t BlockBuilder::AddNode(Node::Kind kind, size_t index) {
    const uint32_t node = static_cast<uint32_t>(out_.nodes.size());
    out_.nodes.push_back({kind, static_cast<uint32_t>(index), node + 1});
    return node;
}

uint32_t BlockBuilder::AddBox(const StyleNode* node, const Frame& frame) {
    const CssStyle& style = node->style;
    Box box;
    box.margin = style.margin;
    box.margin.left += frame.left;
    box.margin.right += frame.right;
    const float width = style.autoLeft || style.autoRight ? GivenWidth(style) : 0;
    const float rest = ChapterStyles::kWidth - box.margin.left - box.margin.right - width;
    if (width > 0 && rest > 0) {
        const float share = style.autoLeft && style.autoRight ? rest / 2 : rest;
        if (style.autoLeft) box.margin.left += share;
        if (style.autoRight) box.margin.right += share;
    }
    box.padding = style.padding;
    box.borders = style.borders;
    box.fill = style.background;
    box.role = node->boxRole;
    box.alert = node->alert;
    box.keepNext = style.keepNext;
    out_.boxes.push_back(box);
    return AddNode(Node::Kind::Box, out_.boxes.size() - 1);
}

void BlockBuilder::AddRule(const StyleNode* node) {
    PrepareChild();
    Frame place;
    place.left = Block().inLeft;
    place.right = Block().inRight;
    AddBox(node, place);
    Box& box = out_.boxes.back();
    box.role = Role::Rule;
    // One drawn as a filled block of some height.
    if (!Any(box.borders) && box.fill != 0 && node->style.height.unit == Length::Unit::Points) {
        box.borders.top = {node->style.height.value, box.fill};
        box.fill = 0;
    }
}

// ---- the builder: text ------------------------------------------------------------------------------

uint16_t BlockBuilder::ParagraphStyleOf(const StyleNode* node, float left, float right, bool margins) {
    StyleNode::Made& made = node->made;
    if (made.valid && made.margins == margins && made.left == left && made.right == right) return made.style;
    const CssStyle& css = node->style;
    ParagraphStyle style;
    style.role = node->role;
    style.level = node->level;
    style.align = node->align;
    style.rule = LineRule::Css;
    style.keepNext = css.keepNext;
    style.breakBefore = css.breakBefore;
    style.preserve = node->preserve;
    style.fromRight = css.fromRight;
    style.line = css.lineHeight;
    style.left = left;
    style.right = right;
    style.first = css.indent;
    if (margins) {
        style.left += css.margin.left;
        style.right += css.margin.right;
        style.before = css.margin.top;
        style.after = css.margin.bottom;
    }
    style.mark = node->chars;
    made = {true, margins, left, right, styles_.Paragraph(style)};
    return made.style;
}

void BlockBuilder::OpenParagraph() {
    if (Block().kind == Kind::Table || Block().kind == Kind::TableGroup || Block().kind == Kind::TableRow) PrepareChild();
    Frame& block = Block();
    const Frame& top = frames_.back();
    paragraph_ = Paragraph();
    paragraph_.textBegin = static_cast<uint32_t>(out_.text.Size());
    paragraph_.runBegin = static_cast<uint32_t>(out_.runs.size());
    const bool margins = block.soft && block.box == kNone;
    paragraph_.style = ParagraphStyleOf(block.node, block.inLeft, block.inRight, margins);
    const size_t markup = !block.used && block.tag >= chunkAt_ ? block.tag : reader_.TokenAt();
    paragraph_.markup = static_cast<uint32_t>(markup - chunkAt_);
    paragraph_.list = top.list;
    paragraph_.listLevel = top.level;
    paragraph_.item = itemPending_;
    itemPending_ = false;
    block.used = true;
    open_ = true;
    atSpace_ = true;
}

void BlockBuilder::CloseParagraph() {
    if (!open_) return;
    open_ = false;
    TrimSpace();
    // A line break at the end starts no line.
    if (out_.runs.size() > paragraph_.runBegin && out_.runs.back().kind == Run::Kind::Break) {
        out_.runs.pop_back();
        out_.text.Cut(out_.text.Size() - 1);
    }
    paragraph_.textEnd = static_cast<uint32_t>(out_.text.Size());
    paragraph_.runEnd = static_cast<uint32_t>(out_.runs.size());
    Frame& block = Block();
    const bool alone = paragraph_.runEnd - paragraph_.runBegin == 1;
    if (formula_ && alone && block.node->displayMath && out_.runs.back().object != kNone) {
        out_.objects[out_.runs.back().object].display = true;
    }
    out_.paragraphs.push_back(paragraph_);
    const uint32_t node = AddNode(Node::Kind::Paragraph, out_.paragraphs.size() - 1);
    if (block.soft && block.box == kNone) block.paragraph = node;
}

// Takes back a collapsible space at the end of a line.
void BlockBuilder::TrimSpace() {
    if (!atSpace_ || out_.runs.size() <= paragraph_.runBegin) return;
    Run& run = out_.runs.back();
    if (run.kind != Run::Kind::Text || out_.text.At(run.end - 1) != ' ') return;
    out_.text.Cut(--run.end);
    if (run.begin == run.end) out_.runs.pop_back();
}

void BlockBuilder::AddRun(Run::Kind kind, size_t begin, size_t end, uint32_t object) {
    if (begin == end) return;
    const Frame& top = frames_.back();
    if (kind == Run::Kind::Text && out_.runs.size() > paragraph_.runBegin) {
        Run& last = out_.runs.back();
        if (last.kind == kind && last.style == top.node->chars && last.link == top.link) {
            last.end = static_cast<uint32_t>(end);
            return;
        }
    }
    Run run;
    run.begin = static_cast<uint32_t>(begin);
    run.end = static_cast<uint32_t>(end);
    run.style = top.node->chars;
    run.kind = kind;
    run.object = object;
    run.link = top.link;
    out_.runs.push_back(run);
}

void BlockBuilder::AddBreak() {
    if (!open_) OpenParagraph();
    TrimSpace();
    const size_t begin = out_.text.Size();
    out_.text.Append("\n");
    AddRun(Run::Kind::Break, begin, begin + 1);
    atSpace_ = true;
}

void BlockBuilder::AddObject(Object object) {
    if (!open_) OpenParagraph();
    const size_t begin = out_.text.Size();
    out_.text.Append({kObject, kObjectBytes});
    out_.objects.push_back(object);
    AddRun(Run::Kind::Object, begin, begin + kObjectBytes, static_cast<uint32_t>(out_.objects.size() - 1));
    atSpace_ = false;
    formula_ = false;
}

void BlockBuilder::Text(std::string_view text, bool references) {
    if (!frames_.back().node->preserve) {
        Collapsed(text, references);
        return;
    }
    const Frame& block = Block();
    const bool content = block.kind == Kind::Item || block.kind == Kind::TableCell ||
                         (block.kind == Kind::Block && block.node->kind != Kind::Page);
    if (open_ || content || !AllSpace(text)) Preserved(text, references);
}

// Runs of white space as one space, none at a line's start.
void BlockBuilder::Collapsed(std::string_view text, bool references) {
    size_t i = 0;
    if (!open_) {
        while (i < text.size() && IsSpace(text[i])) i++;
        if (i == text.size()) return;
        OpenParagraph();
    }
    // Every byte of the input makes three at most; 16 are written at a time.
    const size_t begin = out_.text.Size();
    char* const first = out_.text.Room((text.size() - i) * 3 + 16);
    char* p = first;
    const char* const data = text.data();
    const size_t size = text.size();
    bool space = atSpace_;
    const __m128i blank = _mm_set1_epi8(' ');
    const __m128i amp = _mm_set1_epi8('&');
    while (i < size) {
        if (i + 16 <= size) {
            // Up to the first control, reference, byte of a longer character, or space after a space.
            const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
            const unsigned spaces = static_cast<unsigned>(_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, blank)));
            const __m128i specials = _mm_or_si128(_mm_cmplt_epi8(bytes, blank), _mm_cmpeq_epi8(bytes, amp));
            const unsigned special = static_cast<unsigned>(_mm_movemask_epi8(specials));
            const unsigned stops = special | (spaces & (spaces << 1 | (space ? 1u : 0u)));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(p), bytes);
            const unsigned taken = stops == 0 ? 16 : static_cast<unsigned>(__builtin_ctz(stops));
            p += taken;
            i += taken;
            if (taken > 0) space = (spaces >> (taken - 1) & 1) != 0;
            if (stops == 0) continue;
        }
        size_t length;
        const uint32_t cp = CharacterAt(text, i, references, length);
        i += length;
        if (cp == ' ' || cp == '\n' || cp == '\t' || cp == '\r') {
            if (!space) *p++ = ' ';
            space = true;
        } else if (cp >= 0x20) {
            p = PutUtf8(p, cp);
            space = false;
        }
    }
    atSpace_ = space;
    out_.text.Take(static_cast<size_t>(p - first));
    AddRun(Run::Kind::Text, begin, out_.text.Size());
}

// An inline box of a given width around a few characters, as that of a task's "☐", ends: they are an object of that width.
void BlockBuilder::BoxText() {
    const Frame& frame = frames_.back();
    const CssStyle& style = frame.node->style;
    if (style.display != Display::InlineBlock || style.width.unit != Length::Unit::Points || !open_) return;
    const size_t begin = std::max<size_t>(frame.text, paragraph_.textBegin);
    const std::string_view text = Trimmed(out_.text.View().substr(begin));
    if (text.empty() || text.size() > 16 || out_.runs.empty()) return;
    Run& run = out_.runs.back();
    if (run.kind != Run::Kind::Text || run.begin > begin) return;
    Object object;
    object.kind = ObjectKind::Label;
    std::tie(object.textBegin, object.textEnd) = Side(text);
    object.width = style.width.value;
    object.left = std::clamp(style.margin.left, -object.width, 200.0f);
    object.right = std::clamp(style.margin.right, -object.width, 200.0f);
    paragraph_.task = paragraph_.item && (text == "\xE2\x98\x90" || text == "\xE2\x98\x91");
    out_.text.Cut(begin);
    run.end = static_cast<uint32_t>(begin);
    if (run.begin == run.end) out_.runs.pop_back();
    AddObject(object);
}

// White space as written: line ends as breaks, tabs as tabs.
void BlockBuilder::Preserved(std::string_view text, bool references) {
    if (text.empty()) return;
    if (!open_) OpenParagraph();
    atSpace_ = false;
    size_t begin = out_.text.Size();
    char* p = out_.text.Room(text.size() * 3 + 16);
    const char* const data = text.data();
    const size_t size = text.size();
    const __m128i blank = _mm_set1_epi8(' ');
    const __m128i amp = _mm_set1_epi8('&');
    // Ends the text run at p, then adds one of `kind`.
    const auto single = [&](char c, Run::Kind kind) {
        const size_t at = static_cast<size_t>(p - out_.text.View().data());
        *p++ = c;
        AddRun(Run::Kind::Text, begin, at);
        AddRun(kind, at, at + 1);
        begin = at + 1;
    };
    for (size_t i = 0; i < size && out_.runs.size() <= kMaxUnits;) {
        if (i + 16 <= size) {
            const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
            const __m128i specials = _mm_or_si128(_mm_cmplt_epi8(bytes, blank), _mm_cmpeq_epi8(bytes, amp));
            const unsigned stops = static_cast<unsigned>(_mm_movemask_epi8(specials));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(p), bytes);
            const unsigned taken = stops == 0 ? 16 : static_cast<unsigned>(__builtin_ctz(stops));
            p += taken;
            i += taken;
            if (stops == 0) continue;
        }
        size_t length;
        const uint32_t cp = CharacterAt(text, i, references, length);
        i += length;
        if (cp == '\r' && i < size && data[i] == '\n') continue;
        if (cp == '\n' || cp == '\r') single('\n', Run::Kind::Break);
        else if (cp == '\t') single('\t', Run::Kind::Tab);
        else if (cp >= 0x20) p = PutUtf8(p, cp);
    }
    const size_t end = static_cast<size_t>(p - out_.text.View().data());
    out_.text.Take(end - out_.text.Size());
    AddRun(Run::Kind::Text, begin, end);
}

// ---- the builder: lists -----------------------------------------------------------------------------

namespace {

ListLevel LevelOf(ListStyle style, uint8_t level) {
    ListLevel made;
    made.ordered = style >= ListStyle::Decimal;
    if (made.ordered) {
        made.text = {'%', static_cast<char>('1' + level), '.'};
        made.format = static_cast<uint8_t>(static_cast<int>(style) - static_cast<int>(ListStyle::Decimal));
    } else if (style != ListStyle::None) {
        made.text = style == ListStyle::Disc ? "\xE2\x80\xA2" : style == ListStyle::Circle ? "\xE2\x97\xA6" : "\xE2\x96\xAA";
    }
    return made;
}

} // namespace

void BlockBuilder::StartItem(const StyleNode* node) {
    if (lists_.empty()) {
        StartBlock(node, Kind::Block);
        return;
    }
    StartBlock(node, Kind::Item);
    Frame& frame = frames_.back();
    OpenList& list = lists_.back();
    const std::string given = DecodedValue(element_.value);
    size_t digits = 0;
    ToDouble(given, &digits);
    const bool numbered = digits > 0;
    const ListStyle style = node->style.listStyle;
    if (list.definition == kNone || numbered || list.style != style) {
        ListDefinition definition;
        ListLevel own = LevelOf(style, list.level);
        if (list.definition == kNone) {
            definition.counter = out_.counters++;
            for (size_t i = 0; i < list.level; i++) {
                const uint32_t above = lists_[i].definition;
                if (above == kNone) definition.levels.emplace_back();
                else definition.levels.push_back(out_.lists[above].levels.back());
            }
            own.start = list.start;
        } else {
            definition = out_.lists[list.definition];
            definition.restart[list.level] = numbered;
            own.start = definition.levels.back().start;
            definition.levels.pop_back();
        }
        if (numbered) own.start = ToInt(given, own.start);
        own.indent = node->style.fromRight ? 0 : node->listLeft + (frame.hard ? 0 : frame.left + node->style.margin.left);
        own.style = node->chars;
        definition.levels.push_back(std::move(own));
        list.definition = static_cast<uint32_t>(out_.lists.size());
        list.style = style;
        out_.lists.push_back(std::move(definition));
    }
    frame.list = list.definition;
    frame.level = list.level;
    itemPending_ = true;
}

// An item without text before what comes: an empty paragraph with its marker.
void BlockBuilder::FlushItem() {
    OpenParagraph();
    CloseParagraph();
}

// ---- the builder: tables ----------------------------------------------------------------------------

void BlockBuilder::StartTable(const StyleNode* node) {
    PrepareChild();
    const float left = Block().inLeft, right = Block().inRight;
    Push(node, Kind::Table);
    Frame& frame = frames_.back();
    frame.left = left;
    frame.right = right;
    // Its caption goes before it, at its place.
    frame.inLeft = left + node->style.margin.left;
    frame.inRight = right + node->style.margin.right;
    if (tables_.size() == tableDepth_) tables_.emplace_back();
    tables_[tableDepth_] = std::make_unique<OpenTable>();
    tableDepth_++;
    OpenTable& table = TableNow();
    table.node = node;
    table.frame = static_cast<uint32_t>(frames_.size() - 1);
    table.merged = 4096;
    std::fill(std::begin(table.above), std::end(table.above), kNone);
}

void BlockBuilder::ShowTable(OpenTable& open) {
    Frame& frame = frames_[open.frame];
    const CssStyle& style = open.node->style;
    Table table;
    table.automatic = true;
    table.align = style.autoLeft && style.autoRight ? Align::Center : style.autoLeft ? Align::Right : Align::Left;
    table.fromRight = style.fromRight;
    if (!style.collapse && (Any(style.borders) || Any(style.padding))) {
        open.boxNode = AddBox(open.node, frame);
    } else {
        table.indent = style.fromRight ? frame.right + style.margin.right : frame.left + style.margin.left;
        table.before = style.margin.top;
        table.after = style.margin.bottom;
    }
    frame.inLeft = frame.inRight = 0;
    open.table = static_cast<uint32_t>(out_.tables.size());
    out_.tables.push_back(std::move(table));
    open.tableNode = AddNode(Node::Kind::Table, open.table);
}

void BlockBuilder::EndTable() {
    CloseParagraph();
    OpenTable& open = TableNow();
    EndRow(open);
    if (open.table != kNone) {
        const CssStyle& style = open.node->style;
        if (style.collapse) {
            for (uint32_t column = 0; column < open.columns; column++) {
                if (open.above[column] == kNone) continue;
                Edge& bottom = out_.cells[open.above[column]].borders.bottom;
                if (style.borders.bottom.width > bottom.width) bottom = style.borders.bottom;
            }
            for (const uint32_t cell : open.rowEnds) {
                Cell& last = out_.cells[cell];
                if (last.column + last.span == open.columns && style.borders.right.width > last.borders.right.width) {
                    last.borders.right = style.borders.right;
                }
            }
        }
        out_.tables[open.table].columns.assign(open.columns, 0.0f);
        const uint32_t end = static_cast<uint32_t>(out_.nodes.size());
        out_.nodes[open.tableNode].end = end;
        if (open.boxNode != kNone) out_.nodes[open.boxNode].end = end;
    }
    tableDepth_--;
}

void BlockBuilder::StartRow(OpenTable& table, const StyleNode* node) {
    if (table.table == kNone) ShowTable(table);
    EndRow(table);
    Row row;
    row.header = table.group && table.group->kind == Kind::TableHeader;
    if (node->style.height.unit == Length::Unit::Points) row.height = node->style.height.value;
    out_.rows.push_back(row);
    table.rowNode = AddNode(Node::Kind::Row, out_.rows.size() - 1);
    table.row = node;
    table.column = 0;
    table.cellCount = 0;
    table.real = false;
}

void BlockBuilder::EndRow(OpenTable& table) {
    if (table.rowNode == kNone) return;
    EndCell(table);
    if (!table.real) {
        // No cell of its own: it would have no height.
        out_.nodes.pop_back();
        out_.rows.pop_back();
    } else {
        Covered(table, true);
        if (table.node->style.collapse) ShareEdges(table);
        out_.nodes[table.rowNode].end = static_cast<uint32_t>(out_.nodes.size());
    }
    table.rowNode = kNone;
}

uint32_t BlockBuilder::AddCell(OpenTable& table, uint32_t column, uint32_t span, uint32_t origin) {
    Cell cell;
    cell.column = column;
    cell.span = span;
    cell.merged = origin != kNone;
    const uint32_t index = static_cast<uint32_t>(out_.cells.size());
    out_.cells.push_back(cell);
    OpenTable::InRow& place = table.cells[table.cellCount++];
    place = {};
    place.cell = index;
    place.node = AddNode(Node::Kind::Cell, index);
    place.column = column;
    place.span = span;
    place.origin = origin;
    table.column = column + span;
    table.columns = std::max(table.columns, table.column);
    return index;
}

// Passes the columns that cells from the rows above cover, with a merged cell for each such cell; with
// `rest`, all to the row's end.
void BlockBuilder::Covered(OpenTable& table, bool rest) {
    while (table.column < (rest ? table.columns : kMaxColumns)) {
        const uint32_t column = table.column;
        OpenTable::Cover& cover = table.cover[column];
        if (cover.rows == 0) {
            if (!rest) return;
            table.column++;
            continue;
        }
        uint32_t end = column;
        while (end < kMaxColumns && table.cover[end].rows > 0 && table.cover[end].cell == cover.cell) {
            if (table.merged == 0) table.cover[end].rows = 0;   // too many for the cells there are: it ends here
            else table.cover[end].rows--;
            end++;
        }
        if (table.merged == 0) continue;
        table.merged--;
        AddCell(table, column, end - column, cover.cell);
        table.cells[table.cellCount - 1].right = cover.right;
        out_.cells[cover.cell].rows++;
    }
}

void BlockBuilder::StartCell(OpenTable& table, const StyleNode* node, uint32_t span, uint32_t rows) {
    if (table.rowNode == kNone) StartRow(table, table.node);
    EndCell(table);
    Covered(table, false);
    table.real = true;
    if (table.column >= kMaxColumns) {
        // One column too many: into the last cell.
        OpenTable::InRow& last = table.cells[table.cellCount - 1];
        out_.cells[last.cell].merged = false;
        last.origin = kNone;
        table.cellNode = last.node;
        return;
    }
    uint32_t end = table.column + 1;
    while (end < kMaxColumns && end < table.column + span && table.cover[end].rows == 0) end++;
    const uint32_t column = table.column;
    const uint32_t index = AddCell(table, column, end - column, kNone);
    table.merged += 4;
    table.cellNode = table.cells[table.cellCount - 1].node;

    Cell& cell = out_.cells[index];
    const CssStyle& style = node->style;
    if (node != table.node) {
        cell.borders = style.borders;
        cell.padding = style.padding;
        cell.valign = style.valign;
        cell.fill = style.background;
        if (style.minWidth.unit == Length::Unit::Points) cell.least = style.minWidth.value;
        if (style.maxWidth.unit == Length::Unit::Points) cell.most = style.maxWidth.value;
        cell.cuts = style.anywhere;
    }
    for (const StyleNode* behind : {table.row, table.group, table.node}) {
        if (cell.fill == 0 && behind) cell.fill = behind->style.background;
    }
    if (style.height.unit == Length::Unit::Points && rows == 1) {
        float& height = out_.rows[out_.nodes[table.rowNode].index].height;
        height = std::max(height, style.height.value);
    }
    table.cells[table.cellCount - 1].right = cell.borders.right;
    for (uint32_t c = column; rows > 1 && c < end; c++) table.cover[c] = {rows - 1, index, cell.borders.right};
}

void BlockBuilder::EndCell(OpenTable& table) {
    if (table.cellNode == kNone) return;
    out_.nodes[table.cellNode].end = static_cast<uint32_t>(out_.nodes.size());
    table.cellNode = kNone;
}

// border-collapse: of two edges that meet, the wider is drawn, by the cell on the right or below.
void BlockBuilder::ShareEdges(OpenTable& table) {
    const Borders& outer = table.node->style.borders;
    const auto widen = [](Edge& edge, const Edge& other) {
        if (other.width > edge.width) edge = other;
    };
    uint32_t at[kMaxColumns];   // the row's own cells by column
    std::fill(at, at + table.columns, kNone);
    for (uint32_t i = 0; i < table.cellCount; i++) {
        const OpenTable::InRow& place = table.cells[i];
        const bool own = place.origin == kNone;
        Cell& cell = out_.cells[own ? place.cell : place.origin];
        if (place.column == 0) widen(cell.borders.left, outer.left);
        if (i > 0 && table.cells[i - 1].column + table.cells[i - 1].span == place.column) {
            const OpenTable::InRow& before = table.cells[i - 1];
            widen(cell.borders.left, before.right);
            if (before.origin == kNone) out_.cells[before.cell].borders.right = {};
        }
        for (uint32_t c = place.column; own && c < place.column + place.span; c++) {
            at[c] = place.cell;
            if (table.above[c] != kNone) widen(cell.borders.top, out_.cells[table.above[c]].borders.bottom);
            else if (table.firstRow) widen(cell.borders.top, outer.top);
        }
    }
    // The cells above whose whole lower edge is now drawn.
    for (uint32_t c = 0; c < table.columns;) {
        if (table.above[c] == kNone) {
            c++;
            continue;
        }
        Cell& above = out_.cells[table.above[c]];
        const uint32_t end = above.column + above.span;
        bool all = true;
        for (; c < end; c++) all = all && at[c] != kNone;
        if (all) above.borders.bottom = {};
    }
    std::fill(table.above, table.above + table.columns, kNone);
    for (uint32_t i = 0; i < table.cellCount; i++) {
        const OpenTable::InRow& place = table.cells[i];
        if (table.cover[place.column].rows > 0) continue;   // goes on below
        const uint32_t cell = place.origin == kNone ? place.cell : place.origin;
        std::fill(table.above + place.column, table.above + place.column + place.span, cell);
    }
    if (outer.right.width > 0 && table.cellCount > 0) {
        const OpenTable::InRow& last = table.cells[table.cellCount - 1];
        table.rowEnds.push_back(last.origin == kNone ? last.cell : last.origin);
    }
    table.firstRow = false;
}

// ---- the builder: objects, links, notes -------------------------------------------------------------

std::pair<uint32_t, uint32_t> BlockBuilder::Side(std::string_view text) {
    const uint32_t begin = static_cast<uint32_t>(out_.side.size());
    out_.side += text;
    return {begin, static_cast<uint32_t>(out_.side.size())};
}

void BlockBuilder::ShowPicture(const StyleNode* node, uint32_t media, std::string_view alt, std::string_view width,
                               std::string_view height) {
    const CssStyle& style = node->style;
    Object object;
    object.kind = ObjectKind::Picture;
    object.textBegin = static_cast<uint32_t>(out_.side.size());
    // Its lines stay with their indents: a diagram's is its source.
    for (size_t at = 0; at < alt.size();) {
        const size_t end = std::min(alt.find('\n', at), alt.size());
        const std::string_view line = alt.substr(at, end - at);
        if (at > 0) {
            out_.side += '\n';
            out_.side.append(std::min(line.find_first_not_of(' '), line.size()), ' ');
        }
        out_.side += DecodedValue(line);
        at = end + 1;
    }
    object.textEnd = static_cast<uint32_t>(out_.side.size());
    object.media = media;
    bool percent = false;
    if (style.width.unit == Length::Unit::Points) object.width = style.width.value;
    else if (style.width.unit == Length::Unit::Percent) object.percent = style.width.value;
    else if (style.width.unit == Length::Unit::None) object.width = AttributeLength(width, percent) * 0.75f;
    if (percent) {
        object.percent = object.width / 0.75f;
        object.width = 0;
    }
    if (style.height.unit == Length::Unit::Points) object.height = style.height.value;
    else if (style.height.unit == Length::Unit::None) object.height = AttributeLength(height, percent) * 0.75f;
    if (percent && style.height.unit == Length::Unit::None) object.height = 0;
    if (object.width > 0 && object.height == 0 && style.ratio > 0) object.height = object.width / style.ratio;
    if (style.maxWidth.unit == Length::Unit::Points && object.width > style.maxWidth.value) {
        object.height *= style.maxWidth.value / object.width;
        object.width = style.maxWidth.value;
    }
    object.drop = -style.rise;
    if (style.valign == 1 && object.height > 0) object.drop = object.height / 2 - style.size / 4;
    if (!node->block) {
        object.left = std::clamp(style.margin.left, -object.width / 2, 200.0f);
        object.right = std::clamp(style.margin.right, -object.width / 2, 200.0f);
        if (open_ && out_.runs.size() > paragraph_.runBegin) object.left += std::min(Block().node->style.gap, 200.0f);
    }
    AddObject(object);
    formula_ = node->formula;
}

// RayoMD's own: its TeX, typeset here as the picture was, without one to decode and sharp at any size.
void BlockBuilder::AddFormula(std::string_view written) {
    Object object;
    object.kind = ObjectKind::Formula;
    std::string tex;
    for (size_t at = 0; at <= written.size();) {
        const size_t end = std::min(written.find('\n', at), written.size());
        if (at > 0) tex += '\n';
        tex += DecodedValue(written.substr(at, end - at));
        at = end + 1;
    }
    std::tie(object.textBegin, object.textEnd) = Side(tex);
    AddObject(object);
    formula_ = true;
    reader_.Skip();
}

void BlockBuilder::AddPicture(const StyleNode* node) {
    uint32_t media = kNone;
    const std::string target = LinkTarget(chapter_->part, element_.src);
    if (node->formula && !element_.alt.empty() && IsFormulaFile(target)) {
        AddFormula(element_.alt);
        return;
    }
    if (target.size() > 1 && target[0] == '#') media = media_.Part(target.substr(1, target.find('#', 1) - 1));
    ShowPicture(node, media, element_.alt, element_.width, element_.height);
    reader_.Skip();
}

// An <svg>: a picture of its own, or the raster picture it only frames, as covers are written.
void BlockBuilder::AddSvg(const StyleNode* node) {
    if (node->formula && !element_.label.empty()) {
        AddFormula(element_.label);
        return;
    }
    const size_t begin = reader_.TokenAt();
    const size_t depth = reader_.Depth();
    const std::string_view width = element_.width, height = element_.height;
    std::string_view picture;
    bool drawn = false;
    while (reader_.Depth() >= depth) {
        const XmlReader::Token token = reader_.Next();
        if (token == XmlReader::Token::Error || token == XmlReader::Token::Done) return;
        if (token != XmlReader::Token::Start) continue;
        const std::string_view name = reader_.LocalName();
        if (name == "image" && !picture.data()) {
            for (const XmlReader::Pair& pair : reader_.Attributes()) {
                const size_t colon = pair.name.rfind(':');   // npos + 1 is 0
                if (pair.name.substr(colon + 1) == "href") picture = pair.value;
            }
        } else if (!HasToken("g a title desc metadata defs", name)) {
            drawn = true;
        }
    }
    uint32_t media = kNone;
    const std::string target = picture.data() && !drawn ? LinkTarget(chapter_->part, picture) : std::string();
    if (target.size() > 1 && target[0] == '#') media = media_.Part(target.substr(1, target.find('#', 1) - 1));
    else media = media_.Inline(xhtml_.substr(begin, reader_.At() - begin));
    ShowPicture(node, media, {}, width, height);
}

void BlockBuilder::AddMath(const StyleNode*) {
    const size_t begin = reader_.TokenAt();
    const bool display = element_.display == "block";
    if (!reader_.Skip()) return;
    const std::string_view markup = xhtml_.substr(begin, reader_.At() - begin);
    const std::string tex = MathmlToTex(markup);
    if (!tex.empty()) {
        Object object;
        object.kind = ObjectKind::Formula;
        object.display = display;
        std::tie(object.textBegin, object.textEnd) = Side(tex);
        AddObject(object);
        return;
    }
    XmlReader reader(markup);
    for (;;) {
        const XmlReader::Token token = reader.Next();
        if (token == XmlReader::Token::Done || token == XmlReader::Token::Error) return;
        if (token == XmlReader::Token::Start && HasToken("annotation annotation-xml", reader.LocalName())) reader.Skip();
        if (token == XmlReader::Token::Text) Collapsed(reader.Text(), !reader.Cdata());
    }
}

// The start of the chapter for an empty `id`.
void BlockBuilder::AddAnchor(std::string_view id) {
    Anchor anchor;
    std::tie(anchor.begin, anchor.end) = Side(chapter_->part);
    if (!id.empty()) {
        out_.side += '#';
        anchor.end = Side(DecodedValue(id)).second;
    }
    anchor.paragraph = static_cast<uint32_t>(out_.paragraphs.size());
    out_.anchors.push_back(anchor);
}

uint32_t BlockBuilder::AddLink(std::string_view href) {
    const std::string target = LinkTarget(chapter_->part, href);
    if (target.empty()) return kNone;
    if (!out_.links.empty()) {
        const Link& last = out_.links.back();
        if (std::string_view(out_.side).substr(last.begin, last.end - last.begin) == target) {
            return static_cast<uint32_t>(out_.links.size() - 1);
        }
    }
    Link link;
    std::tie(link.begin, link.end) = Side(target);
    out_.links.push_back(link);
    return static_cast<uint32_t>(out_.links.size() - 1);
}

// Whether the element just started is a note some reference names, which is read later, from its place.
bool BlockBuilder::TakeNote(uint64_t after) {
    if (inNote_ && reader_.TokenAt() == noteAt_) return false;
    Notes::Note* note = notes_->Find(chapter_->part + '#' + DecodedValue(element_.id));
    if (!note || note->chapter) return false;
    notes_->taken.push_back(note);
    note->chapter = chapter_;
    note->at = reader_.TokenAt();
    const StyleNode* parent = frames_.back().node;
    note->parent = sheets_->Kept(parent) ? parent : sheets_->Root();
    note->after = after;
    for (Frame& frame : frames_) frame.lostNote = true;
    return true;
}

bool BlockBuilder::TakeReference() {
    if (!IsReference(element_)) return false;
    const std::string target = LinkTarget(chapter_->part, element_.href);
    Notes::Note* note = target.size() > 1 && target[0] == '#' ? notes_->Find(target.substr(1)) : nullptr;
    if (!note) return false;
    if (!numbers_) return true;
    notes_->Number(*note);
    Object object;
    object.kind = ObjectKind::NoteMark;
    object.id = note->id;
    AddObject(object);
    return true;
}

// Whether the link just started leads from a note back to its reference.
bool BlockBuilder::IsWayBack() {
    if (!inNote_) return false;
    if (!HasToken(element_.role, "doc-backlink") && !HasToken(element_.type, "backlink")) {
        const std::string target = LinkTarget(chapter_->part, element_.href);
        if (target.size() < 2 || target[0] != '#' || notes_->references.count(target.substr(1)) == 0) return false;
    }
    if (out_.paragraphs.empty() && (!open_ || out_.text.Size() == paragraph_.textBegin)) wayBack_ = true;
    return true;
}

// Takes the note's number, "1", "[1]" or "1.", off the start of its text, and what was left of it after the
// link back.
void BlockBuilder::StripNumber(const std::string& label) {
    if (out_.paragraphs.empty()) return;
    Paragraph& paragraph = out_.paragraphs[0];
    const std::string_view text = out_.text.View().substr(paragraph.textBegin, paragraph.textEnd - paragraph.textBegin);
    const auto skip = [&](size_t at, std::string_view set) {
        while (at < text.size() && set.find(text[at]) != std::string_view::npos) at++;
        return at;
    };
    std::string_view number = label;
    while (!number.empty() && (number.front() == '[' || number.front() == '(')) number.remove_prefix(1);
    while (!number.empty() && (number.back() == ']' || number.back() == ')')) number.remove_suffix(1);
    size_t taken = 0;
    const size_t begin = skip(0, " [(");
    if (!number.empty() && text.substr(begin, number.size()) == number) {
        const size_t end = begin + number.size();
        // "1" of "1984" is no number.
        if (end == text.size() || skip(end, " ]).:") > end) taken = skip(end, " ]).:");
    }
    if (taken == 0 && wayBack_) taken = skip(0, " ]).:");
    if (taken == 0) return;
    paragraph.textBegin += static_cast<uint32_t>(taken);
    while (paragraph.runBegin < paragraph.runEnd && out_.runs[paragraph.runBegin].end <= paragraph.textBegin) {
        paragraph.runBegin++;
    }
    if (paragraph.runBegin < paragraph.runEnd) {
        Run& run = out_.runs[paragraph.runBegin];
        run.begin = std::max(run.begin, paragraph.textBegin);
    }
}

std::shared_ptr<const Chunk> BlockBuilder::ReadNote(const Notes::Note& note, const std::atomic<bool>* cancel) {
    chapter_ = note.chapter;
    sheets_ = chapter_->styles.get();
    xhtml_ = *chapter_->bytes;
    cancel_ = cancel;
    old_ = nullptr;
    tail_ = 0;
    Open(note.at, note.parent, note.after);
    opaque_ = 1;   // one chunk
    inNote_ = true;
    noteAt_ = note.at;
    const size_t outside = frames_.size();
    const bool whole = ReadTokens();
    while (frames_.size() > outside) End();
    CloseParagraph();
    inNote_ = false;
    if (!whole) return nullptr;
    StripNumber(note.label);
    return Finish(reader_.At());
}

} // namespace rgui::doc::epub
