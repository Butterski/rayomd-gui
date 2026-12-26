// SPDX-License-Identifier: Apache-2.0
#include "pdf/encodings.h"

#include "text/cff_outlines.h"

#include <algorithm>
#include <iterator>

namespace rgui::pdf {
namespace {

#include "pdf/glyph_names.inc"

GlyphName NameAt(uint16_t number) {
    const uint16_t start = kNameStarts[number];
    return {std::string_view(kNameText + start, static_cast<size_t>(kNameStarts[number + 1] - start)), number};
}

// The value of `digits`, all of them hexadecimal; false for others, for none and for no code point.
bool HexCodePoint(std::string_view digits, uint32_t& out) {
    out = 0;
    for (const char c : digits) {
        const uint32_t letter = static_cast<uint32_t>(c | 0x20) - 'a', digit = static_cast<uint32_t>(c) - '0';
        if (digit > 9 && letter > 5) return false;
        out = out << 4 | (digit <= 9 ? digit : letter + 10);
    }
    return !digits.empty() && out <= 0x10FFFF && (out < 0xD800 || out > 0xDFFF);
}

size_t Slot(std::string_view name) {
    uint32_t hash = 0;
    for (const char c : name) hash = hash * 31 + static_cast<uint8_t>(c);
    return (hash ^ hash >> 8) & 255;
}

} // namespace

NameMatcher::NameMatcher(const CodeNames& names, uint16_t (&glyphs)[256], PageWork& work)
    : names_(names), glyphs_(glyphs), work_(work) {
    std::fill(std::begin(first_), std::end(first_), kEnd);
    for (uint16_t code = 0; code < 256; code++) {
        if (glyphs[code] != 0 || names[code].text.empty() || names[code].text.size() > kMaxName) continue;
        uint16_t& first = first_[Slot(names[code].text)];
        next_[code] = first;
        first = code;
        left_++;
    }
}

void NameMatcher::Offer(std::string_view name, uint16_t glyph) {
    // What comparing two names of one length takes.
    constexpr uint64_t kCompareUnits = 8;
    if (name.empty() || name.size() > kMaxName) return;
    for (uint16_t code = first_[Slot(name)]; code != kEnd; code = next_[code]) {
        if (glyphs_[code] != 0 || names_[code].text.size() != name.size()) continue;
        if (!work_.Decode(kCompareUnits)) {
            left_ = 0;
            return;
        }
        if (names_[code].text != name) continue;
        glyphs_[code] = glyph;
        left_--;
    }
}

GlyphName NameIn(BaseEncoding encoding, uint8_t code) {
    return NameAt(kEncodings[static_cast<size_t>(encoding)][code]);
}

GlyphName FindName(std::string_view text) {
    uint16_t low = 1, high = kNameCount;
    while (low < high) {
        const uint16_t middle = static_cast<uint16_t>((low + high) / 2);
        const GlyphName name = NameAt(middle);
        const int order = name.text.compare(text);
        if (order == 0) return name;
        if (order < 0) low = static_cast<uint16_t>(middle + 1);
        else high = middle;
    }
    return {text, 0};
}

GlyphName MacGlyphName(uint16_t index) {
    static_assert(std::size(kMacGlyphOrder) == kMacGlyphNames);
    return index < kMacGlyphNames ? NameAt(kMacGlyphOrder[index]) : GlyphName();
}

GlyphName CffStandardString(uint16_t sid) {
    static_assert(std::size(kCffStandardStrings) == text::kCffStandardStringCount);
    return sid < text::kCffStandardStringCount ? NameAt(kCffStandardStrings[sid]) : GlyphName();
}

uint32_t CodePointOf(const GlyphName& name) {
    if (name.number != 0) return kNameCodePoints[name.number];
    const size_t period = name.text.find('.');
    if (period != std::string_view::npos) return CodePointOf(FindName(name.text.substr(0, period)));
    uint32_t code = 0;
    if (name.text.size() == 7 && name.text.substr(0, 3) == "uni" && HexCodePoint(name.text.substr(3), code)) return code;
    if (name.text.size() >= 5 && name.text.size() <= 7 && name.text[0] == 'u' && HexCodePoint(name.text.substr(1), code)) {
        return code;
    }
    return 0;
}

void MacCodesOf(const CodeNames& names, uint8_t (&codes)[256]) {
    uint8_t codeOf[kNameCount] = {};
    // From the back, so that of two codes with one name (the spaces) the first counts.
    const uint16_t* const mac = kEncodings[static_cast<size_t>(BaseEncoding::MacRoman)];
    for (size_t code = 256; code-- > 0;) codeOf[mac[code]] = static_cast<uint8_t>(code);
    codeOf[0] = 0;
    for (size_t i = 0; i < 256; i++) codes[i] = codeOf[names[i].number];
}

void StandardWidths(StandardFont font, const CodeNames& names, double (&widths)[256]) {
    if (font == StandardFont::Courier) return std::fill(std::begin(widths), std::end(widths), 600.0);
    uint16_t widthOf[kNameCount] = {};
    if (font == StandardFont::Symbol || font == StandardFont::ZapfDingbats) {
        const bool symbol = font == StandardFont::Symbol;
        const BaseEncoding own = symbol ? BaseEncoding::Symbol : BaseEncoding::ZapfDingbats;
        const uint16_t* const encoding = kEncodings[static_cast<size_t>(own)];
        for (size_t code = 0; code < 256; code++) widthOf[encoding[code]] = (symbol ? kSymbolWidths : kDingbatsWidths)[code];
    } else {
        const uint16_t* const column = kTextWidths[static_cast<size_t>(font)];
        for (size_t i = 0; i < std::size(kTextWidthNames); i++) widthOf[kTextWidthNames[i]] = column[i];
    }
    widthOf[0] = 0;
    for (size_t i = 0; i < 256; i++) {
        if (const uint16_t width = widthOf[names[i].number]; width != 0) widths[i] = width;
    }
}

} // namespace rgui::pdf
