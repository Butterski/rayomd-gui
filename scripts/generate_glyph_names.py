#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Writes src/pdf/glyph_names.inc: the glyph names of simple PDF fonts, for src/pdf/encodings.cpp.

Names are numbered by their place in one sorted list, 0 being no name. The list holds what an encoding, the CFF
standard strings and the Macintosh glyph order name, the Adobe Glyph List for New Fonts, and the "afii"
names of the Adobe Glyph List (Cyrillic, Hebrew and Arabic). Tables:
  kNameText, kNameStarts    the names, one after the other, and where each begins
  kNameCodePoints           their code points, 0 where the lists have none or several
  kEncodings                the names of the codes in the encodings of ISO 32000-1 annex D
  kMacGlyphOrder            the names of a TrueType 'post' table's first 258 glyph names
  kCffStandardStrings       Adobe Technical Note #5176, appendix A
  kTextWidthNames, kTextWidths, kSymbolWidths, kDingbatsWidths
                            advances of the standard 14 fonts that are not Courier (Adobe's Core 14 metrics)

Usage: scripts/generate_glyph_names.py [--sources DIR]
Without --sources the files are downloaded from the commits below. Written after RayoPDF's
tools/gen_text_tables.py, which has the same authors.
"""

import argparse
import hashlib
import pathlib
import re
import urllib.request

AGL = "4036a9ca80a62f64f9de4f7321a9a045ad0ecfd6"
PDFJS = "2b183c9754b421cd0bff36e25206db02b903bdf3"
SOURCES = {
    "aglfn.txt": f"https://raw.githubusercontent.com/adobe-type-tools/agl-aglfn/{AGL}/aglfn.txt",
    "glyphlist.txt": f"https://raw.githubusercontent.com/adobe-type-tools/agl-aglfn/{AGL}/glyphlist.txt",
    "zapfdingbats.txt": f"https://raw.githubusercontent.com/adobe-type-tools/agl-aglfn/{AGL}/zapfdingbats.txt",
    "encodings.js": f"https://raw.githubusercontent.com/mozilla/pdf.js/{PDFJS}/src/core/encodings.js",
    "metrics.js": f"https://raw.githubusercontent.com/mozilla/pdf.js/{PDFJS}/src/core/metrics.js",
    "cff_parser.js": f"https://raw.githubusercontent.com/mozilla/pdf.js/{PDFJS}/src/core/cff_parser.js",
    "fonts_utils.js": f"https://raw.githubusercontent.com/mozilla/pdf.js/{PDFJS}/src/core/fonts_utils.js",
}
# In the order of encodings.h's BaseEncoding.
ENCODINGS = ["StandardEncoding", "MacRomanEncoding", "WinAnsiEncoding", "MacExpertEncoding", "SymbolSetEncoding",
             "ZapfDingbatsEncoding"]
# The columns of kTextWidths, as encodings.cpp's StandardWidths picks them.
TEXT_FONTS = ["Helvetica", "Helvetica-Bold", "Times-Roman", "Times-Bold", "Times-Italic", "Times-BoldItalic"]
# Symbol's names whose code points in the Adobe Glyph List are of Adobe's own private use.
UNICODE = {
    "apple": 0xF8FF, "registersans": 0xAE, "copyrightsans": 0xA9, "trademarksans": 0x2122, "registerserif": 0xAE,
    "copyrightserif": 0xA9, "trademarkserif": 0x2122, "radicalex": 0x203E, "arrowvertex": 0x23D0, "arrowhorizex": 0x23AF,
    "parenlefttp": 0x239B, "parenleftex": 0x239C, "parenleftbt": 0x239D, "parenrighttp": 0x239E, "parenrightex": 0x239F,
    "parenrightbt": 0x23A0, "bracketlefttp": 0x23A1, "bracketleftex": 0x23A2, "bracketleftbt": 0x23A3,
    "bracketrighttp": 0x23A4, "bracketrightex": 0x23A5, "bracketrightbt": 0x23A6, "bracelefttp": 0x23A7,
    "braceleftmid": 0x23A8, "braceleftbt": 0x23A9, "braceex": 0x23AA, "bracerighttp": 0x23AB, "bracerightmid": 0x23AC,
    "bracerightbt": 0x23AD, "integralex": 0x23AE,
}
OUTPUT = pathlib.Path(__file__).resolve().parent.parent / "src" / "pdf" / "glyph_names.inc"


def read(name, folder):
    if folder:
        return (pathlib.Path(folder) / name).read_bytes()
    with urllib.request.urlopen(SOURCES[name], timeout=60) as response:
        return response.read()


def js_strings(text, name, count):
    body = re.search(r"const " + name + r" = \[(.*?)\];", text, re.S).group(1)
    strings = re.findall(r'"([^"]*)"', re.sub(r"//[^\n]*", "", body))
    if len(strings) != count:
        raise SystemExit(f"{name} has {len(strings)} entries, not {count}")
    return strings


def glyph_list(text):
    out = {}
    for line in text.splitlines():
        if line and not line.startswith("#"):
            name, values = line.split(";")
            out[name] = [int(v, 16) for v in values.split()]
    return out


def widths_of(text, font):
    key = r"\." + font if font.isalpha() else r'\["' + font + r'"\]'
    body = re.search(r"\n  t" + key + r" = getLookupTableFactory\(function \(t\) \{(.*?)\n  \}\);", text, re.S).group(1)
    return {a or b: int(w) for a, b, w in re.findall(r't(?:\.(\w+)|\["([^"]+)"\]) = (\d+);', body)}


def rows(values):
    lines, line = [], "   "
    for value in values:
        item = f" {value},"
        if len(line) + len(item) > 118:
            lines.append(line)
            line = "   "
        line += item
    return "\n".join(lines + [line])


def table(name, values, comment):
    return [f"// {comment}", f"constexpr uint16_t {name}[{len(values)}] = {{", rows(values), "};", ""]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--sources", help="a folder with the source files, in place of downloading them")
    folder = parser.parse_args().sources
    raw = {name: read(name, folder) for name in SOURCES}
    text = {name: data.decode("utf-8") for name, data in raw.items()}

    encodings = [js_strings(text["encodings.js"], name, 256) for name in ENCODINGS]
    strings = js_strings(text["cff_parser.js"], "CFFStandardStrings", 391)
    order = js_strings(text["fonts_utils.js"], "MacStandardGlyphOrdering", 258)
    unicode = glyph_list(text["glyphlist.txt"])
    dingbats = glyph_list(text["zapfdingbats.txt"])
    new_fonts = {line.split(";")[1] for line in text["aglfn.txt"].splitlines() if line and not line.startswith("#")}

    names = set(strings) | set(order) | new_fonts | {name for name in unicode if name.startswith("afii")}
    for encoding in encodings:
        names.update(encoding)
    names = [""] + sorted(names - {"", ".notdef"}, key=lambda name: name.encode())
    number = {name: i for i, name in enumerate(names)}
    number[".notdef"] = 0

    def code_point(name):
        if name in UNICODE:
            return UNICODE[name]
        values = unicode.get(name) or dingbats.get(name) or []
        return values[0] if len(values) == 1 else 0

    starts, at = [], 0
    for name in names:
        starts.append(at)
        at += len(name)
    starts.append(at)
    if at > 0xFFFF:
        raise SystemExit("the names pass 64 KB")

    out = ["// SPDX-License-Identifier: Apache-2.0",
           "// Generated by scripts/generate_glyph_names.py, which says what the tables are; do not edit.",
           "// Sources (NOTICE has their licences), with the SHA-256 of each file:"]
    out += [f"//   {url.split('githubusercontent.com/')[1]}\n//     {hashlib.sha256(raw[name]).hexdigest()}"
            for name, url in SOURCES.items()]
    out += ["", f"constexpr uint16_t kNameCount = {len(names)};", "", "constexpr char kNameText[] ="]
    joined = "".join(names)
    lines = [f'    "{joined[i:i + 112]}"' for i in range(0, len(joined), 112)]
    out += lines[:-1] + [lines[-1] + ";", ""]
    out += table("kNameStarts", starts, "Name i is kNameText's [kNameStarts[i], kNameStarts[i + 1]).")
    out += table("kNameCodePoints", [f"0x{code_point(name):X}" for name in names], "Code points by name.")
    out += [f"// Names by code: {', '.join(ENCODINGS)}.", f"constexpr uint16_t kEncodings[{len(ENCODINGS)}][256] = {{"]
    for encoding in encodings:
        out += ["    {", rows([number[name] for name in encoding]), "    },"]
    out += ["};", ""]
    out += table("kMacGlyphOrder", [number[name] for name in order], "Names by index of a 'post' table.")
    out += table("kCffStandardStrings", [number[name] for name in strings], "Names by SID.")

    shown = sorted({number[name] for encoding in encodings[:3] for name in encoding} - {0})
    fonts = [widths_of(text["metrics.js"], font) for font in TEXT_FONTS]
    out += table("kTextWidthNames", shown, "The names the text fonts have widths of: those of the first three encodings.")
    out += [f"// Their widths in {', '.join(TEXT_FONTS)}.",
            f"constexpr uint16_t kTextWidths[{len(fonts)}][{len(shown)}] = {{"]
    for font in fonts:
        out += ["    {", rows([font.get(names[i], 0) for i in shown]), "    },"]
    out += ["};", ""]
    for encoding, font, label in ((4, "Symbol", "kSymbolWidths"), (5, "ZapfDingbats", "kDingbatsWidths")):
        widths = widths_of(text["metrics.js"], font)
        out += table(label, [widths.get(name, 0) for name in encodings[encoding]],
                     f"{font}'s widths by code of its encoding.")
    OUTPUT.write_text("\n".join(out[:-1]) + "\n", encoding="utf-8", newline="\n")
    print(f"{len(names)} names, {at} bytes; {len(shown)} text widths")


if __name__ == "__main__":
    main()
