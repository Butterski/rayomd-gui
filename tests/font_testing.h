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
            body += Be16(6) + Be16(static_cast<int>(10 + glyphs.size())) + Be16(0) + Be16(first) +
                Be16(last - first + 1) + glyphs;
        } else if (map.format == 12) {
            body += Be16(12) + Be16(0) + Be32(static_cast<uint32_t>(16 + 12 * count)) + Be32(0) +
                Be32(static_cast<uint32_t>(count));
            for (const auto& [code, glyph] : map.glyphs) {
                body += Be32(code) + Be32(code) + Be32(static_cast<uint32_t>(glyph));
            }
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
            body += Be16(4) + Be16(16 + 8 * segments) + Be16(0) + Be16(2 * segments) + std::string(6, '\0') + ends +
                Be16(0xFFFF) +
                    Be16(0) + starts + Be16(0xFFFF) + deltas + Be16(1) + offsets + Be16(0);
        }
    }
    return records + body;
}

// A TrueType font of `glyphs` glyphs; `names` are those of the glyphs from 1 on in its 'post' table, `family` is
// the name a font index finds it by.
inline std::string TrueType(int glyphs, const std::vector<Cmap>& maps, const std::vector<std::string>& names = {},
                            const std::string& family = "") {
    std::string head(54, '\0'), maxp = Be32(0x00010000) + Be16(glyphs), glyf, loca, hhea(36, '\0'), hmtx;
    head.replace(18, 2, Be16(1000));
    head.replace(50, 2, Be16(1));
    hhea.replace(34, 2, Be16(glyphs));
    for (int i = 0; i < glyphs; i++) {
        const int width = 100 * i;
        loca += Be32(static_cast<uint32_t>(glyf.size()));
        hmtx += Be16(width) + Be16(0);
        if (i == 0) continue;
        glyf += Be16(1) + Be16(0) + Be16(0) + Be16(width) + Be16(700) + Be16(3) + Be16(0) + std::string(4, '\1') +
            Be16(0) + Be16(0) +
                Be16(width) + Be16(0) + Be16(0) + Be16(700) + Be16(0) + Be16(-700);
    }
    loca += Be32(static_cast<uint32_t>(glyf.size()));
    std::vector<std::pair<std::string, std::string>> tables = {{"glyf", glyf}, {"head", head}, {"hhea", hhea},
                                                              {"hmtx", hmtx}, {"loca", loca}, {"maxp", maxp}};
    if (!maps.empty()) tables.push_back({"cmap", CmapTable(maps)});
    if (!names.empty()) {
        std::string post = Be32(0x00020000) + std::string(28, '\0') + Be16(static_cast<int>(names.size()) + 1) + Be16(0),
            strings;
        for (size_t i = 0; i < names.size(); i++) {
            post += Be16(258 + static_cast<int>(i));
            strings += static_cast<char>(names[i].size()) + names[i];
        }
        tables.push_back({"post", post + strings});
    }
    if (!family.empty()) {
        std::string wide;
        for (const char c : family) wide += Be16(c);
        const int length = static_cast<int>(wide.size());
        tables.push_back({"name", Be16(0) + Be16(1) + Be16(18) + Be16(3) + Be16(1) + Be16(0x409) + Be16(1) + Be16(length) +
                                      Be16(0) + wide});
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

// `text` in the cipher of Type 1 fonts, after `skip` bytes that say nothing.
inline std::string Encrypted(std::string_view text, uint16_t key, int skip = 4, char random = 'x') {
    std::string out;
    for (const char c : std::string(static_cast<size_t>(skip), random) + std::string(text)) {
        const uint8_t cipher = static_cast<uint8_t>(static_cast<uint8_t>(c) ^ key >> 8);
        key = static_cast<uint16_t>((cipher + key) * 52845u + 22719u);
        out += static_cast<char>(cipher);
    }
    return out;
}

// A Type 1 charstring of numbers and, as 1000 and the operator (1200 and the second byte of two), operators.
inline std::string Charstring(const std::vector<int>& items) {
    std::string out;
    for (const int v : items) {
        if (v >= 1200) {
            out += std::string(1, '\x0C') + static_cast<char>(v - 1200);
        } else if (v >= 1000) {
            out += static_cast<char>(v - 1000);
        } else if (v >= -107 && v <= 107) {
            out += static_cast<char>(v + 139);
        } else if (v < -500) {
            out += '\xFF' + Be32(static_cast<uint32_t>(v));
        } else {
            const int more = (v < 0 ? -v : v) - 108;
            out += static_cast<char>((v < 0 ? 251 : 247) + more / 256);
            out += static_cast<char>(more % 256);
        }
    }
    return out;
}

// The forms a Type 1 program comes in.
enum class Type1Form { Binary, Hex, Pfb };

// A Type 1 program: 'A' (code 65) is a box 100 wide and 700 high, 'acute' (194 of the Standard encoding) one
// 200 wide, "foo" (1), 300 wide, is drawn by a subroutine, "bar" (2) is an accented A with a bearing of 50,
// its accent at 340 and 800, and "flex" (3) has a curve from (0, 0) over 100 to (200, 0) for its lower edge.
inline std::string Type1(Type1Form form = Type1Form::Binary) {
    constexpr int kHsbw = 1013, kMove = 1021, kH = 1006, kV = 1007, kClose = 1009, kEnd = 1014, kCall = 1010, kReturn = 1011,
                  kSeac = 1206, kOther = 1216, kPop = 1217, kSetPoint = 1233;
    const auto box = [&](int width) {
        return Charstring({0, width, kHsbw, 0, 0, kMove, width, kH, 700, kV, -width, kH, kClose, kEnd});
    };
    std::vector<int> flex = {0, 250, kHsbw, 0, 0, kMove, 0, 1, kOther};
    for (const auto& [dx, dy] : {std::pair(100, 0), std::pair(-70, 0), std::pair(20, 100), std::pair(50, 0),
         std::pair(50, 0),
                                 std::pair(20, -100), std::pair(30, 0)}) {
        for (const int v : {dx, dy, kMove, 0, 2, kOther}) flex.push_back(v);
    }
    for (const int v : {50, 200, 0, 3, 0, kOther, kPop, kPop, kSetPoint, 300, kV, -200, kH, kClose, kEnd}) flex.push_back(v);
    const auto item = [](const std::string& head, const std::string& code, const char* tail) {
        const std::string bytes = Encrypted(code, 4330);
        return head + " " + std::to_string(bytes.size()) + " RD " + bytes + tail;
    };
    const std::string hidden =
        "dup /Private 8 dict dup begin /RD {string currentfile exch readstring pop} executeonly def /lenIV 4 "
        "def\n/Subrs 2 array\n" +
        item("dup 0", Charstring({300, kH, 700, kV, kReturn}), " NP\n") +
            item("dup 1", Charstring({0, 300, kHsbw, kReturn}), " NP\n") +
        "ND\n2 index /CharStrings 6 dict dup begin\n" + item("/.notdef", Charstring({0, 0, kHsbw, kEnd}), " ND\n") +
        item("/foo", Charstring({1, kCall, 0, 0, kMove, 0, kCall, -300, kH, kClose, kEnd}), " ND\n") +
        item("/bar", Charstring({50, 100, kHsbw, 10, 300, 800, 65, 194, kSeac}), " ND\n") + item("/A", box(100), " ND\n") +
        item("/acute", box(200), " ND\n") + item("/flex", Charstring(flex), " ND\n") +
            "end end readonly put mark currentfile closefile\n";
    const std::string clear = "%!FontType1-1.0: Boxes\n/FontMatrix [0.001 0 0 0.001 0 0] readonly def\n/Encoding 256 array\n"
                              "0 1 255 {1 index exch /.notdef put} for\ndup 1 /foo put\ndup 2 /bar put\ndup 3 /flex "
                              "put\ndup 65 /A put\ndup 322 /A put\n"
                              "readonly def\ncurrentfile eexec\n";
    const std::string secret = Encrypted(hidden, 55665);
    const std::string zeros = "\n" + std::string(64, '0') + "\ncleartomark\n";
    if (form == Type1Form::Binary) return clear + secret + zeros;
    if (form == Type1Form::Hex) {
        std::string hex;
        for (const char c : secret) {
            hex += "0123456789abcdef"[static_cast<uint8_t>(c) >> 4];
            hex += "0123456789abcdef"[static_cast<uint8_t>(c) & 15];
            if (hex.size() % 65 == 64) hex += '\n';
        }
        return clear + hex + zeros;
    }
    const auto segment = [](char type, const std::string& bytes) {
        const std::string length = Be32(static_cast<uint32_t>(bytes.size()));
        return std::string("\x80") + type + std::string(length.rbegin(), length.rend()) + bytes;
    };
    return segment('\1', clear) + segment('\2', secret.substr(0, 100)) + segment('\2', secret.substr(100)) +
        segment('\1', zeros) + "\x80\3";
}

// A Type 1 program whose code 1 shows a glyph of this charstring; `skip` random bytes before each, -1: they are
// not enciphered.
inline std::string Type1Of(const std::vector<int>& glyph, const std::vector<std::vector<int>>& subrs, int skip) {
    const auto item = [&](const std::string& head, const std::vector<int>& items) {
        const std::string code = Charstring(items), bytes = skip < 0 ? code : Encrypted(code, 4330, skip);
        return head + " " + std::to_string(bytes.size()) + " RD " + bytes + " NP\n";
    };
    std::string hidden = "/lenIV " + std::to_string(skip) + " def /Subrs " + std::to_string(subrs.size()) + " array\n";
    for (size_t i = 0; i < subrs.size(); i++) hidden += item("dup " + std::to_string(i), subrs[i]);
    hidden += "/CharStrings 1 dict dup begin\n" + item("/g", glyph) + "end\n";
    return "%!\n/Encoding 256 array\ndup 1 /g put\nreadonly def\neexec\n" + Encrypted(hidden, 55665);
}

// A CFF INDEX.
inline std::string CffIndex(const std::vector<std::string>& items) {
    std::string out = Be16(static_cast<int>(items.size())), body;
    if (items.empty()) return out;
    out += '\4';
    for (const std::string& item : items) {
        out += Be32(static_cast<uint32_t>(body.size() + 1));
        body += item;
    }
    return out + Be32(static_cast<uint32_t>(body.size() + 1)) + body;
}

// A bare CFF whose `glyphs`, the first of them .notdef, call subroutines: glyph i is the standard string i
// (1 space, 2 exclam ...), so code 31 + i of the Standard encoding.
inline std::string CffOfSubroutines(const std::vector<std::string>& glyphs, const std::vector<std::string>& global,
                                    const std::vector<std::string>& local) {
    const auto number = [](size_t v) { return "\x1D" + Be32(static_cast<uint32_t>(v)); };
    const std::string charstrings = CffIndex(glyphs), privateDict = number(6) + "\x13";
    const std::string start = std::string("\1\0\4\4", 4) + CffIndex({"X"}), after = CffIndex({}) + CffIndex(global);
    const size_t at = start.size() + CffIndex({std::string(17, ' ')}).size() + after.size();
    const std::string top = number(at) + "\x11" + number(privateDict.size()) + number(at + charstrings.size()) + "\x12";
    return start + CffIndex({top}) + after + charstrings + privateDict + CffIndex(local);
}

} // namespace rgui::fonttest
