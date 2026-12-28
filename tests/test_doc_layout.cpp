// SPDX-License-Identifier: Apache-2.0
#include "core/epub.h"
#include "doc/epub_reader.h"
#include "doc/fonts.h"
#include "doc/layout.h"
#include "emoji_font.h"
#include "runner.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace rgui;

namespace {

const text::FontIndex& Index() {
    static text::FontIndex index;
    return index;
}

doc::Package PackageOf(const std::string& markdown) {
    TinyPdf::PdfOptions options;
    options.sourcePath = std::string(rgui::test::SourceDir()) + "/test.md";
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    CHECK(TinyPdf::Internal::BuildEpubEntries(markdown, options, entries).Ok());
    doc::Package package;
    for (auto& entry : entries) package.Add(entry.name, std::make_shared<const std::string>(entry.Bytes()));
    return package;
}
// A book of one chapter with `body` in `css`.
doc::Package Chapter(const std::string& body, const std::string& css) {
    doc::Package package;
    const auto add = [&](const char* name, std::string text) { package.Add(name, std::make_shared<const std::string>(std::move(text))); };
    add("META-INF/container.xml", "<container><rootfiles><rootfile full-path=\"p.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>");
    add("p.opf", "<package><manifest><item id=\"c\" href=\"c.xhtml\" media-type=\"application/xhtml+xml\"/></manifest><spine><itemref idref=\"c\"/></spine></package>");
    add("c.xhtml", "<html><head><style>" + css + "</style></head><body>" + body + "</body></html>");
    return package;
}

// A book as the EPUB view lays it out, in a sheet `width` wide.
std::shared_ptr<const doc::Layout> SheetsOf(doc::Package package, float width = 552, doc::FontLibrary* library = nullptr) {
    doc::EpubReader reader;
    static doc::FontLibrary fonts(Index());
    doc::Layouter layouter(library ? *library : fonts);
    doc::LayoutParams params;
    params.sheetWidth = width;
    const auto layout = layouter.LayOut(reader.Read(package, false, nullptr), params);
    CHECK(layout != nullptr);
    return layout ? layout : std::make_shared<const doc::Layout>();
}
std::shared_ptr<const doc::Layout> SheetsOf(const std::string& markdown, float width = 552) { return SheetsOf(PackageOf(markdown), width); }
std::string TextOf(const doc::ChunkLayout& part, const doc::Line& line) { return part.chunk->text.substr(line.begin, line.end - line.begin); }

} // namespace

RGUI_TEST("doc.fonts.typefaces") {
    doc::FontLibrary library(Index());
    const doc::Typeface& arial = library.Get("Arial", false, false);
    CHECK(&arial == &library.Get("Arial", false, false));
    CHECK(&arial != &library.Get("Arial", true, false));
    CHECK(arial.First().Ascent() > 0.5f && arial.First().Ascent() < 1.5f);
    // Every text shows something: letters a font has, others a stand-in or a box of some width.
    for (const uint32_t cp : {uint32_t{'a'}, uint32_t{0x17C}, uint32_t{0x4E2D}, uint32_t{0x2192}, uint32_t{0x1F600}, uint32_t{0x10FFFD}}) {
        const doc::Glyph& glyph = arial.Find(cp);
        CHECK(glyph.advance > 0 && glyph.advance < 3);
        arial.FaceAt(glyph.face);
    }
    if (arial.Find('a').id == 0) {
        std::printf("skip doc.fonts.typefaces: no fonts installed\n");
        return;
    }
    CHECK_NEAR(arial.Find(0x200B).advance, 0, 0);
    CHECK_NEAR(arial.Find('\t').advance, 0, 0);
    // Monospace: one advance.
    const doc::Typeface& mono = library.Get("Courier New,monospace", false, false);
    CHECK_NEAR(mono.Find('i').advance, mono.Find('W').advance, 1e-6);
    // A slanted face of the same metrics where the family has no italic one, another glyph source.
    const doc::Typeface& italic = library.Get("Arial", false, true);
    CHECK(italic.First().SourceId() != arial.First().SourceId());
}

RGUI_TEST("doc.fonts.threads") {
    doc::FontLibrary library(Index());
    std::vector<std::thread> threads;
    std::vector<float> widths(4);
    for (size_t t = 0; t < widths.size(); t++) {
        threads.emplace_back([&library, &widths, t] {
            for (const char* family : {"Arial", "Times New Roman", "Courier New"}) {
                for (int style = 0; style < 4; style++) {
                    const doc::Typeface& face = library.Get(family, (style & 1) != 0, (style & 2) != 0);
                    for (uint32_t cp = 0x20; cp < 0x3000; cp += 7) widths[t] += face.Find(cp).advance;
                }
            }
        });
    }
    for (std::thread& thread : threads) thread.join();
    for (const float width : widths) CHECK_EQ(width, widths[0]);
}

RGUI_TEST("doc.layout.boxes_in_boxes") {
    // What a box draws lies under what the boxes in it draw: a changed line's tint is on the code's fill.
    const auto layout = SheetsOf("```diff\n x\n+y\n-z\n```\n\n> a\n>\n> ```\n> b\n> ```\n");
    const std::vector<doc::Rect>& rects = layout->rects;
    CHECK_EQ(rects.size(), 6u);
    if (rects.size() != 6) return;
    CHECK_EQ(rects[0].color, 0xFFF2F2EDu);
    CHECK_EQ(rects[1].color, 0xFFDAFBE1u);
    CHECK_EQ(rects[2].color, 0xFFFFEBE9u);
    CHECK_NEAR(rects[1].w, rects[0].w, 1e-3);   // from edge to edge
    CHECK_EQ(rects[3].color, 0xFFF0F2F5u);
    CHECK_EQ(rects[5].color, 0xFFF2F2EDu);
    // In a cell as well: an HTML table's cell with a quote around code.
    const auto cell = SheetsOf(Chapter("<table><tr><td><blockquote><p>a</p><pre class=\"c\">b</pre></blockquote></td></tr></table>", "blockquote{background:#111111} .c{background:#222222}"));
    std::vector<doc::Color> fills;
    for (const auto& part : cell->parts) {
        for (const doc::Rect& rect : part->rects) fills.push_back(rect.color);
    }
    CHECK(fills == std::vector<doc::Color>({0xFF111111u, 0xFF222222u}));
}

RGUI_TEST("doc.layout.items_by_line") {
    // Boxes and breaks stand in the order of lines too, which places in the text are found by.
    const auto layout = SheetsOf("a\n\nb\n\n> c\n\nd\n\n> e\n>\n> > f\n\n```\ng\n```\n\nh\n");
    for (const auto& part : layout->parts) {
        uint32_t line = 0;
        for (const doc::Item& item : part->items) {
            CHECK_EQ(item.lineBegin, line);
            line = item.lineEnd;
        }
        CHECK_EQ(line, part->lines.size());
    }
}

RGUI_TEST("doc.layout.picture_sizes") {
    const auto layout = SheetsOf("<img src=\"assets/rayomd.png\" width=\"30%\">\n\n<img src=\"assets/rayomd.png\" width=\"40\" height=\"80\">\n");
    const std::vector<doc::Span>& spans = layout->parts[0]->spans;
    CHECK_EQ(spans.size(), 2u);
    if (spans.size() != 2) return;
    CHECK_NEAR(spans[0].width, 480 * 0.3, 1e-2);
    CHECK_NEAR(spans[0].x, 480 * 0.35, 1e-2);
    CHECK_NEAR(spans[1].width, 30, 1e-2);
    CHECK_NEAR(spans[1].size, 60, 1e-2);
}

RGUI_TEST("doc.layout.epub_lines") {
    if (doc::FontLibrary(Index()).Get("Arial", false, false).Find('a').id == 0) return;   // no fonts here
    // A task's box hangs in the indent, its text is where the next line's is.
    const auto tasks = SheetsOf("- [ ] word word word word word word word word word word word word word word word word word word word word word word word\n");
    const doc::ChunkLayout& part = *tasks->parts[0];
    CHECK_EQ(part.lines.size(), 2u);
    if (part.lines.size() == 2) {
        const doc::Span& box = part.spans[part.lines[0].spanBegin];
        CHECK_NEAR(box.width, 0, 1e-3);
        CHECK_NEAR(part.spans[part.lines[0].spanBegin + 1].x, part.lines[1].x, 1e-3);
    }
    // No line ends in short code, but in code longer than the line.
    std::string text;
    for (int i = 0; i < 40; i++) text += "`ab-cd` ";
    const auto code = SheetsOf(text + "\n", 300);
    CHECK(code->parts[0]->lines.size() > 4);
    for (const doc::Line& line : code->parts[0]->lines) CHECK_EQ(TextOf(*code->parts[0], line).substr(0, 5), "ab-cd");
    const auto narrow = SheetsOf("`ab-cd`\n", 120);
    CHECK_EQ(narrow->parts[0]->lines.size(), 1u);
    CHECK_EQ(SheetsOf("`abc-def-gh`\n", 72 + 40)->parts[0]->lines.size(), 2u);
    // Six columns of long words on one page: smaller, and none past its edge.
    std::string row = "|";
    for (int i = 0; i < 6; i++) row += "wwwwwwwwwwwwwwwwwwww|";
    const auto table = SheetsOf(row + "\n|-|-|-|-|-|-|\n" + row + "\n");
    for (const doc::Span& span : table->parts[0]->spans) CHECK(span.x + span.width <= 480.1f);
}

RGUI_TEST("doc.layout.from_right") {
    if (doc::FontLibrary(Index()).Get("Arial", false, false).Find('a').id == 0) return;   // no fonts here
    // A Persian document: "salam 12 abc (la)" and a list, a quote and a table.
    const std::string persian = "\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85 12 abc (\xD9\x84\xD8\xA7)";
    const auto layout = SheetsOf("---\nlang: fa\n---\n" + persian + "\n\n- " + persian + "\n\n> " + persian + "\n\n| " + persian + " | b |\n|---|---|\n| c | d |\n\nabc \xD7\x90\xD7\x91\xD7\x92 def\n");
    const doc::ChunkLayout& part = *layout->parts[0];
    const doc::Line& line = part.lines[0];
    CHECK(line.mixed);
    // From the left: "(la)" in one stretch, then the words in the other order; a number and a Latin word from the left.
    std::string seen;
    float x = part.spans[line.spanBegin].x;
    for (uint32_t i = line.spanBegin; i < line.spanEnd; i++) {
        const doc::Span& span = part.spans[i];
        CHECK_NEAR(span.x, x, 1e-2);
        x += span.width;
        seen += span.fromRight ? "<" : ">";
        seen += part.chunk->text.substr(span.begin, span.end - span.begin);
    }
    CHECK_NEAR(x, 480, 1e-2);   // at the right edge
    CHECK_EQ(seen, "< (\xD9\x84\xD8\xA7)>abc< >12<\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85 ");
    // Letters join: "sin" begins, "lam" and "alef" are one, "mim" is alone; a bracket turns.
    std::string shown;
    for (uint32_t i = line.spanBegin; i < line.spanEnd; i++) {
        const doc::Span& span = part.spans[i];
        if (!span.fromRight) continue;
        doc::Walk(part, span, layout->FaceOf(span), [&](uint32_t, uint32_t, uint32_t cp, float) {
            char number[12];
            std::snprintf(number, sizeof number, "%X ", static_cast<unsigned>(cp));
            shown += number;
            return true;
        });
    }
    CHECK_EQ(shown, "20 29 FEFB 200B 28 20 FEB3 FEFC 200B FEE1 20 ");
    // Places in the text and on the line, there and back; where two stretches meet, one place has two.
    size_t back = 0;
    for (const doc::Line& each : part.lines) {
        for (uint32_t at = each.begin; at < each.end; at++) {
            if ((part.chunk->text[at] & 0xC0) == 0x80) continue;
            const float place = doc::XOf(*layout, part, each, at);
            CHECK(place >= each.x - 0.1f && place <= each.x + each.width + 0.1f);
            const uint32_t found = doc::PositionAt(*layout, part, each, place);
            CHECK(std::abs(doc::XOf(*layout, part, each, found) - place) < 14);
            back += found == at;
        }
    }
    CHECK(back > 60);
    // All of a line selected is one stretch, a part of it across a turn two.
    std::vector<std::pair<float, float>> stretches;
    doc::Stretches(*layout, part, line, line.begin, line.end, stretches);
    CHECK_EQ(stretches.size(), 1u);
    doc::Stretches(*layout, part, line, line.begin + 9, line.begin + 13, stretches);   // "12 a"
    CHECK_EQ(stretches.size(), 2u);
    // The item's text ends an indent before the right edge, the quote's bar is there, the first column too.
    const doc::Styles& styles = *layout->flow->styles;
    CHECK_NEAR(styles.paragraphs[part.chunk->paragraphs[1].style].right, 30, 1e-3);
    CHECK_NEAR(part.lines[1].x + part.lines[1].width, 450, 1e-2);
    CHECK_EQ(part.chunk->boxes.size(), 1u);
    CHECK(part.chunk->boxes[0].borders.right.width > 0 && part.chunk->boxes[0].borders.left.width == 0);
    CHECK(part.chunk->tables[0].fromRight);
    CHECK(part.lines[3].x > part.lines[4].x);
    // A paragraph from the left in it, with a word that is not.
    const doc::Line& english = part.lines.back();
    CHECK_NEAR(part.spans[english.spanBegin].x, 0, 1e-3);
    CHECK_EQ(english.spanEnd - english.spanBegin, 3u);
}

RGUI_TEST("doc.layout.from_right_tables_and_tabs") {
    // As many edges as from the left, and at the mirrored places.
    const std::string rows = "<tr><th>a</th><th>b</th><th>c</th></tr><tr><td>d</td><td>e</td><td>f</td></tr>";
    const std::string css = "table{border-collapse:collapse} td,th{border:1pt solid red;padding:2pt;text-align:left}";
    const auto left = SheetsOf(Chapter("<table>" + rows + "</table>", css)), right = SheetsOf(Chapter("<table dir=\"rtl\">" + rows + "</table>", css));
    std::vector<std::pair<float, float>> edges[2];
    for (int side = 0; side < 2; side++) {
        for (const doc::Rect& rect : (side == 0 ? left : right)->parts[0]->rects) {
            edges[side].emplace_back(side == 0 ? rect.x : 480 - rect.x - rect.w, rect.y);
        }
        std::sort(edges[side].begin(), edges[side].end());
    }
    CHECK_EQ(edges[0].size(), edges[1].size());
    CHECK(edges[0].size() >= 8 + 6);   // four edges down and three across a row, and the table's lower
    for (size_t i = 0; i < std::min(edges[0].size(), edges[1].size()); i++) {
        CHECK_NEAR(edges[0][i].first, edges[1][i].first, 0.02);
        CHECK_NEAR(edges[0][i].second, edges[1][i].second, 0.02);
    }
    // Columns set by tabs stay in their order in a paragraph from the left, whatever is in them.
    const auto tabs = SheetsOf(Chapter("<pre>\xD7\xA9\xD7\x9D\t\xD7\x92\xD7\x99\xD7\x9C\t\xD7\xA2\xD7\x99\xD7\xA8</pre>", ""));
    const doc::ChunkLayout& part = *tabs->parts[0];
    uint32_t at = 0;
    for (const doc::Span& span : part.spans) {
        CHECK_EQ(span.begin, at);
        at = span.end;
    }
    CHECK_EQ(part.spans.size(), 5u);
    // A ligature takes two letters of one style; of two styles each shows its own, the second at the left.
    if (Index().Find("DejaVu Sans", 400, false) == nullptr) return;   // which has their forms
    const auto shown = [](const std::string& body) { return SheetsOf(Chapter(body, ""))->parts[0]->shown; };
    CHECK_EQ(shown("<p>\xD9\x84\xD8\xA7</p>"), "\xEF\xBB\xBB\xE2\x80\x8B");
    CHECK_EQ(shown("<p>\xD9\x84<b>\xD8\xA7</b></p>"), "\xEF\xBA\x8E\xEF\xBB\x9F");
}

// Emoji shown as pictures: noted with the font's advance, whole in a line, one step for whoever walks a line, in tables whose
// columns are measured first and in text from the right too; without the switch the layout knows none.
RGUI_TEST("doc.layout.emoji") {
    const test::UseEmojiFont font(test::UseEmojiFont::Kind::Layers);
    doc::FontLibrary fonts(Index());
    if (fonts.Get("Arial", false, false).Find('a').id == 0) {
        std::printf("skip doc.layout.emoji: no fonts installed\n");
        return;
    }
    const std::string coder = test::kCoder, thumb = test::kThumb, keycap = test::kKeycap;
    std::string markdown = "Text " + coder + " and " + keycap + " and " + test::kLacking + ".\n\n| a | b |\n|---|---|\n| " + coder + " x | " + thumb + " |\n\n";
    for (int i = 0; i < 40; i++) markdown += coder;
    markdown += "\n\n\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D " + coder + " \xD7\xA2\xD7\x95\xD7\x9C\xD7\x9D\n";
    CHECK_EQ(SheetsOf(PackageOf(markdown), 300, &fonts)->parts[0]->emoji.size(), size_t(0));
    fonts.SetEmoji(true);
    const auto layout = SheetsOf(PackageOf(markdown), 300, &fonts);
    CHECK(layout->emoji);
    size_t emoji = 0, walked = 0, places = 0;
    for (const auto& part : layout->parts) {
        const std::string_view text = part->chunk->text;
        uint32_t last = 0;
        for (const doc::PlacedEmoji& e : part->emoji) {
            CHECK(e.begin >= last);
            last = e.end;
            const std::string_view shown = text.substr(e.begin, e.end - e.begin);
            CHECK_NEAR(e.advance, shown == thumb ? 2.4 : 1.2, 1e-6);
            CHECK(shown == coder || shown == thumb || shown == keycap);
            emoji++;
        }
        for (const doc::Line& line : part->lines) {
            for (const uint32_t at : {line.begin, line.end}) {
                const doc::PlacedEmoji* const around = part->EmojiAt(at);
                CHECK(!around || around->begin == at);
            }
            for (uint32_t i = line.spanBegin; i < line.spanEnd; i++) {
                const doc::Span& span = part->spans[i];
                if (span.object != doc::kNone) continue;
                float width = 0;
                doc::Walk(*part, span, layout->FaceOf(span), [&](uint32_t at, uint32_t length, uint32_t cp, float advance) {
                    width += advance;
                    if (cp != doc::kPicture) return true;
                    walked++;
                    const doc::PlacedEmoji* const e = part->EmojiAt(at);
                    CHECK(e && e->begin == at && e->end == at + length);
                    // A point on it is the place before or behind it.
                    const float a = doc::XOf(*layout, *part, line, at), b = doc::XOf(*layout, *part, line, at + length);
                    if (!line.mixed) {
                        places++;
                        CHECK_NEAR(b - a, e->advance * span.size, 0.01);
                        CHECK_EQ(doc::PositionAt(*layout, *part, line, a + (b - a) * 0.3f), at);
                        CHECK_EQ(doc::PositionAt(*layout, *part, line, a + (b - a) * 0.7f), at + length);
                    }
                    return true;
                });
                CHECK_NEAR(width, span.width, 0.05);
            }
        }
    }
    CHECK_EQ(emoji, size_t(45));
    CHECK_EQ(walked, emoji);
    CHECK_EQ(places, emoji - 1);
}
