// SPDX-License-Identifier: Apache-2.0
#include "emoji_font.h"

#include "common/file_io.h"
#include "core/emoji.h"
#include "core/png_codec.h"

#include <filesystem>
#include <initializer_list>
#include <iterator>
#include <utility>
#include <vector>

namespace rgui::test {
namespace {

using Bytes = std::string;

void Put16(Bytes& out, long value) {
    out += static_cast<char>(value >> 8);
    out += static_cast<char>(value);
}
void Put32(Bytes& out, size_t value) {
    Put16(out, static_cast<long>(value >> 16));
    Put16(out, static_cast<long>(value & 0xFFFF));
}
Bytes Words(std::initializer_list<long> values) {
    Bytes out;
    for (const long value : values) Put16(out, value);
    return out;
}

// Characters, their ligatures, then the shapes that layers are of.
enum Glyph : int { kJoinerGlyph = 1, kPlain, kL, kP, kWoman, kLaptop, kRocketGlyph, kTone, kCoderGlyph, kFlagGlyph, kInkedGlyph, kSquare, kTriangle, kGlyphs };
constexpr int kEm = 1000;

struct Character {
    uint32_t code;
    int glyph;
};
constexpr Character kCharacters[] = {{'1', kPlain}, {0x200D, kJoinerGlyph}, {0x20E3, kRocketGlyph}, {0x26A0, kPlain}, {0x2705, kPlain},
    {0x1F1F1, kL}, {0x1F1F5, kP}, {0x1F3FD, kTone}, {0x1F44D, kPlain}, {0x1F464, kInkedGlyph}, {0x1F469, kWoman}, {0x1F4BB, kLaptop}, {0x1F680, kRocketGlyph}};

// A closed outline of straight lines.
Bytes Outline(const std::vector<std::pair<int, int>>& points) {
    Bytes out = Words({1, 0, 0, kEm, kEm, static_cast<long>(points.size()) - 1, 0});
    out.append(points.size(), '\x01');
    int x = 0, y = 0;
    for (const auto& point : points) {
        Put16(out, point.first - x);
        x = point.first;
    }
    for (const auto& point : points) {
        Put16(out, point.second - y);
        y = point.second;
    }
    out.resize((out.size() + 3) / 4 * 4, '\0');
    return out;
}

// GSUB: P and L are a flag, a woman, the joiner and a laptop a coder, a digit and U+20E3 a keycap that looks like it.
Bytes Ligatures() {
    const Bytes scripts = Words({1, 'D' << 8 | 'F', 'L' << 8 | 'T', 8, 4, 0, 0, 0xFFFF, 1, 0});
    const Bytes features = Words({1, 'c' << 8 | 'c', 'm' << 8 | 'p', 8, 0, 1, 0});
    const Bytes coverage = Words({1, 3, kPlain, kP, kWoman});
    const Bytes keycap = Words({1, 4, kCoderGlyph, 2, kRocketGlyph}), flag = Words({1, 4, kFlagGlyph, 2, kL});
    const Bytes coder = Words({1, 4, kCoderGlyph, 3, kJoinerGlyph, kLaptop});
    const long first = 12 + static_cast<long>(coverage.size()), second = first + static_cast<long>(keycap.size());
    const Bytes subtable = Words({1, 12, 3, first, second, second + static_cast<long>(flag.size())}) + coverage + keycap + flag + coder;
    const Bytes lookups = Words({1, 4, 4, 0, 1, 8}) + subtable;
    const long featuresAt = 10 + static_cast<long>(scripts.size());
    return Words({1, 0, 10, featuresAt, featuresAt + static_cast<long>(features.size())}) + scripts + features + lookups;
}

Bytes FontFile(std::vector<std::pair<std::string, Bytes>> tables) {
    Bytes head(54, '\0'), maxp = Words({1, 0, kGlyphs}), hhea(36, '\0'), hmtx, cmap = Words({0, 1, 3, 10});
    head[18] = kEm >> 8;
    head[19] = static_cast<char>(kEm & 255);
    head[51] = 1;   // long offsets in loca
    maxp.resize(32, '\0');
    hhea[35] = 1;
    hmtx = Words({static_cast<long>(UseEmojiFont::kAdvance * kEm), 0});
    hmtx.resize(hmtx.size() + 2 * (kGlyphs - 1), '\0');
    Put32(cmap, 12);
    cmap += Words({12, 0});
    Put32(cmap, 16 + 12 * std::size(kCharacters));
    Put32(cmap, 0);
    Put32(cmap, std::size(kCharacters));
    for (const Character& c : kCharacters) {
        Put32(cmap, c.code);
        Put32(cmap, c.code);
        Put32(cmap, static_cast<size_t>(c.glyph));
    }
    tables.insert(tables.end(), {{"head", head}, {"maxp", maxp}, {"hhea", hhea}, {"hmtx", hmtx}, {"cmap", cmap}, {"OS/2", Bytes(78, '\0')},
        {"GSUB", Ligatures()}});
    Bytes file = Words({1, 0, static_cast<long>(tables.size()), 0, 0, 0}), body;
    for (const auto& [tag, data] : tables) {
        file += tag;
        Put32(file, 0);
        Put32(file, 12 + tables.size() * 16 + body.size());
        Put32(file, data.size());
        body += data;
        body.resize((body.size() + 3) / 4 * 4, '\0');
    }
    return file + body;
}

Bytes LayerFont() {
    const int bases[] = {kPlain, kL, kP, kWoman, kLaptop, kRocketGlyph, kTone, kCoderGlyph, kFlagGlyph, kInkedGlyph};
    const long count = static_cast<long>(std::size(bases));
    Bytes colr = Words({0, count, 0, 14, 0, 14 + 6 * count, 2 * count}), layers;
    for (long i = 0; i < count; i++) {
        colr += Words({bases[i], 2 * i, 2});
        layers += Words({kSquare, bases[i] == kRocketGlyph ? 2 : bases[i] == kInkedGlyph ? 0xFFFF : 0, kTriangle, 1});
    }
    // Red, green, blue.
    const Bytes cpal = Words({0, 3, 1, 3, 0, 14, 0}) + Bytes("\0\0\xFF\xFF\0\xFF\0\xFF\xFF\0\0\xFF", 12);
    Bytes glyf, loca;
    for (int glyph = 0; glyph <= kGlyphs; glyph++) {
        Put32(loca, glyf.size());
        if (glyph == kSquare) glyf += Outline({{100, 0}, {100, 800}, {900, 800}, {900, 0}});
        if (glyph == kTriangle) glyf += Outline({{300, 200}, {500, 600}, {700, 200}});
    }
    return FontFile({{"COLR", colr + layers}, {"CPAL", cpal}, {"glyf", glyf}, {"loca", loca}});
}

// Red squares of 40 by 40 pixels, 50 to the em.
Bytes PictureFont() {
    const std::vector<uint32_t> pixels(40 * 40, 0xFFFF0000u);
    std::string png;
    TinyPdf::Internal::PngRows rows;
    TinyPdf::Internal::EncodePng(pixels.data(), 40, 40, rows, png);
    Bytes cbdt = Words({3, 0}), offsets;
    for (int glyph = kPlain; glyph <= kFlagGlyph; glyph++) {
        Put32(offsets, cbdt.size() - 4);
        cbdt += Bytes("\x28\x28\x05\x28\x3C", 5);   // height, width, left, top, advance
        Put32(cbdt, png.size());
        cbdt += png;
    }
    Put32(offsets, cbdt.size() - 4);
    Bytes size = Words({0, 56, 0, 0, 0, 1, 0, 0});
    size.resize(40, '\0');
    size += Words({kPlain, kFlagGlyph}) + Bytes("\x32\x32\x20\x01", 4);
    return FontFile({{"CBLC", Words({3, 0, 0, 1}) + size + Words({kPlain, kFlagGlyph, 0, 8, 1, 17, 0, 4}) + offsets}, {"CBDT", cbdt}});
}

} // namespace

std::string EmojiFontBytes(UseEmojiFont::Kind kind) { return kind == UseEmojiFont::Kind::Layers ? LayerFont() : PictureFont(); }

UseEmojiFont::UseEmojiFont(Kind kind) {
    if (kind != Kind::None) {
        std::error_code error;
        path_ = std::filesystem::temp_directory_path(error) / "rayomd-gui-test-emoji.ttf";
        RayoMd::File::WriteAll(path_, EmojiFontBytes(kind));
        font_ = TinyPdf::Internal::ColorFont::Open(path_.u8string());
    }
    TinyPdf::Internal::SetEmojiFont(font_.get());
}

UseEmojiFont::~UseEmojiFont() {
    TinyPdf::Internal::SetEmojiFont(nullptr);
    font_.reset();   // Windows removes no file that is mapped
    std::error_code error;
    if (!path_.empty()) std::filesystem::remove(path_, error);
}

} // namespace rgui::test
