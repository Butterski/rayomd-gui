// SPDX-License-Identifier: Apache-2.0
#include "doc/docx_styles.h"

#include <algorithm>
#include <cstring>

namespace rgui::doc {
namespace {

constexpr size_t kMaxStyles = 20000;
constexpr uint32_t kMaxLists = 65536;
constexpr int kMaxBasedOn = 32;

float Points(std::string_view twips) { return static_cast<float>(ToInt(twips)) / 20.0f; }

bool EqualsLower(std::string_view a, std::string_view lower) {
    if (a.size() != lower.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        const char c = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] + 32) : a[i];
        if (c != lower[i]) return false;
    }
    return true;
}

// "RRGGBB"; 0 for "auto" and anything else.
Color Hex(std::string_view text) {
    if (text.size() != 6) return 0;
    uint32_t value = 0;
    for (const char c : text) {
        uint32_t digit;
        if (c >= '0' && c <= '9') digit = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') digit = static_cast<uint32_t>(c - 'A' + 10);
        else return 0;
        value = value << 4 | digit;
    }
    return 0xFF000000u | value;
}

Color Highlight(std::string_view name) {
    static constexpr struct {
        const char* name;
        Color color;
    } kColors[] = {{"yellow", 0xFFFFFF00u},      {"green", 0xFF00FF00u},     {"cyan", 0xFF00FFFFu},      {"magenta", 0xFFFF00FFu},
                   {"blue", 0xFF0000FFu},        {"red", 0xFFFF0000u},       {"darkBlue", 0xFF00008Bu},  {"darkCyan", 0xFF008B8Bu},
                   {"darkGreen", 0xFF006400u},   {"darkMagenta", 0xFF800080u}, {"darkRed", 0xFF8B0000u}, {"darkYellow", 0xFF808000u},
                   {"darkGray", 0xFFA9A9A9u},    {"lightGray", 0xFFD3D3D3u}, {"black", 0xFF000000u},     {"white", 0xFFFFFFFFu}};
    for (const auto& entry : kColors) {
        if (name == entry.name) return entry.color;
    }
    return 0;
}

// What a w:shd fills with: its fill, mixed with its colour by a pattern of percents.
Color Shading(const XmlReader& xml) {
    const Color fill = Hex(xml.Attribute("w:fill"));
    const std::string_view pattern = xml.Attribute("w:val");
    if (pattern.substr(0, 3) != "pct") return pattern == "solid" && Hex(xml.Attribute("w:color")) ? Hex(xml.Attribute("w:color")) : fill;
    const uint32_t share = static_cast<uint32_t>(std::clamp(ToInt(pattern.substr(3)), 0, 100));
    const Color over = Hex(xml.Attribute("w:color")) ? Hex(xml.Attribute("w:color")) : kBlack;
    const Color under = fill ? fill : 0xFFFFFFFFu;
    Color mixed = 0xFF000000u;
    for (int shift = 0; shift < 24; shift += 8) {
        mixed |= (((over >> shift & 0xFF) * share + (under >> shift & 0xFF) * (100 - share)) / 100) << shift;
    }
    return mixed;
}

Role RoleOf(std::string_view name, uint8_t& level) {
    static constexpr struct {
        const char* name;
        Role role;
    } kRoles[] = {{"title", Role::Title},           {"quote", Role::Quote},           {"intense quote", Role::Quote},
                  {"quote text", Role::Quote},      {"block text", Role::Quote},      {"source code", Role::Code},
                  {"html preformatted", Role::Code}, {"code", Role::Code},            {"preformatted text", Role::Code},
                  {"macro text", Role::Code},       {"plain text", Role::Code},       {"math source", Role::MathSource},
                  {"figure", Role::Figure},         {"horizontal rule", Role::Rule},  {"footnote text", Role::Note},
                  {"endnote text", Role::Note},     {"table text", Role::Cell},       {"table heading", Role::Cell}};
    const auto starts = [name](std::string_view word) { return name.size() > word.size() && EqualsLower(name.substr(0, word.size()), word); };
    if (starts("heading ") && name[8] >= '1' && name[8] <= '9') {
        level = static_cast<uint8_t>(std::min(name[8] - '0', 6));
        return Role::Heading;
    }
    if (starts("toc ")) return Role::Contents;
    for (const auto& entry : kRoles) {
        if (EqualsLower(name, entry.name)) return entry.role;
    }
    return Role::Body;
}

bool CodeCharacterStyle(std::string_view name) {
    for (const char* code : {"verbatim char", "html code", "code", "source text", "inline code", "html typewriter", "html sample"}) {
        if (EqualsLower(name, code)) return true;
    }
    return false;
}

// Bullets in the symbol fonts, whose characters lie in a private area, as the characters they show.
std::string Bullet(std::string_view text, std::string_view font) {
    static constexpr struct {
        uint8_t code;
        const char* symbol;
        const char* wingdings;
    } kSymbols[] = {{0xB7, "\xE2\x80\xA2", "\xE2\x80\xA2"}, {0xA7, "\xE2\x99\xA3", "\xE2\x96\xAA"}, {0xD8, "\xC2\xAC", "\xE2\x9E\xA2"},
                    {0xFC, "\xE2\x80\xA2", "\xE2\x9C\x93"}, {0x76, "\xCF\x96", "\xE2\x9D\x96"},     {0x6E, "\xCE\xBD", "\xE2\x96\xA0"},
                    {0x71, "\xCE\xB8", "\xE2\x9D\x91"},     {0x6C, "\xCE\xBB", "\xE2\x97\x8F"},     {0xE0, "\xE2\x97\x8A", "\xE2\x86\x92"},
                    {0xF0, "\xE2\x80\xA2", "\xE2\x87\xA8"}, {0xA8, "\xE2\x99\xA6", "\xE2\x97\xBB"}, {0x2D, "\xE2\x88\x92", "-"}};
    // U+F000 to U+F0FF: EF 80 80 to EF 83 BF.
    if (text.size() != 3 || static_cast<uint8_t>(text[0]) != 0xEF || static_cast<uint8_t>(text[1]) < 0x80 ||
        static_cast<uint8_t>(text[1]) > 0x83) {
        return std::string(text);
    }
    const uint8_t code = static_cast<uint8_t>((static_cast<uint8_t>(text[1]) & 3) << 6 | (static_cast<uint8_t>(text[2]) & 0x3F));
    const bool wingdings = EqualsLower(font.substr(0, 9), "wingdings");
    for (const auto& entry : kSymbols) {
        if (entry.code == code) return wingdings ? entry.wingdings : entry.symbol;
    }
    return "\xE2\x80\xA2";
}

template <class T>
uint64_t Mix(uint64_t hash, T value) {
    static_assert(sizeof(T) <= 8, "a scalar");
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(T));
    hash = (hash ^ bits) * 0x9E3779B97F4A7C15ull;
    return hash ^ hash >> 29;
}

} // namespace

// ---- merging ----------------------------------------------------------------------------------------

void RunProps::Merge(const RunProps& o) {
    if (o.has & kFamily) family = o.family;
    if (o.has & kSize) size = o.size;
    if (o.has & kBold) bold = o.bold;
    if (o.has & kItalic) italic = o.italic;
    if (o.has & kUnderline) underline = o.underline;
    if (o.has & kStrike) strike = o.strike;
    if (o.has & kColor) color = o.color;
    if (o.has & kFill) fill = o.fill;
    if (o.has & kScript) script = o.script;
    if (o.has & kPosition) position = o.position;
    if (o.has & kCaps) caps = o.caps;
    if (o.has & kHidden) hidden = o.hidden;
    if (o.has & kCode) code = o.code;
    has |= o.has;
}

void ParagraphProps::Merge(const ParagraphProps& o) {
    if (o.has & kAlign) align = o.align;
    if (o.has & kLeft) left = o.left;
    if (o.has & kRight) right = o.right;
    if (o.has & kFirst) first = o.first;
    if (o.has & kBefore) before = o.before;
    if (o.has & kAfter) after = o.after;
    if (o.has & kLine) {
        line = o.line;
        rule = o.rule;
    }
    if (o.has & kKeepNext) keepNext = o.keepNext;
    if (o.has & kKeepLines) keepLines = o.keepLines;
    if (o.has & kWidow) widow = o.widow;
    if (o.has & kBreakBefore) breakBefore = o.breakBefore;
    if (o.has & kContextual) contextual = o.contextual;
    if (o.has & kBorders) {
        borders = o.borders;
        space = o.space;
    }
    if (o.has & kFill) fill = o.fill;
    if (o.has & kOutline) outline = o.outline;
    if (o.has & kList) list = o.list;
    if (o.has & kLevel) level = o.level;
    foot = foot || o.foot;
    for (const float at : o.cleared) {
        tabs.erase(std::remove_if(tabs.begin(), tabs.end(), [at](const TabStop& stop) { return stop.at == at; }), tabs.end());
    }
    for (const TabStop& stop : o.tabs) {
        const auto place = std::lower_bound(tabs.begin(), tabs.end(), stop, [](const TabStop& a, const TabStop& b) { return a.at < b.at; });
        if (place != tabs.end() && place->at == stop.at) *place = stop;
        else tabs.insert(place, stop);
    }
    if (o.section != std::string_view::npos) section = o.section;
    has |= o.has;
}

void CellProps::Merge(const CellProps& o) {
    if (o.has & kFill) fill = o.fill;
    if (o.has & kAlign) valign = o.valign;
    has |= o.has;
    for (Edge CellProps::*edge : {&CellProps::top, &CellProps::left, &CellProps::bottom, &CellProps::right, &CellProps::insideH,
                                  &CellProps::insideV}) {
        if ((o.*edge).width >= 0) this->*edge = o.*edge;
    }
    for (float Sides::*side : {&Sides::top, &Sides::left, &Sides::bottom, &Sides::right}) {
        if (o.margin.*side >= 0) margin.*side = o.margin.*side;
    }
}

// ---- reading properties -----------------------------------------------------------------------------

bool DocxStyles::On(const XmlReader& xml) {
    const std::string_view value = xml.Attribute("w:val");
    return value.data() == nullptr || !(value == "0" || value == "false" || value == "off" || value == "none");
}

Edge DocxStyles::ReadEdge(const XmlReader& xml) {
    const std::string_view kind = xml.Attribute("w:val");
    if (kind.data() == nullptr || kind == "nil" || kind == "none") return {0, 0};
    const Color color = Hex(xml.Attribute("w:color"));
    float width = static_cast<float>(std::clamp(ToInt(xml.Attribute("w:sz"), 4), 2, 96)) / 8.0f;
    if (kind == "double") width *= 3;
    return {width, color ? color : kBlack};
}

void DocxStyles::ReadRun(XmlReader& xml, RunProps& props) {
    ForEachChild(xml, [&] {
        const std::string_view name = xml.Name();
        const auto flag = [&](uint32_t bit, bool& value) {
            value = On(xml);
            props.has |= bit;
        };
        if (name == "w:rStyle") {
            if (const NamedStyle* const style = Character(xml.Attribute("w:val"))) props.Merge(style->run);
        } else if (name == "w:rFonts") {
            const std::string_view theme = xml.Attribute("w:asciiTheme").data() ? xml.Attribute("w:asciiTheme") : xml.Attribute("w:hAnsiTheme");
            std::string_view family = xml.Attribute("w:ascii").data() ? xml.Attribute("w:ascii") : xml.Attribute("w:hAnsi");
            if (theme.substr(0, 5) == "major" && !majorFont_.empty()) family = majorFont_;
            else if (theme.substr(0, 5) == "minor" && !minorFont_.empty()) family = minorFont_;
            if (!family.empty()) {
                props.family = Family(Decoded(family));
                props.has |= RunProps::kFamily;
            }
        } else if (name == "w:b") {
            flag(RunProps::kBold, props.bold);
        } else if (name == "w:i") {
            flag(RunProps::kItalic, props.italic);
        } else if (name == "w:u") {
            flag(RunProps::kUnderline, props.underline);
        } else if (name == "w:strike" || name == "w:dstrike") {
            flag(RunProps::kStrike, props.strike);
        } else if (name == "w:caps") {
            flag(RunProps::kCaps, props.caps);
        } else if (name == "w:vanish") {
            flag(RunProps::kHidden, props.hidden);
        } else if (name == "w:color") {
            const Color color = Hex(xml.Attribute("w:val"));
            props.color = color ? color : kBlack;
            props.has |= RunProps::kColor;
        } else if (name == "w:sz") {
            const int size = ToInt(xml.Attribute("w:val"));
            if (size > 0) {
                props.size = static_cast<float>(std::min(size, 3276)) / 2.0f;
                props.has |= RunProps::kSize;
            }
        } else if (name == "w:highlight") {
            props.fill = Highlight(xml.Attribute("w:val"));
            props.has |= RunProps::kFill;
        } else if (name == "w:shd") {
            props.fill = Shading(xml);
            props.has |= RunProps::kFill;
        } else if (name == "w:vertAlign") {
            const std::string_view value = xml.Attribute("w:val");
            props.script = value == "superscript" ? 1 : value == "subscript" ? -1 : 0;
            props.has |= RunProps::kScript;
        } else if (name == "w:position") {
            const int raised = ToInt(xml.Attribute("w:val"));
            props.position = raised > 0 ? 1 : raised < 0 ? -1 : 0;
            props.has |= RunProps::kPosition;
        }
    });
}

void DocxStyles::ReadParagraph(XmlReader& xml, ParagraphProps& props, std::string_view* style, RunProps* mark) {
    ForEachChild(xml, [&] {
        const std::string_view name = xml.Name();
        const auto flag = [&](uint32_t bit, bool& value) {
            value = On(xml);
            props.has |= bit;
        };
        if (name == "w:pStyle") {
            if (style) *style = xml.Attribute("w:val");
        } else if (name == "w:numPr") {
            ForEachChild(xml, [&] {
                if (xml.Name() == "w:numId") {
                    props.list = static_cast<uint32_t>(std::clamp(ToInt(xml.Attribute("w:val")), 0, static_cast<int>(kMaxLists) - 1));
                    props.has |= ParagraphProps::kList;
                } else if (xml.Name() == "w:ilvl") {
                    props.level = static_cast<uint8_t>(std::clamp(ToInt(xml.Attribute("w:val")), 0, 8));
                    props.has |= ParagraphProps::kLevel;
                }
            });
        } else if (name == "w:spacing") {
            const std::string_view before = xml.Attribute("w:before"), after = xml.Attribute("w:after"), line = xml.Attribute("w:line");
            if (before.data()) {
                props.before = std::clamp(Points(before), 0.0f, 1584.0f);
                props.has |= ParagraphProps::kBefore;
            }
            if (after.data()) {
                props.after = std::clamp(Points(after), 0.0f, 1584.0f);
                props.has |= ParagraphProps::kAfter;
            }
            if (xml.Attribute("w:beforeAutospacing") == "1") {
                props.before = 14;
                props.has |= ParagraphProps::kBefore;
            }
            if (xml.Attribute("w:afterAutospacing") == "1") {
                props.after = 14;
                props.has |= ParagraphProps::kAfter;
            }
            if (line.data() && ToInt(line) > 0) {
                const std::string_view rule = xml.Attribute("w:lineRule");
                props.rule = rule == "exact" ? LineRule::Exact : rule == "atLeast" ? LineRule::AtLeast : LineRule::Multiple;
                props.line = std::min(static_cast<float>(ToInt(line)), 31680.0f) / (props.rule == LineRule::Multiple ? 240.0f : 20.0f);
                props.has |= ParagraphProps::kLine;
            }
        } else if (name == "w:ind") {
            const std::string_view left = xml.Attribute("w:left").data() ? xml.Attribute("w:left") : xml.Attribute("w:start");
            const std::string_view right = xml.Attribute("w:right").data() ? xml.Attribute("w:right") : xml.Attribute("w:end");
            if (left.data()) {
                props.left = std::clamp(Points(left), -1584.0f, 1584.0f);
                props.has |= ParagraphProps::kLeft;
            }
            if (right.data()) {
                props.right = std::clamp(Points(right), -1584.0f, 1584.0f);
                props.has |= ParagraphProps::kRight;
            }
            if (xml.HasAttribute("w:hanging")) {
                props.first = -std::clamp(Points(xml.Attribute("w:hanging")), 0.0f, 1584.0f);
                props.has |= ParagraphProps::kFirst;
            } else if (xml.HasAttribute("w:firstLine")) {
                props.first = std::clamp(Points(xml.Attribute("w:firstLine")), 0.0f, 1584.0f);
                props.has |= ParagraphProps::kFirst;
            }
        } else if (name == "w:jc") {
            const std::string_view value = xml.Attribute("w:val");
            props.align = value == "center" ? Align::Center
                          : value == "right" || value == "end" ? Align::Right
                          : value == "both" || value == "distribute" ? Align::Justify : Align::Left;
            props.has |= ParagraphProps::kAlign;
        } else if (name == "w:keepNext") {
            flag(ParagraphProps::kKeepNext, props.keepNext);
        } else if (name == "w:keepLines") {
            flag(ParagraphProps::kKeepLines, props.keepLines);
        } else if (name == "w:widowControl") {
            flag(ParagraphProps::kWidow, props.widow);
        } else if (name == "w:pageBreakBefore") {
            flag(ParagraphProps::kBreakBefore, props.breakBefore);
        } else if (name == "w:contextualSpacing") {
            flag(ParagraphProps::kContextual, props.contextual);
        } else if (name == "w:outlineLvl") {
            props.outline = std::clamp(ToInt(xml.Attribute("w:val"), 9), 0, 9);
            props.has |= ParagraphProps::kOutline;
        } else if (name == "w:shd") {
            props.fill = Shading(xml);
            props.has |= ParagraphProps::kFill;
        } else if (name == "w:pBdr") {
            props.borders = {};
            props.space = {};
            props.has |= ParagraphProps::kBorders;
            ForEachChild(xml, [&] {
                const std::string_view side = xml.LocalName();
                const Edge edge = ReadEdge(xml);
                const float space = edge.width > 0 ? static_cast<float>(std::clamp(ToInt(xml.Attribute("w:space")), 0, 31)) : 0;
                if (side == "top") {
                    props.borders.top = edge;
                    props.space.top = space;
                } else if (side == "left" || side == "start") {
                    props.borders.left = edge;
                    props.space.left = space;
                } else if (side == "bottom") {
                    props.borders.bottom = edge;
                    props.space.bottom = space;
                } else if (side == "right" || side == "end") {
                    props.borders.right = edge;
                    props.space.right = space;
                }
            });
        } else if (name == "w:tabs") {
            ForEachChild(xml, [&] {
                if (props.tabs.size() + props.cleared.size() >= 256) return;
                const float at = Points(xml.Attribute("w:pos"));
                const std::string_view kind = xml.Attribute("w:val");
                if (kind == "clear") props.cleared.push_back(at);
                else if (kind != "bar") {
                    props.tabs.push_back({at, kind == "center" ? TabKind::Center : kind == "right" || kind == "end" ? TabKind::Right : TabKind::Left});
                }
            });
            std::sort(props.tabs.begin(), props.tabs.end(), [](const TabStop& a, const TabStop& b) { return a.at < b.at; });
        } else if (name == "w:framePr") {
            props.foot = xml.Attribute("w:yAlign") == "bottom" && xml.Attribute("w:vAnchor") == "margin";
        } else if (name == "w:rPr") {
            if (mark) ReadRun(xml, *mark);
        } else if (name == "w:sectPr") {
            props.section = xml.TokenAt();
        }
    });
}

void DocxStyles::ReadCell(XmlReader& xml, CellProps& props) {
    const auto margins = [&] {
        ForEachChild(xml, [&] {
            const std::string_view side = xml.LocalName();
            if (xml.Attribute("w:type") == "pct" || xml.Attribute("w:type") == "auto") return;
            const float width = std::clamp(Points(xml.Attribute("w:w")), 0.0f, 1584.0f);
            if (side == "top") props.margin.top = width;
            else if (side == "left" || side == "start") props.margin.left = width;
            else if (side == "bottom") props.margin.bottom = width;
            else if (side == "right" || side == "end") props.margin.right = width;
        });
    };
    ForEachChild(xml, [&] {
        const std::string_view name = xml.Name();
        if (name == "w:shd") {
            props.fill = Shading(xml);
            props.has |= CellProps::kFill;
        } else if (name == "w:vAlign") {
            const std::string_view value = xml.Attribute("w:val");
            props.valign = value == "center" ? 1 : value == "bottom" ? 2 : 0;
            props.has |= CellProps::kAlign;
        } else if (name == "w:tcBorders" || name == "w:tblBorders") {
            ForEachChild(xml, [&] {
                const std::string_view side = xml.LocalName();
                const Edge edge = ReadEdge(xml);
                if (side == "top") props.top = edge;
                else if (side == "left" || side == "start") props.left = edge;
                else if (side == "bottom") props.bottom = edge;
                else if (side == "right" || side == "end") props.right = edge;
                else if (side == "insideH") props.insideH = edge;
                else if (side == "insideV") props.insideV = edge;
            });
        } else if (name == "w:tcMar" || name == "w:tblCellMar") {
            margins();
        }
    });
}

// ---- the parts --------------------------------------------------------------------------------------

void DocxStyles::Read(std::string_view styles, std::string_view theme, std::string_view settings) {
    named_.clear();
    byId_.clear();
    defaultStyle_ = nullptr;
    defaultRun_ = RunProps();
    defaultParagraph_ = ParagraphProps();
    majorFont_.clear();
    minorFont_.clear();
    compatibility_ = 12;
    addsSpace_ = false;

    for (XmlReader xml(theme);;) {
        const XmlReader::Token token = xml.Next();
        if (token == XmlReader::Token::Done || token == XmlReader::Token::Error) break;
        if (token != XmlReader::Token::Start) continue;
        std::string* const font = xml.Name() == "a:majorFont" ? &majorFont_ : xml.Name() == "a:minorFont" ? &minorFont_ : nullptr;
        if (!font) continue;
        ForEachChild(xml, [&] {
            if (xml.Name() == "a:latin") *font = Decoded(xml.Attribute("typeface"));
        });
    }

    Table().defaultTab = 36;
    for (XmlReader xml(settings);;) {
        const XmlReader::Token token = xml.Next();
        if (token == XmlReader::Token::Done || token == XmlReader::Token::Error) break;
        if (token != XmlReader::Token::Start) continue;
        if (xml.Name() == "w:defaultTabStop") {
            const float at = Points(xml.Attribute("w:val"));
            if (at >= 1 && at <= 1584) Table().defaultTab = at;
        } else if (xml.Name() == "w:compatSetting" && xml.Attribute("w:name") == "compatibilityMode") {
            compatibility_ = ToInt(xml.Attribute("w:val"), 12);
        } else if (xml.Name() == "w:doNotUseHTMLParagraphAutoSpacing") {
            addsSpace_ = On(xml);
        }
    }

    // The defaults of a document without any: Word's.
    defaultRun_.family = Family("Times New Roman");
    XmlReader xml(styles);
    if (!xml.ToStart()) return;
    ForEachChild(xml, [&] {
        if (xml.Name() == "w:docDefaults") {
            ForEachChild(xml, [&] {
                const bool run = xml.Name() == "w:rPrDefault";
                ForEachChild(xml, [&] {
                    if (run && xml.Name() == "w:rPr") ReadRun(xml, defaultRun_);
                    else if (!run && xml.Name() == "w:pPr") ReadParagraph(xml, defaultParagraph_, nullptr, nullptr);
                });
            });
            return;
        }
        if (xml.Name() != "w:style" || named_.size() >= kMaxStyles) return;
        std::unique_ptr<NamedStyle> style(new NamedStyle);
        style->id = Decoded(xml.Attribute("w:styleId"));
        const std::string_view type = xml.Attribute("w:type");
        style->table = type == "table";
        const bool isDefault = type == "paragraph" && xml.Attribute("w:default") == "1";
        std::string name;
        ForEachChild(xml, [&] {
            const std::string_view child = xml.Name();
            if (child == "w:name") {
                name = Decoded(xml.Attribute("w:val"));
            } else if (child == "w:basedOn") {
                style->basedOn = Decoded(xml.Attribute("w:val"));
            } else if (child == "w:rPr") {
                ReadRun(xml, style->run);
            } else if (child == "w:pPr") {
                ReadParagraph(xml, style->paragraph, nullptr, nullptr);
            } else if (child == "w:tblPr") {
                XmlReader properties = xml;   // read twice: ReadCell takes the borders, margins and fill
                ReadCell(properties, style->cell);
                ForEachChild(xml, [&] {
                    if (xml.Name() == "w:tblInd") style->indent = Points(xml.Attribute("w:w"));
                });
            } else if (child == "w:tcPr") {
                ReadCell(xml, style->cell);
            } else if (child == "w:tblStylePr") {
                static constexpr const char* kParts[NamedStyle::Parts] = {"firstRow", "lastRow", "firstCol", "lastCol",
                                                                          "band1Horz", "band2Horz", "band1Vert", "band2Vert"};
                const std::string_view part = xml.Attribute("w:type");
                size_t index = 0;
                while (index < NamedStyle::Parts && part != kParts[index]) index++;
                if (index == NamedStyle::Parts) return;
                if (style->parts.empty()) style->parts.resize(NamedStyle::Parts);
                NamedStyle::Conditional& conditional = style->parts[index];
                conditional.given = true;
                ForEachChild(xml, [&] {
                    if (xml.Name() == "w:rPr") ReadRun(xml, conditional.run);
                    else if (xml.Name() == "w:pPr") ReadParagraph(xml, conditional.paragraph, nullptr, nullptr);
                    else if (xml.Name() == "w:tcPr") ReadCell(xml, conditional.cell);
                });
            }
        });
        style->role = RoleOf(name, style->level);
        if (type == "character" && CodeCharacterStyle(name)) {
            style->run.code = true;
            style->run.has |= RunProps::kCode;
        }
        const uint32_t index = static_cast<uint32_t>(named_.size());
        if (!byId_.emplace(style->id, index).second) return;
        named_.push_back(std::move(style));
        if (isDefault) defaultStyle_ = named_.back().get();
    });
}

void DocxStyles::Resolve(NamedStyle& style, int depth) {
    if (style.resolved) return;
    style.resolved = true;   // before its base: a circle of styles ends here
    const auto found = byId_.find(style.basedOn);
    if (style.basedOn.empty() || found == byId_.end() || depth >= kMaxBasedOn) return;
    NamedStyle& base = *named_[found->second];
    Resolve(base, depth + 1);
    RunProps run = base.run;
    run.Merge(style.run);
    style.run = run;
    ParagraphProps paragraph = base.paragraph;
    paragraph.Merge(style.paragraph);
    style.paragraph = std::move(paragraph);
    CellProps cell = base.cell;
    cell.Merge(style.cell);
    style.cell = cell;
    if (style.role == Role::Body) {
        style.role = base.role;
        style.level = base.level;
    }
    if (style.indent == 0) style.indent = base.indent;
    if (!base.parts.empty()) {
        std::vector<NamedStyle::Conditional> parts = base.parts;
        for (size_t i = 0; i < style.parts.size(); i++) {
            if (!style.parts[i].given) continue;
            parts[i].given = true;
            parts[i].run.Merge(style.parts[i].run);
            parts[i].paragraph.Merge(style.parts[i].paragraph);
            parts[i].cell.Merge(style.parts[i].cell);
        }
        style.parts = std::move(parts);
    }
}

const NamedStyle* DocxStyles::Find(std::string_view id, bool table) {
    if (id.empty()) return nullptr;
    const auto found = byId_.find(std::string(id));
    if (found == byId_.end() || named_[found->second]->table != table) return nullptr;
    Resolve(*named_[found->second], 0);
    return named_[found->second].get();
}

const NamedStyle* DocxStyles::Paragraph(std::string_view id) {
    if (const NamedStyle* const style = Find(id, false)) return style;
    if (defaultStyle_) Resolve(*defaultStyle_, 0);
    return defaultStyle_;
}

bool DocxStyles::ReadNumbering(std::string_view numbering) {
    struct Level {
        ListLevel level;
        ParagraphProps indent;
    };
    std::vector<ListDefinition> lists(1);
    std::vector<std::vector<ParagraphProps>> indents(1);
    std::unordered_map<int, std::vector<Level>> abstracts;
    const auto readLevel = [&](XmlReader& xml, std::vector<Level>& levels) {
        const size_t index = static_cast<size_t>(std::clamp(ToInt(xml.Attribute("w:ilvl")), 0, 8));
        if (levels.size() <= index) levels.resize(index + 1);
        Level level;
        level.level.ordered = true;
        std::string font;
        RunProps run;
        ForEachChild(xml, [&] {
            const std::string_view name = xml.Name(), value = xml.Attribute("w:val");
            if (name == "w:start") {
                level.level.start = std::clamp(ToInt(value, 1), 0, 1000000);
            } else if (name == "w:numFmt") {
                level.level.ordered = value != "bullet" && value != "none";
                level.level.format = value == "lowerLetter" ? 1 : value == "upperLetter" ? 2 : value == "lowerRoman" ? 3 : value == "upperRoman" ? 4 : 0;
            } else if (name == "w:lvlText") {
                level.level.text = Decoded(value.substr(0, 256));
            } else if (name == "w:pPr") {
                ReadParagraph(xml, level.indent, nullptr, nullptr);
            } else if (name == "w:rPr") {
                XmlReader fonts = xml;
                ForEachChild(fonts, [&] {
                    if (fonts.Name() == "w:rFonts") font = Decoded(fonts.Attribute("w:ascii"));
                });
                ReadRun(xml, run);
            }
        });
        if (!level.level.ordered) level.level.text = Bullet(level.level.text, font);
        const uint32_t shown = RunProps::kFamily | RunProps::kBold | RunProps::kItalic | RunProps::kColor;
        const bool symbolFont = EqualsLower(std::string_view(font).substr(0, 9), "wingdings") || EqualsLower(font, "symbol");
        if (symbolFont) run.has &= ~static_cast<uint32_t>(RunProps::kFamily);
        if (run.has & shown) {
            RunProps props = defaultRun_;
            props.Merge(run);
            level.level.style = CharIndex(props);
        }
        level.level.indent = level.indent.left;
        levels[index] = std::move(level);
    };
    XmlReader xml(numbering);
    if (xml.ToStart()) {
        ForEachChild(xml, [&] {
            if (xml.Name() == "w:abstractNum" && abstracts.size() < kMaxLists) {
                std::vector<Level>& levels = abstracts[ToInt(xml.Attribute("w:abstractNumId"), -1)];
                ForEachChild(xml, [&] {
                    if (xml.Name() == "w:lvl") readLevel(xml, levels);
                });
            } else if (xml.Name() == "w:num") {
                const int id = ToInt(xml.Attribute("w:numId"));
                if (id <= 0 || id >= static_cast<int>(kMaxLists)) return;
                std::vector<Level> levels;
                ListDefinition list;
                ForEachChild(xml, [&] {
                    if (xml.Name() == "w:abstractNumId") {
                        const int abstract = ToInt(xml.Attribute("w:val"), -1);
                        const auto found = abstracts.find(abstract);
                        if (found != abstracts.end()) levels = found->second;
                        list.counter = static_cast<uint32_t>(abstract + 1);
                    } else if (xml.Name() == "w:lvlOverride") {
                        const size_t level = static_cast<size_t>(std::clamp(ToInt(xml.Attribute("w:ilvl")), 0, 8));
                        ForEachChild(xml, [&] {
                            if (xml.Name() == "w:startOverride") {
                                if (levels.size() <= level) levels.resize(level + 1);
                                levels[level].level.start = std::clamp(ToInt(xml.Attribute("w:val"), 1), 0, 1000000);
                                list.restart[level] = true;
                            } else if (xml.Name() == "w:lvl") {
                                readLevel(xml, levels);
                            }
                        });
                    }
                });
                if (lists.size() <= static_cast<size_t>(id)) {
                    lists.resize(static_cast<size_t>(id) + 1);
                    indents.resize(static_cast<size_t>(id) + 1);
                }
                std::vector<ParagraphProps>& own = indents[static_cast<size_t>(id)];
                own.clear();
                for (Level& level : levels) {
                    list.levels.push_back(std::move(level.level));
                    own.push_back(std::move(level.indent));
                }
                lists[static_cast<size_t>(id)] = std::move(list);
            }
        });
    }
    bool changed = false;
    for (size_t i = 0; i < indents_.size() && !changed; i++) {
        const std::vector<ParagraphProps>& before = indents_[i];
        if (i >= indents.size()) {
            changed = !before.empty();
            continue;
        }
        const std::vector<ParagraphProps>& now = indents[i];
        changed = before.size() != now.size();
        for (size_t level = 0; level < before.size() && !changed; level++) {
            changed = before[level].left != now[level].left || before[level].first != now[level].first ||
                      before[level].right != now[level].right || before[level].has != now[level].has;
        }
    }
    lists_ = std::move(lists);
    indents_ = std::move(indents);
    return changed;
}

const ParagraphProps* DocxStyles::ListIndent(uint32_t list, uint8_t level) const {
    if (list >= indents_.size() || level >= indents_[list].size()) return nullptr;
    return &indents_[list][level];
}

// ---- the table --------------------------------------------------------------------------------------

Styles& DocxStyles::Table() {
    if (table_.use_count() > 1) table_ = std::make_shared<Styles>(*table_);
    return *table_;
}

std::shared_ptr<const Styles> DocxStyles::Share() {
    if (table_->tabs.empty() || table_->chars.empty() || table_->paragraphs.empty() || table_->families.empty()) {
        Styles& table = Table();
        if (table.families.empty()) Family("Times New Roman");
        if (table.tabs.empty()) table.tabs.emplace_back();
        if (table.chars.empty()) CharIndex(defaultRun_);
        if (table.paragraphs.empty()) ParagraphIndex(ParagraphStyle());
    }
    return table_;
}

uint16_t DocxStyles::Family(std::string_view name) {
    std::string key(name.substr(0, 128));
    const auto found = familyIndex_.find(key);
    if (found != familyIndex_.end()) return found->second;
    if (table_->families.size() >= 0xFFFF) return 0;
    const uint16_t index = static_cast<uint16_t>(table_->families.size());
    Table().families.push_back(key);
    familyIndex_.emplace(std::move(key), index);
    return index;
}

uint16_t DocxStyles::TabsIndex(const std::vector<TabStop>& tabs) {
    if (table_->tabs.empty()) Table().tabs.emplace_back();
    if (tabs.empty()) return 0;
    for (size_t i = 1; i < table_->tabs.size(); i++) {
        if (table_->tabs[i] == tabs) return static_cast<uint16_t>(i);
    }
    if (table_->tabs.size() >= 4096) return 0;
    Table().tabs.push_back(tabs);
    return static_cast<uint16_t>(table_->tabs.size() - 1);
}

uint16_t DocxStyles::CharIndex(const RunProps& props) {
    CharStyle style;
    style.family = props.family;
    style.script = props.script;
    style.bold = props.bold;
    style.italic = props.italic;
    style.underline = props.underline;
    style.strike = props.strike;
    style.code = props.code;
    style.mark = props.fill != 0 && !props.code;
    style.size = props.size;
    if (props.script == 0 && props.position != 0 && props.size < 0.9f * DefaultRun().size) {
        // Smaller text moved off its line, as LibreOffice writes them: a script, which the layout makes smaller.
        style.script = props.position;
        style.size = props.size / 0.65f;
    }
    style.color = props.color;
    style.fill = props.fill;
    uint64_t hash = Mix(Mix(Mix(0, style.family), style.size), style.color);
    hash = Mix(Mix(hash, style.fill), (style.script + 1) | style.bold << 2 | style.italic << 3 | style.underline << 4 | style.strike << 5 |
                                          style.code << 6 | style.mark << 7);
    std::vector<uint16_t>& same = charIndex_[hash];
    for (const uint16_t index : same) {
        if (table_->chars[index] == style) return index;
    }
    if (table_->chars.size() >= 0xFFFF) return 0;
    Table().chars.push_back(style);
    same.push_back(static_cast<uint16_t>(table_->chars.size() - 1));
    return same.back();
}

uint16_t DocxStyles::ParagraphIndex(const ParagraphStyle& style) {
    uint64_t hash = Mix(Mix(Mix(0, style.left), style.right), style.first);
    hash = Mix(Mix(Mix(hash, style.before), style.after), style.line);
    hash = Mix(Mix(Mix(hash, style.tabs), style.mark), style.name);
    hash = Mix(hash, static_cast<int>(style.role) | style.level << 8 | static_cast<int>(style.align) << 12 | static_cast<int>(style.rule) << 14 |
                         style.keepNext << 16 | style.keepLines << 17 | style.widowControl << 18 | style.breakBefore << 19 |
                         style.contextual << 20 | style.preserve << 21);
    std::vector<uint16_t>& same = paragraphIndex_[hash];
    for (const uint16_t index : same) {
        if (table_->paragraphs[index] == style) return index;
    }
    if (table_->paragraphs.size() >= 0xFFFF) return 0;
    Table().paragraphs.push_back(style);
    same.push_back(static_cast<uint16_t>(table_->paragraphs.size() - 1));
    return same.back();
}

} // namespace rgui::doc
