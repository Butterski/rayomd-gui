// SPDX-License-Identifier: Apache-2.0
// Small font programs for tests and fuzz seeds: glyph i of each is a box 100 i wide and 700 high.
#pragma once

#include "core/cff.h"

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rgui::fonttest {

inline std::string Be16(int v) {
    return {static_cast<char>(v >> 8), static_cast<char>(v)};
}
inline std::string Be32(uint32_t v) {
    return Be16(static_cast<int>(v >> 16)) + Be16(static_cast<int>(v & 0xFFFF));
}

// A font file of these tables.
inline std::string Sfnt(std::string_view version, const std::vector<std::pair<std::string, std::string>>& tables) {
    std::string head = std::string(version) + Be16(static_cast<int>(tables.size())) + std::string(6, '\0'), body;
    const size_t start = 12 + 16 * tables.size();
    for (const auto& [tag, bytes] : tables) {
        head += tag + Be32(0) + Be32(static_cast<uint32_t>(start + body.size())) + Be32(static_cast<uint32_t>(bytes.size()));
        body += bytes + std::string((4 - bytes.size() % 4) % 4, '\0');
    }
    return head + body;
}

// A cmap subtable that maps codes, ascending, to glyphs. Formats 0, 4, 6 and 12.
struct Cmap {
    int platform, encoding, format;
    std::vector<std::pair<uint32_t, int>> glyphs;
};

inline std::string CmapTable(const std::vector<Cmap>& maps) {
    std::string records = Be16(0) + Be16(static_cast<int>(maps.size())), body;
    const size_t start = 4 + 8 * maps.size();
    for (const Cmap& map : maps) {
        records += Be16(map.platform) + Be16(map.encoding) + Be32(static_cast<uint32_t>(start + body.size()));
        const int count = static_cast<int>(map.glyphs.size());
        if (map.format == 0) {
            std::string glyphs(256, '\0');
            for (const auto& [code, glyph] : map.glyphs) glyphs[code] = static_cast<char>(glyph);
            body += Be16(0) + Be16(262) + Be16(0) + glyphs;
        } else if (map.format == 6) {
            // A dense run from the first code to the last.
            const int first = static_cast<int>(map.glyphs.front().first), last = static_cast<int>(map.glyphs.back().first);
            std::string glyphs;
            for (int code = first; code <= last; code++) {
                int found = 0;
                for (const auto& [c, glyph] : map.glyphs) found = static_cast<int>(c) == code ? glyph : found;
                glyphs += Be16(found);
            }
            body += Be16(6) + Be16(static_cast<int>(10 + glyphs.size())) + Be16(0) + Be16(first) + Be16(last - first + 1) + glyphs;
        } else if (map.format == 12) {
            body += Be16(12) + Be16(0) + Be32(static_cast<uint32_t>(16 + 12 * count)) + Be32(0) + Be32(static_cast<uint32_t>(count));
            for (const auto& [code, glyph] : map.glyphs) body += Be32(code) + Be32(code) + Be32(static_cast<uint32_t>(glyph));
        } else {
            // A segment a code, and the last one that the format asks for.
            std::string ends, starts, deltas, offsets;
            for (const auto& [code, glyph] : map.glyphs) {
                ends += Be16(static_cast<int>(code));
                starts += Be16(static_cast<int>(code));
                deltas += Be16((glyph - static_cast<int>(code)) & 0xFFFF);
                offsets += Be16(0);
            }
            const int segments = count + 1;
            body += Be16(4) + Be16(16 + 8 * segments) + Be16(0) + Be16(2 * segments) + std::string(6, '\0') + ends + Be16(0xFFFF) +
                    Be16(0) + starts + Be16(0xFFFF) + deltas + Be16(1) + offsets + Be16(0);
        }
    }
    return records + body;
}

// A TrueType font of `glyphs` glyphs; `names` are those of the glyphs from 1 on in its 'post' table.
inline std::string TrueType(int glyphs, const std::vector<Cmap>& maps, const std::vector<std::string>& names = {}) {
    std::string head(54, '\0'), maxp = Be32(0x00010000) + Be16(glyphs), glyf, loca, hhea(36, '\0'), hmtx;
    head.replace(18, 2, Be16(1000));
    head.replace(50, 2, Be16(1));
    hhea.replace(34, 2, Be16(glyphs));
    for (int i = 0; i < glyphs; i++) {
        const int width = 100 * i;
        loca += Be32(static_cast<uint32_t>(glyf.size()));
        hmtx += Be16(width) + Be16(0);
        if (i == 0) continue;
        glyf += Be16(1) + Be16(0) + Be16(0) + Be16(width) + Be16(700) + Be16(3) + Be16(0) + std::string(4, '\1') + Be16(0) + Be16(0) +
                Be16(width) + Be16(0) + Be16(0) + Be16(700) + Be16(0) + Be16(-700);
    }
    loca += Be32(static_cast<uint32_t>(glyf.size()));
    std::vector<std::pair<std::string, std::string>> tables = {{"glyf", glyf}, {"head", head}, {"hhea", hhea},
                                                              {"hmtx", hmtx}, {"loca", loca}, {"maxp", maxp}};
    if (!maps.empty()) tables.push_back({"cmap", CmapTable(maps)});
    if (!names.empty()) {
        std::string post = Be32(0x00020000) + std::string(28, '\0') + Be16(static_cast<int>(names.size()) + 1) + Be16(0), strings;
        for (size_t i = 0; i < names.size(); i++) {
            post += Be16(258 + static_cast<int>(i));
            strings += static_cast<char>(names[i].size()) + names[i];
        }
        tables.push_back({"post", post + strings});
    }
    return Sfnt(std::string("\0\1\0\0", 4), tables);
}

// A number of a Type 2 charstring.
inline std::string Number(int v) {
    return "\x1C" + Be16(v);
}

// The charstring of a box.
inline std::string Box(int width, int height) {
    return Number(0) + Number(0) + "\x15" + Number(width) + "\x06" + Number(height) + "\x07" + Number(-width) + "\x06\x0E";
}

// A bare CFF: 'A' (code 65) and 'acute' (194), "foo" (1), and "bar" (2), which is an accented A: the accent
// 300 to the right and 800 up.
inline std::string Type1C() {
    const std::string a = Box(100, 700), acute = Box(200, 700), foo = Box(300, 700);
    const std::string accented = Number(300) + Number(800) + Number(65) + Number(194) + "\x0E";
    const TinyPdf::Internal::Cff::SimpleGlyph glyphs[] = {
        {1, 0xFFFF, "foo", foo}, {2, 0xFFFF, "bar", accented}, {65, 34, {}, a}, {194, 125, {}, acute}};
    const int16_t box[4] = {0, 0, 1000, 1000};
    std::string out;
    TinyPdf::Internal::Cff::WriteSimpleFont("Boxes", glyphs, 4, box, out);
    return out;
}

} // namespace rgui::fonttest
