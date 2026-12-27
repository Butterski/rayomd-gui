// SPDX-License-Identifier: Apache-2.0
#include "doc/epub_reader.h"
#include "doc_testing.h"
#include "runner.h"

#include "core/epub.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using namespace rgui::doc;
using rgui::test::CheckFlow;
using rgui::test::DumpFlow;

namespace {

using Parts = std::vector<std::pair<std::string, std::string>>;

Package PackageOf(const Parts& parts) {
    Package package;
    for (const auto& part : parts) package.Add(part.first, std::make_shared<const std::string>(part.second));
    return package;
}

constexpr char kContainer[] =
    "<container><rootfiles><rootfile full-path=\"O/p.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>";

// A book of `chapters`, "c1.xhtml", ..., each a <body>'s content, with `css` as their style sheet.
Parts BookOf(const std::vector<std::string>& chapters, const std::string& css = {}, const std::string& more = {}) {
    Parts parts = {{"META-INF/container.xml", kContainer}, {"O/style.css", css}};
    std::string manifest, spine;
    for (size_t i = 1; i <= chapters.size(); i++) {
        const std::string name = "c" + std::to_string(i);
        manifest += "<item id=\"" + name + "\" href=\"" + name + ".xhtml\" media-type=\"application/xhtml+xml\"/>";
        spine += "<itemref idref=\"" + name + "\"/>";
        parts.push_back({"O/" + name + ".xhtml", "<?xml version=\"1.0\"?><!DOCTYPE html><html xmlns=\"http://www.w3.org/1999/xhtml\"><head>"
                                                 "<title>t</title><link rel=\"stylesheet\" href=\"style.css\"/></head><body>" +
                                                     chapters[i - 1] + "</body></html>"});
    }
    parts.push_back({"O/p.opf", "<package><metadata><dc:title>A &amp; B</dc:title></metadata><manifest>" + manifest + more +
                                    "</manifest><spine>" + spine + "</spine></package>"});
    return parts;
}

std::shared_ptr<const Flow> ReadParts(const Parts& parts, bool notes = false) {
    Package package = PackageOf(parts);
    EpubReader reader;
    std::string error;
    std::shared_ptr<const Flow> flow = reader.Read(package, notes, &error);
    if (!flow) {
        rgui::test::Fail(__FILE__, __LINE__, "not read: " + error);
        return std::make_shared<const Flow>();
    }
    CHECK_EQ(CheckFlow(*flow), "");
    return flow;
}

// A flow's blocks as a line of text: "p(...)", "h2(...)", "quote[...]", "table[row(cell|cell) ...]"; bold *b*, italic /i/,
// underlined _u_, struck -s-, code `c`, marked =m=, super- and subscripts ^s^ and ,s,; "\n" for line breaks.
struct Outline {
    const Flow& flow;
    const Chunk& chunk;
    std::string out;

    std::string Of(uint32_t begin, uint32_t end) {
        for (uint32_t i = begin; i < end; i = chunk.nodes[i].end) {
            const Node& node = chunk.nodes[i];
            if (i != begin) out += ' ';
            switch (node.kind) {
            case Node::Kind::Paragraph: Add(chunk.paragraphs[node.index]); break;
            case Node::Kind::Box: {
                const Box& box = chunk.boxes[node.index];
                if (box.role == Role::Rule) {
                    out += "rule";
                    break;
                }
                out += box.alert ? "alert" + std::to_string(box.alert) : box.role == Role::Quote ? "quote" : box.role == Role::Code ? "pre" : "box";
                out += '[';
                Of(i + 1, node.end);
                out += ']';
                break;
            }
            case Node::Kind::Table:
                out += "table[";
                Of(i + 1, node.end);
                out += ']';
                break;
            case Node::Kind::Row:
                out += chunk.rows[node.index].header ? "head(" : "row(";
                for (uint32_t c = i + 1; c < node.end; c = chunk.nodes[c].end) {
                    const Cell& cell = chunk.cells[chunk.nodes[c].index];
                    if (c != i + 1) out += '|';
                    if (cell.span > 1) out += "+" + std::to_string(cell.span);
                    if (cell.merged) out += "^";
                    Of(c + 1, chunk.nodes[c].end);
                }
                out += ')';
                break;
            default: out += "?"; break;
            }
        }
        return out;
    }

    void Add(const Paragraph& p) {
        const ParagraphStyle& style = flow.styles->paragraphs[p.style];
        out += style.role == Role::Heading ? "h" + std::to_string(style.level) : style.role == Role::Code ? "code" : "p";
        if (p.list != kNone && p.item) {
            const ListLevel& level = chunk.lists[p.list].levels[p.listLevel];
            out += "{" + (level.ordered ? std::to_string(level.start) + (chunk.lists[p.list].restart[p.listLevel] ? "!" : "") : level.text) + "}";
        } else if (p.list != kNone) {
            out += "{-}";
        }
        out += '(';
        uint32_t link = kNone;
        for (uint32_t r = p.runBegin; r < p.runEnd; r++) {
            const Run& run = chunk.runs[r];
            if (run.link != link) {
                if (link != kNone) out += ">";
                if (run.link != kNone) out += "<" + std::string(chunk.Text(chunk.links[run.link].begin, chunk.links[run.link].end)) + ":";
                link = run.link;
            }
            if (run.kind == Run::Kind::Object) {
                const Object& object = chunk.objects[run.object];
                const std::string text(chunk.Text(object.textBegin, object.textEnd));
                if (object.kind == ObjectKind::NoteMark) out += "{note " + std::to_string(object.id) + "}";
                else out += (object.display ? "{{" : "{") + (object.media == kNone ? "-" : flow.media[object.media].name) + " " + text + (object.display ? "}}" : "}");
                continue;
            }
            const CharStyle& s = flow.styles->chars[run.style];
            std::string marks;
            if (s.bold && style.role != Role::Heading) marks += '*';
            if (s.italic) marks += '/';
            if (s.underline && run.link == kNone) marks += '_';
            if (s.strike) marks += '-';
            if (s.code) marks += '`';
            if (s.mark) marks += '=';
            if (s.script != 0) marks += s.script > 0 ? '^' : ',';
            if (run.kind != Run::Kind::Text) marks.clear();
            out += marks;
            out += chunk.Text(run.begin, run.end);
            out.append(marks.rbegin(), marks.rend());
        }
        if (link != kNone) out += ">";
        out += ')';
    }
};

std::string OutlineOf(const Flow& flow, const Chunk& chunk) {
    return Outline{flow, chunk, {}}.Of(0, static_cast<uint32_t>(chunk.nodes.size()));
}
std::string OutlineOf(const Flow& flow) {
    std::string out;
    size_t sheet = 0;
    for (size_t i = 0; i < flow.chunks.size(); i++) {
        if (sheet < flow.sheets.size() && flow.sheets[sheet] == i) {
            if (sheet++ > 0) out += " / ";
        } else {
            out += ' ';
        }
        out += OutlineOf(flow, *flow.chunks[i]);
    }
    return out;
}

// The outline of one chapter with `body`.
std::string Shown(const std::string& body, const std::string& css = {}) { return OutlineOf(*ReadParts(BookOf({body}, css))); }

const ParagraphStyle& StyleOf(const Flow& flow, size_t paragraph) {
    return flow.styles->paragraphs[flow.chunks[0]->paragraphs[paragraph].style];
}

Parts Built(const std::string& markdown) {
    TinyPdf::PdfOptions options;
    options.sourcePath = std::string(rgui::test::SourceDir()) + "/test.md";
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    CHECK(TinyPdf::Internal::BuildEpubEntries(markdown, options, entries).Ok());
    Parts parts;
    for (const auto& entry : entries) parts.push_back({entry.name, entry.Bytes()});
    return parts;
}
std::string ShownBuilt(const std::string& markdown) { return OutlineOf(*ReadParts(Built(markdown))); }

double Milliseconds(std::chrono::steady_clock::time_point since) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
}

} // namespace

// ---- what the engine writes, by native_epub.md's table of blocks ------------------------------------------------

RGUI_TEST("doc.epub.engine_blocks") {
    CHECK_EQ(ShownBuilt("# One *two*\n\n## Two\n\nText **bold** *it* ~~no~~ `code` <u>un</u> <mark>mark</mark> x<sup>2</sup> y<sub>1</sub>.  \nNext\n"),
             "h1(One two) h2(Two) p(Text *bold* /it/ -no- `code` _un_ =mark= x^2^ y,1,.\nNext)");
    CHECK_EQ(ShownBuilt("- a\n- b\n  - c\n    - d\n- [ ] t\n- [x] u\n\n3. x\n4. y\n   1. z\n"),
             "box[p{\xE2\x80\xA2}(a) box[p{\xE2\x80\xA2}(b) box[p{\xE2\x97\xA6}(c) p{\xE2\x96\xAA}(d)]] p{}({- \xE2\x98\x90}t) p{}({- \xE2\x98\x91}u)] "
             "box[p{3}(x) box[p{3}(y) p{1}(z)]]");
    CHECK_EQ(ShownBuilt("> a\n>\n> - b\n>\n> > c\n"), "quote[p(a) p{\xE2\x80\xA2}(b) quote[p(c)]]");
    CHECK_EQ(ShownBuilt("> [!WARNING]\n> Take care\n"), "alert4[p(*Warning*) p(Take care)]");
    CHECK_EQ(ShownBuilt("```\na  b\n\n\tc\n```\n"), "pre[code(a  b\n\n\tc)]");
    CHECK_EQ(ShownBuilt("```diff\n x\n+y\n-z\n```\n"), "pre[code( x) box[code(+y)] box[code(-z)]]");
    CHECK_EQ(ShownBuilt("| a | b |\n|:-:|--:|\n| 1 | **2** |\n"), "table[head(p(*a*)|p(*b*)) row(p(1)|p(*2*))]");
    CHECK_EQ(ShownBuilt("a\n\n---\n\nb\n"), "p(a) rule p(b)");
    CHECK_EQ(ShownBuilt("x $a$ y\n\n$$\nb\n$$\n"), "p(x {- a} y) p({{- b}})");
    CHECK_EQ(ShownBuilt("x $$a$$ y\n"), "box[p(x) p({{- a}}) p(y)]");
    CHECK_EQ(ShownBuilt("a\n\n\\pagebreak\n\nb\n"), "p(a) / p(b)");
    CHECK_EQ(ShownBuilt("![alt text](assets/rayomd.png)\n"), "p({OEBPS/img/i0.png alt text})");
    CHECK_EQ(ShownBuilt("![gone](nothing.png)\n"), "p(gone)");
    CHECK_EQ(ShownBuilt("```mermaid\ngraph TD; A-->B\n```\n"), "p({OEBPS/img/d0.svg graph TD; A-->B})");
    CHECK_EQ(ShownBuilt("a[^1] b\n\n[^1]: note *text*\n"),
             "p(a<#OEBPS/c0001.xhtml#n1:^1^> b) box[p(<#OEBPS/c0001.xhtml#r1:1.> note /text/)]");
    CHECK_EQ(ShownBuilt("# A\n\n[to](#a) [out](https://x.org/?a=1&b=2)\n"),
             "h1(A) p(<#OEBPS/c0001.xhtml#h0:to> <https://x.org/?a=1&b=2:out>)");
    CHECK_EQ(ShownBuilt("a &amp; b < c\n"), "p(a & b < c)");
}

// Names, captions and references: a reference leads to what it names, in another chapter too.
RGUI_TEST("doc.epub.engine_names") {
    const auto flow = ReadParts(Built("# One {#sec:a}\n\nSee [@tbl:t; @eq:e] and @sec:b.\n\n![Words](assets/rayomd.png){#fig:x}\n\n: Cells {#tbl:t}\n\n| a |\n|---|\n| @fig:x |\n\n"
                                      "$$ x $$ {#eq:e}\n\n\\pagebreak\n\n# Two {#sec:b}\n\n@fig:x\n"));
    std::string outline = OutlineOf(*flow);
    for (size_t at = outline.find("\xC2\xA0"); at != std::string::npos; at = outline.find("\xC2\xA0")) outline.replace(at, 2, "~");
    CHECK_EQ(outline, "h1(One) p(See <#OEBPS/c0001.xhtml#a2:tbl.~1>, <#OEBPS/c0001.xhtml#a3:eq.~1> and <#OEBPS/c0002.xhtml#a4:sec.~2>.) "
                      "p({OEBPS/img/i0.png Words}) p(Figure~1: Words) p(Table~1: Cells) table[head(p(*a*)) row(p(<#OEBPS/c0001.xhtml#a1:fig.~1>))] "
                      "p({{- x \\tag{1}}}) / h1(Two) p(<#OEBPS/c0001.xhtml#a1:fig.~1>)");
    // Every link has its place.
    std::string anchors = "|";
    for (const auto& chunk : flow->chunks) {
        for (const Anchor& anchor : chunk->anchors) anchors += std::string(chunk->Text(anchor.begin, anchor.end)) + "|";
    }
    size_t links = 0;
    for (const auto& chunk : flow->chunks) {
        for (const Link& link : chunk->links) {
            links++;
            CHECK(anchors.find("|" + std::string(chunk->Text(link.begin, link.end)).substr(1) + "|") != std::string::npos);
        }
    }
    CHECK_EQ(links, 5u);
}

// What the engine's sheet says by the elements around one: of the first and last in a quote, of those after another, of
// a table by the width its words need, of a row of pictures.
RGUI_TEST("doc.epub.engine_sheet") {
    const auto quote = ReadParts(Built("> # H\n>\n> a\n>\n> b\n\n- x\n- y\n\n---\n\n## I\n"));
    CHECK_EQ(OutlineOf(*quote), "quote[h1(H) p(a) p(b)] box[p{\xE2\x80\xA2}(x) p{\xE2\x80\xA2}(y)] rule h2(I)");
    CHECK_NEAR(StyleOf(*quote, 0).before, 0, 1e-6);
    CHECK_NEAR(StyleOf(*quote, 1).after, 9, 1e-4);
    CHECK_NEAR(StyleOf(*quote, 2).after, 0, 1e-6);
    CHECK_NEAR(StyleOf(*quote, 3).before, 0, 1e-6);
    CHECK_NEAR(StyleOf(*quote, 4).before, 2.4, 1e-4);
    CHECK_NEAR(StyleOf(*quote, 5).before, 0, 1e-6);
    // Formulas by their labels, as large as the text they are in; those of before 6.1 by their pictures' texts.
    CHECK_EQ(Shown("<p>a <svg class=\"mi w\" aria-label=\"x &lt; 1\"><path d=\"\"/></svg>, <img class=\"mi\" src=\"math/m3.svg\" alt=\"b\"/></p>"
                   "<p class=\"math\"><svg class=\"mi\" aria-label=\"c\"/></p><p><svg class=\"mi\"/></p>"
                   "<p><svg aria-label=\"d\"><rect/></svg></p>").substr(0, 38), "p(a {- x < 1}, {- b}) p({{- c}}) p({in");
    // A table whose words need more than the page has smaller letters, one with a long word cuts it.
    const std::string word(20, 'w');
    std::string row = "|";
    for (int i = 0; i < 6; i++) row += word + "|";
    const auto table = ReadParts(Built(row + "\n|-|-|-|-|-|-|\n" + row + "\n\n| a | b |\n|---|---|\n| " + std::string(60, 'l') + " | x |\n"));
    const Chunk& chunk = *table->chunks[0];
    const auto sizeOf = [&](size_t paragraph) { return table->styles->chars[chunk.runs[chunk.paragraphs[paragraph].runBegin].style].size; };
    CHECK(sizeOf(0) < 0.75f * 12 && sizeOf(0) >= 6);
    CHECK_NEAR(sizeOf(13), 0.9 * 12, 1e-4);
    CHECK(chunk.cells[0].cuts && chunk.cells[0].least > 50 && chunk.cells[6].cuts && chunk.cells[6].least == 0);
    CHECK(chunk.cells[14].cuts);
    CHECK_NEAR(chunk.cells[14].most, 24 * 0.9 * 12, 1e-3);
    // Code no line is broken in.
    const auto code = ReadParts(Built("a `b-c` `d`\n"));
    const Paragraph& p = code->chunks[0]->paragraphs[0];
    const auto styleOf = [&](uint32_t run) { return code->styles->chars[code->chunks[0]->runs[p.runBegin + run].style]; };
    CHECK(!styleOf(0).keep && styleOf(1).keep && !styleOf(3).keep);
    // Pictures side by side.
    const auto pictures = ReadParts(Built("![a](assets/rayomd.png) ![b](assets/rayomd.png)\n\n<img src=\"assets/rayomd.png\" width=\"30\" height=\"60\">\n"));
    const std::vector<Object>& objects = pictures->chunks[0]->objects;
    CHECK_EQ(objects.size(), 3u);
    if (objects.size() == 3) {
        CHECK_NEAR(objects[0].left, 0, 1e-6);
        CHECK_NEAR(objects[1].left, 6, 1e-4);
        CHECK_NEAR(objects[2].width, 22.5, 1e-3);
        CHECK_NEAR(objects[2].height, 45, 1e-3);
    }
}

RGUI_TEST("doc.epub.engine_styles") {
    const auto flow = ReadParts(Built("---\ntitle: The Title\n---\n# H\n\ntext `c`\n\n- item\n\n![x](assets/rayomd.png)\n\n$a_b$\n\n| a | A |\n|---|---|\n| b | B |\n| c | C |\n"));
    CHECK_EQ(flow->title, "The Title");
    CHECK(!flow->paged);
    const Chunk& chunk = *flow->chunks[0];
    const ParagraphStyle& heading = StyleOf(*flow, 0);
    const CharStyle& headingText = flow->styles->chars[chunk.runs[chunk.paragraphs[0].runBegin].style];
    CHECK(headingText.bold);
    CHECK_NEAR(headingText.size, 2.26 * 12, 1e-3);
    CHECK(heading.rule == LineRule::Css);
    CHECK_NEAR(heading.line, 1.2, 1e-6);
    CHECK_NEAR(heading.before, 1.1 * 2.26 * 12, 1e-3);
    CHECK_NEAR(heading.after, 0.45 * 2.26 * 12, 1e-3);
    CHECK(heading.keepNext);
    CHECK_NEAR(StyleOf(*flow, 1).line, 1.35, 1e-6);
    CHECK_NEAR(StyleOf(*flow, 1).after, 9, 1e-4);
    const CharStyle& code = flow->styles->chars[chunk.runs[chunk.paragraphs[1].runBegin + 1].style];
    CHECK(code.code && code.fill != 0);
    CHECK_EQ(flow->styles->families[code.family], "monospace");
    CHECK_NEAR(code.size, 0.9 * 12, 1e-4);
    // An item stands an indent in, the list's margins around it.
    CHECK_NEAR(StyleOf(*flow, 2).left, 30, 1e-6);
    CHECK_NEAR(StyleOf(*flow, 2).before, 0, 1e-6);
    CHECK_NEAR(StyleOf(*flow, 2).after, 9, 1e-4);
    CHECK_NEAR(chunk.lists[0].levels[0].indent, 30, 1e-6);
    CHECK(StyleOf(*flow, 3).align == Align::Center);
    // A formula of RayoMD's is typeset from its TeX, not shown as the picture of it.
    const Object& formula = chunk.objects[1];
    CHECK(formula.kind == ObjectKind::Formula && !formula.display);
    CHECK_EQ(chunk.Text(formula.textBegin, formula.textEnd), "a_b");
    // The table's cells share their borders.
    CHECK_EQ(chunk.tables.size(), 1u);
    CHECK(chunk.tables[0].automatic);
    CHECK_EQ(chunk.cells.size(), 6u);
    CHECK_NEAR(chunk.cells[0].borders.top.width, 0.04 * 0.9 * 12, 1e-4);
    CHECK_NEAR(chunk.cells[0].borders.bottom.width, 0, 1e-6);
    CHECK(chunk.cells[2].borders.top.width > 0);
    CHECK(chunk.cells[4].borders.bottom.width > 0);
    CHECK(chunk.cells[0].fill != 0);
    CHECK_EQ(chunk.cells[2].fill, 0u);
}

// ---- books of others ----------------------------------------------------------------------------------------------

RGUI_TEST("doc.epub.white_space") {
    CHECK_EQ(Shown("<p>  a \n\t b<b> c </b> d  </p>"), "p(a b* c *d)");
    CHECK_EQ(Shown("<p>a <br/> b<br/></p>"), "p(a\nb)");
    CHECK_EQ(Shown("<p><br/></p><p> </p><p/><p>&#160;</p>"), "p() p(\xC2\xA0)");
    CHECK_EQ(Shown("<pre>a\r\n b\t c\n</pre>"), "pre[code(a\n b\t c)]");
    CHECK_EQ(Shown("<p>0123456789abcdef 0123456789  abcdef0123456789\xC5\xBC\xC5\xBC 0123456789abcdef  </p>"),
             "p(0123456789abcdef 0123456789 abcdef0123456789\xC5\xBC\xC5\xBC 0123456789abcdef)");
    CHECK_EQ(Shown("<p>&eacute;&mdash;&hellip;&nbsp;&amp;&lt;&nosuch;&#x1F600; a\xFF</p>"),
             "p(\xC3\xA9\xE2\x80\x94\xE2\x80\xA6\xC2\xA0&<&nosuch;\xF0\x9F\x98\x80 a\xEF\xBF\xBD)");
    CHECK_EQ(Shown("<p>a<![CDATA[<b>&amp; c]]></p>"), "p(a<b>&amp; c)");
    CHECK_EQ(Shown("<p>a <span style=\"white-space:pre\"> b  c </span> d</p>"), "p(a  b  c  d)");
}

RGUI_TEST("doc.epub.wrappers") {
    // Elements that leave no trace, text beside blocks, blocks in inline elements.
    CHECK_EQ(Shown("<div><section><div>a</div><p>b</p></section></div>"), "p(a) p(b)");
    CHECK_EQ(Shown("<div>a<p>b</p>c <i>d</i><p>e</p></div>"), "p(a) p(b) p(c /d/) p(e)");
    CHECK_EQ(Shown("<p><a href=\"http://x/\">a<span style=\"display:block\">b</span></a>c</p>"), "box[p(<http://x/:a>) p(<http://x/:b>) p(c)]");
    CHECK_EQ(Shown("text<br/>more"), "p(text\nmore)");
    CHECK_EQ(Shown("<p>a<script>x</script><span hidden=\"\">y</span><i style=\"display:none\">z</i><video><p>v</p></video><input/></p>"), "p(a)");
    CHECK_EQ(Shown("<p><ruby>\xE6\xBC\xA2<rp>[</rp><rt>kan</rt><rp>]</rp></ruby> <q>q</q></p>"), "p(\xE6\xBC\xA2(kan) \xE2\x80\x9Cq\xE2\x80\x9D)");
    // Boxes for what is drawn and for margins around several blocks.
    CHECK_EQ(Shown("<div class=\"m\"><p>a</p><p>b</p></div><div class=\"m\"><p>c</p></div><div class=\"b\">d</div><div class=\"m\">e<p>f</p></div>",
                   ".m{margin:1em 2em} .b{border:1px solid}"),
             "box[p(a) p(b)] p(c) box[p(d)] box[p(e) p(f)]");
    const auto flow = ReadParts(BookOf({"<div class=\"m\"><p>a</p></div><div class=\"m\">b</div><div class=\"m\">c<p>d</p></div><div class=\"n\"><p>x</p><p>y</p></div>"},
                                       ".m{margin:2em 1em} p{margin:3em 0 1em 5pt} .n{width:240pt;margin:0 auto}"));
    CHECK_NEAR(StyleOf(*flow, 0).before, 36, 1e-4);
    CHECK_NEAR(StyleOf(*flow, 0).after, 24, 1e-4);
    CHECK_NEAR(StyleOf(*flow, 0).left, 17, 1e-4);
    CHECK_NEAR(StyleOf(*flow, 1).before, 24, 1e-4);
    CHECK_NEAR(StyleOf(*flow, 2).before, 0, 1e-4);   // its box has them
    CHECK_NEAR(StyleOf(*flow, 2).left, 0, 1e-4);
    CHECK_NEAR(StyleOf(*flow, 3).left, 5, 1e-4);
    CHECK_NEAR(flow->chunks[0]->boxes[0].margin.left, 12, 1e-4);
    CHECK_NEAR(flow->chunks[0]->boxes[1].margin.left, 120, 1e-4);
    CHECK_NEAR(flow->chunks[0]->boxes[1].margin.right, 120, 1e-4);
}

RGUI_TEST("doc.epub.lists") {
    CHECK_EQ(Shown("<ol start=\"5\" type=\"a\"><li>a</li><li value=\"9\">b</li><li>c</li></ol>"), "box[p{5}(a) p{9!}(b) p{9!}(c)]");
    CHECK_EQ(Shown("<ul><li><p>a</p><p>b</p></li><li><blockquote>c</blockquote></li></ul>"),
             "box[p{\xE2\x80\xA2}(a) p{-}(b) quote[p{\xE2\x80\xA2}(c)]]");
    // An item always shows its marker.
    CHECK_EQ(Shown("<ul><li><ol><li>a</li></ol></li><li/><li><hr/></li></ul>"),
             "box[p{\xE2\x80\xA2}() p{1}(a) p{\xE2\x80\xA2}() p{\xE2\x80\xA2}() rule]");
    CHECK_EQ(Shown("<ul style=\"list-style:none\"><li>a</li></ul><li>b</li>"), "p{}(a) p(b)");
    CHECK_EQ(Shown("<dl><dt>a</dt><dd>b</dd></dl>"), "box[p(a) p(b)]");
    const auto flow = ReadParts(BookOf({"<ol><li>a<ul><li>b</li><li style=\"margin-left:5pt\">c</li></ul></li></ol><ol><li>d</li></ol>"}));
    const Chunk& chunk = *flow->chunks[0];
    CHECK_NEAR(StyleOf(*flow, 1).left, 60, 1e-4);
    CHECK_NEAR(StyleOf(*flow, 2).left, 65, 1e-4);
    CHECK_EQ(chunk.lists[chunk.paragraphs[1].list].levels.size(), 2u);
    CHECK_EQ(chunk.lists[chunk.paragraphs[0].list].levels[0].text, "%1.");
    CHECK(chunk.lists[chunk.paragraphs[0].list].counter != chunk.lists[chunk.paragraphs[3].list].counter);
    CHECK_EQ(chunk.paragraphs[1].list, chunk.paragraphs[2].list);
}

RGUI_TEST("doc.epub.tables") {
    CHECK_EQ(Shown("<table><caption>t</caption><thead><tr><th>a</th></tr></thead><tbody><tr><td>b</td></tr></tbody></table>"),
             "p(t) table[head(p(*a*)) row(p(b))]");
    CHECK_EQ(Shown("<table><tr><td rowspan=\"2\">a</td><td colspan=\"2\">b</td></tr><tr><td>c</td><td rowspan=\"9\">d</td></tr></table>"),
             "table[row(p(a)|+2p(b)) row(^|p(c)|p(d))]");
    CHECK_EQ(Shown("<table>\n <tr>\n  <td>a<p>b</p></td> <td/> </tr> <tr/> </table>"), "table[row(p(a) p(b)|)]");
    // Pieces missing: cells without rows, text without cells, rows without a table.
    CHECK_EQ(Shown("<table><td>a</td><td>b</td></table><tr><td>c</td></tr>"), "table[row(p(a)|p(b))] box[p(c)]");
    CHECK_EQ(Shown("<table><tr>x<td>a</td></tr></table>"), "table[row(p(x)|p(a))]");
    CHECK_EQ(Shown("<table><tr><td><table><tr><td>i</td></tr></table></td><td>o</td></tr></table>"), "table[row(table[row(p(i))]|p(o))]");
    std::string wide = "<table><tr>";
    for (int i = 0; i < 70; i++) wide += "<td>x</td>";
    const auto flow = ReadParts(BookOf({wide + "</tr></table>"}));
    CHECK_EQ(flow->chunks[0]->tables[0].columns.size(), 63u);
    CHECK_EQ(flow->chunks[0]->cells.size(), 63u);
    CHECK_EQ(flow->chunks[0]->paragraphs.size(), 70u);

    // Presentational attributes, and collapsed borders: once, the wider.
    const auto styled = ReadParts(BookOf({"<table border=\"1\" cellpadding=\"4\" align=\"center\" bgcolor=\"#eeeeee\"><tr valign=\"top\" bgcolor=\"red\">"
                                          "<td align=\"right\">a</td></tr><tr><td>b</td></tr></table>"
                                          "<table class=\"c\"><tr><td class=\"w\">a</td><td>b</td></tr><tr><td>c</td><td>d</td></tr></table>"},
                                         ".c{border-collapse:collapse;border:3pt solid blue} .c td{border:1pt solid red} td.w{border-width:2pt}"));
    const Chunk& chunk = *styled->chunks[0];
    CHECK(chunk.tables[0].align == Align::Center);
    CHECK_NEAR(chunk.cells[0].borders.left.width, 0.75, 1e-6);
    CHECK_NEAR(chunk.cells[0].padding.top, 3, 1e-6);
    CHECK_EQ(chunk.cells[0].fill, 0xFFFF0000u);
    CHECK_EQ(chunk.cells[1].fill, 0xFFEEEEEEu);
    CHECK_EQ(chunk.cells[0].valign, 0);
    CHECK_EQ(chunk.cells[1].valign, 1);
    CHECK(StyleOf(*styled, 0).align == Align::Right);
    CHECK_NEAR(chunk.cells[2].borders.right.width, 0, 1e-6);
    CHECK_NEAR(chunk.cells[2].borders.top.width, 3, 1e-6);
    CHECK_NEAR(chunk.cells[3].borders.left.width, 2, 1e-6);
    CHECK_NEAR(chunk.cells[3].borders.right.width, 3, 1e-6);
    CHECK_NEAR(chunk.cells[4].borders.top.width, 2, 1e-6);
    CHECK_NEAR(chunk.cells[5].borders.top.width, 1, 1e-6);
    CHECK_NEAR(chunk.cells[5].borders.bottom.width, 3, 1e-6);
}

RGUI_TEST("doc.epub.pictures") {
    Parts parts = BookOf({"<p><img src=\"a%20b.png\" width=\"40\" height=\"20\" alt=\"x &amp; y\"/><img src=\"../i/c.png\" width=\"50%\"/>"
                          "<img src=\"http://x/y.png\" alt=\"far\"/><img src=\"gone.png\" style=\"width:3em;vertical-align:-1em\"/></p>"
                          "<img src=\"../i/c.png\" style=\"display:block;margin:0 auto\"/>"
                          "<svg viewBox=\"0 0 1 1\"><image xlink:href=\"../i/c.png\"/></svg><svg width=\"8\"><rect/></svg>",
                          "<p><img src=\"../i/c.png\"/></p>"});
    parts.push_back({"i/c.png", "picture"});
    const auto flow = ReadParts(parts);
    const Chunk& chunk = *flow->chunks[0];
    CHECK_EQ(chunk.objects.size(), 7u);
    CHECK_NEAR(chunk.objects[0].width, 30, 1e-6);
    CHECK_NEAR(chunk.objects[0].height, 15, 1e-6);
    CHECK_EQ(chunk.Text(chunk.objects[0].textBegin, chunk.objects[0].textEnd), "x & y");
    CHECK_NEAR(chunk.objects[1].percent, 50, 1e-6);
    CHECK_EQ(flow->media[chunk.objects[1].media].name, "i/c.png");
    CHECK_EQ(*flow->media[chunk.objects[1].media].bytes, "picture");
    CHECK_EQ(chunk.objects[2].media, kNone);
    CHECK_EQ(flow->media[chunk.objects[3].media].name, "O/gone.png");
    CHECK(!flow->media[chunk.objects[3].media].bytes);
    CHECK_NEAR(chunk.objects[3].width, 36, 1e-6);
    CHECK_NEAR(chunk.objects[3].drop, 12, 1e-6);
    CHECK(StyleOf(*flow, 1).align == Align::Center);
    CHECK_EQ(chunk.objects[5].media, chunk.objects[1].media);
    CHECK_EQ(flow->media[chunk.objects[6].media].name.compare(0, 7, "inline-"), 0);
    CHECK_EQ(*flow->media[chunk.objects[6].media].bytes, "<svg width=\"8\"><rect/></svg>");
    CHECK_EQ(flow->chunks[1]->objects[0].media, chunk.objects[1].media);
}

RGUI_TEST("doc.epub.links") {
    const auto flow = ReadParts(BookOf({"<p id=\"a\">x</p><p><a href=\"c2.xhtml\">1</a> <a href=\"c2.xhtml#b%20c\">2</a> <a href=\"#a\">3</a> <a href=\"mailto:x@y\">4</a>"
                                        " <a name=\"old\">5</a> <a href=\"../../out\">6</a></p>",
                                        "<p>y</p><p>z<i id=\"b c\">w</i></p><span id=\"end\"/>"}));
    CHECK_EQ(OutlineOf(*flow), "p(x) p(<#O/c2.xhtml:1> <#O/c2.xhtml#b c:2> <#O/c1.xhtml#a:3> <mailto:x@y:4> 5 _6_) / p(y) p(z/w/)");
    std::string anchors;
    for (const auto& chunk : flow->chunks) {
        for (const Anchor& anchor : chunk->anchors) anchors += std::string(chunk->Text(anchor.begin, anchor.end)) + "@" + std::to_string(anchor.paragraph) + " ";
    }
    CHECK_EQ(anchors, "O/c1.xhtml@0 O/c1.xhtml#a@0 O/c1.xhtml#old@1 O/c2.xhtml@0 O/c2.xhtml#b c@1 O/c2.xhtml#end@1 ");
    // A link has the browser's look only where the sheet gives none; one without an address has none.
    const auto styled = ReadParts(BookOf({"<p><a href=\"#x\">a</a><a>b</a><a class=\"c\" href=\"#x\">c</a></p>"}, ".c{color:red;text-decoration:none}"));
    const Chunk& chunk = *styled->chunks[0];
    CHECK_EQ(styled->styles->chars[chunk.runs[0].style].color, 0xFF0563C1u);
    CHECK_EQ(styled->styles->chars[chunk.runs[1].style].color, kBlack);
    CHECK(!styled->styles->chars[chunk.runs[1].style].underline);
    CHECK_EQ(styled->styles->chars[chunk.runs[2].style].color, 0xFFFF0000u);
    CHECK(!styled->styles->chars[chunk.runs[2].style].underline);
}

RGUI_TEST("doc.epub.math_fallback") {
    // Without TeX for it, a formula shows its text, or is an object; never its annotation as text.
    const std::string shown = Shown("<p>a <math display=\"block\"><mi>x</mi><mo>+</mo><annotation>TEX</annotation></math> b</p>");
    CHECK(shown.find("a ") != std::string::npos && shown.find(" b") != std::string::npos);
    CHECK(shown.find("TEX") == std::string::npos || shown.find('{') != std::string::npos);
}

RGUI_TEST("doc.epub.notes") {
    const std::vector<std::string> chapters = {
        "<p>a<sup><a epub:type=\"noteref\" id=\"r1\" href=\"c2.xhtml#n1\">1</a></sup> b<a role=\"doc-noteref\" href=\"#n2\">[2]</a>"
        " c<a epub:type=\"noteref\" href=\"#p\">3</a></p><p id=\"p\">d</p><section epub:type=\"footnotes\"><ol>"
        "<li id=\"n2\" epub:type=\"footnote\"><p>[2] Two <a href=\"c2.xhtml#n1\">see</a><sup><a epub:type=\"noteref\" href=\"c2.xhtml#n3\">3</a></sup></p><p>more</p></li></ol></section>",
        "<h2>N</h2><aside id=\"n3\" epub:type=\"footnote\">Three</aside><aside id=\"n1\" epub:type=\"rearnote\"><p><a href=\"c1.xhtml#r1\">1</a>. One <a href=\"c1.xhtml#r1\">back</a></p></aside>"
        "<aside id=\"n4\" epub:type=\"footnote\">Four</aside>"};
    const auto flow = ReadParts(BookOf(chapters), true);
    CHECK_EQ(OutlineOf(*flow), "p(a{note 1} b{note 2} c<#O/c1.xhtml#p:3>) p(d) / h2(N) p(Four)");
    CHECK_EQ(flow->notes.size(), 3u);
    if (flow->notes.size() == 3) {
        CHECK_EQ(OutlineOf(*flow, *flow->notes.at(1)), "p(One)");
        CHECK_EQ(OutlineOf(*flow, *flow->notes.at(2)), "p(Two <#O/c2.xhtml#n1:see>{note 3}) p(more)");
        CHECK_EQ(OutlineOf(*flow, *flow->notes.at(3)), "p(Three)");
    }
    const auto text = ReadParts(BookOf(chapters));
    CHECK(text->notes.empty());
    CHECK(OutlineOf(*text).find("p{1}([2] Two") != std::string::npos);

    // Notes in a chapter outside the reading order.
    Parts parts = BookOf({chapters[0], chapters[1]});
    std::string& opf = parts.back().second;
    opf.replace(opf.find("<itemref idref=\"c2\"/>"), 21, "<itemref idref=\"c2\" linear=\"no\"/>");
    const auto aside = ReadParts(parts, true);
    CHECK_EQ(aside->sheets.size(), 1u);
    CHECK_EQ(aside->notes.size(), 3u);
    if (aside->notes.size() == 3) CHECK_EQ(OutlineOf(*aside, *aside->notes.at(1)), "p(One)");

    const auto built = ReadParts(Built("a[^x] b[^y]\n\n[^x]: one\n[^y]: two\n\n    three\n"), true);
    CHECK_EQ(OutlineOf(*built), "p(a{note 1} b{note 2})");
    if (built->notes.size() == 2) CHECK_EQ(OutlineOf(*built, *built->notes.at(2)), "box[p(two) p(three)]");
}

RGUI_TEST("doc.epub.package") {
    const auto fails = [](const Parts& parts) {
        Package package = PackageOf(parts);
        EpubReader reader;
        std::string error;
        const bool read = reader.Read(package, false, &error) != nullptr;
        CHECK_EQ(read, error.empty());
        return !read;
    };
    CHECK(fails({}));
    CHECK(fails({{"META-INF/container.xml", kContainer}}));
    CHECK(fails({{"META-INF/container.xml", kContainer}, {"O/p.opf", "<package><manifest/><spine/></package>"}}));
    Parts gone = BookOf({"<p>a</p>", "<p>b</p>"});
    gone.erase(gone.begin() + 2);
    const auto rest = ReadParts(gone);
    CHECK_EQ(OutlineOf(*rest), "p(b)");
    CHECK_EQ(rest->title, "A & B");
    // Only what lies aside: then that.
    Parts aside = BookOf({"<p>a</p>"});
    std::string& opf = aside.back().second;
    opf.replace(opf.find("<itemref "), 9, "<itemref linear=\"no\" ");
    CHECK_EQ(OutlineOf(*ReadParts(aside)), "p(a)");
    // A chapter is read up to where it is no XML any more.
    CHECK_EQ(Shown("<p>a</p><p>b</p><div><p>c<b>d</p><p>e</p>"), "p(a) p(b) p(c*d*)");
    // Chapters without a body, or that are something else.
    Parts odd = BookOf({"", "", ""});
    odd[2].second = "<html><p>a</p><p>b</p></html>";
    odd[3].second = "<div>c</div>";
    odd[4].second = "no markup";
    CHECK_EQ(OutlineOf(*ReadParts(odd)), "p(a) p(b) / p(c) / ");
    std::atomic<bool> cancel{true};
    EpubReader reader;
    std::string error;
    std::string many;
    for (int i = 0; i < 2000; i++) many += "<p>a</p>";
    Package large = PackageOf(BookOf({many}));
    CHECK(reader.Read(large, false, &error, &cancel) == nullptr);
    cancel = false;
    CHECK(reader.Read(large, false, &error, &cancel) != nullptr);
}

RGUI_TEST("doc.epub.fonts_and_page") {
    Parts parts = BookOf({"<p>a</p>"}, "@font-face{font-family:F;src:url(f.ttf)} @font-face{font-family:F;font-weight:bold;src:url(g.otf)}"
                                       "@font-face{font-family:G;src:url(h.ttf)} @font-face{font-family:H;src:url(i.ttf)} body{background:#fed}");
    parts.push_back({"O/f.ttf", std::string("\0\1\0\0rest", 8)});
    parts.push_back({"O/g.otf", "OTTOrest"});
    parts.push_back({"O/h.ttf", "wOFFrest"});
    parts.push_back({"O/i.ttf", "OTTOhidden"});
    parts.push_back({"META-INF/encryption.xml", "<encryption><EncryptedData><CipherData><CipherReference URI=\"O/i.ttf\"/></CipherData></EncryptedData></encryption>"});
    const auto flow = ReadParts(parts);
    CHECK_EQ(flow->fonts.size(), 2u);
    if (flow->fonts.size() == 2) {
        CHECK_EQ(flow->fonts[0].family, "F");
        CHECK(!flow->fonts[0].bold && flow->fonts[1].bold);
        CHECK_EQ(*flow->fonts[1].bytes, "OTTOrest");
    }
    CHECK_EQ(flow->background, 0xFFFFEEDDu);
}

// ---- reuse -----------------------------------------------------------------------------------------------------------

namespace {

struct Random {
    uint32_t state = 12345;
    uint32_t operator()(uint32_t below) {
        state = state * 1664525 + 1013904223;
        return (state >> 8) % below;
    }
};

std::string Markup(Random& random, int depth = 0) {
    static const char* const kText[] = {"word ", "a <b>bold</b> one ", "l\xC4\x85ka &amp; ", "<br/>", "<code>x  y</code>", "<a href=\"#k3\">to</a> ", "text text text\n"};
    std::string text;
    for (uint32_t i = random(12) + 1; i > 0; i--) text += kText[random(7)];
    switch (random(depth > 3 ? 3 : 11)) {
    case 0: return "<p>" + text + "</p>\n";
    case 1: return "<h2 id=\"k" + std::to_string(random(9)) + "\">" + text + "</h2>\n";
    case 2: return text;
    case 3: return "<div>" + Markup(random, depth + 1) + Markup(random, depth + 1) + "</div>\n";
    case 4: return "<div class=\"m\">" + Markup(random, depth + 1) + Markup(random, depth + 1) + "</div>";
    case 5: return "<ul><li>" + text + "</li><li>" + Markup(random, depth + 1) + "</li></ul>";
    case 6: return "<table><tr><td>" + text + "</td><td rowspan=\"2\">" + Markup(random, depth + 1) + "</td></tr><tr><td>z</td></tr></table>";
    case 7: return "<pre>" + text + "</pre>\n";
    case 8: return "<span id=\"k" + std::to_string(random(9)) + "\"></span>\n<hr/>";
    case 9: return "<blockquote>" + Markup(random, depth + 1) + "</blockquote>";
    default: return "<section class=\"s\">" + Markup(random, depth + 1) + Markup(random, depth + 1) + Markup(random, depth + 1) + "</section>";
    }
}

} // namespace

RGUI_TEST("doc.epub.reuse_equals_fresh") {
    Random random;
    std::string body = "<div class=\"s\">";
    while (body.size() < 90000) body += Markup(random);
    body += "</div>";
    EpubReader reader;
    size_t shared = 0, chunks = 0;
    std::vector<std::shared_ptr<const Chunk>> before;
    for (int edit = 0; edit < 200; edit++) {
        // Most edits keep the markup well formed; some do not, for a while.
        const size_t at = random(static_cast<uint32_t>(body.size()));
        std::string undo;
        switch (random(6)) {
        case 0:
        case 1: {
            const size_t text = body.find("text", at);
            if (text != std::string::npos) body.insert(text, "n&#101;w ");
            break;
        }
        case 2: {
            const size_t block = body.find("\n<", at);
            if (block != std::string::npos) body.insert(block + 1, Markup(random));
            break;
        }
        case 3: {
            const size_t block = body.find("<p>", at);
            const size_t end = body.find("</p>\n", block);
            if (end != std::string::npos) body.erase(block, end + 5 - block);
            break;
        }
        case 4:
            undo = body;
            body.insert(at, random(2) ? "<" : "<!--");
            break;
        default:
            undo = body;
            body.replace(at, std::min<size_t>(random(40000), body.size() - at), random(2) ? "" : "<div>");
            break;
        }
        const Parts parts = BookOf({body, "<p>last</p>"}, edit < 150 ? ".m{margin:1em} .s p{color:red}" : ".m{padding:1em}");
        Package package = PackageOf(parts);
        const std::shared_ptr<const Flow> flow = reader.Read(package, false, nullptr);
        CHECK(flow != nullptr);
        if (!flow) return;
        CHECK_EQ(CheckFlow(*flow), "");
        const std::string again = DumpFlow(*flow), fresh = DumpFlow(*ReadParts(parts));
        if (again != fresh) {
            const size_t differs = static_cast<size_t>(std::mismatch(again.begin(), again.begin() + std::min(again.size(), fresh.size()), fresh.begin()).first - again.begin());
            const size_t from = differs > 200 ? differs - 200 : 0;
            rgui::test::Fail(__FILE__, __LINE__, "edit " + std::to_string(edit) + ":\n" + again.substr(from, 400) + "\n---- fresh:\n" + fresh.substr(from, 400));
            return;
        }
        for (const auto& chunk : flow->chunks) {
            chunks++;
            for (const auto& old : before) shared += chunk == old;
        }
        before = flow->chunks;
        for (size_t i = 0; i + 1 < flow->chunks.size(); i++) {
            if (i + 1 != flow->sheets[1]) CHECK(flow->chunks[i]->markup >= EpubReader::kChunkMarkup);
        }
        if (!undo.empty()) body = std::move(undo);
    }
    CHECK(shared * 3 > chunks * 2);
}

RGUI_TEST("doc.epub.reuse_shares") {
    std::string body;
    for (int i = 0; i < 4000; i++) body += "<p>paragraph " + std::to_string(i) + " of the text</p>\n";
    EpubReader reader;
    Package first = PackageOf(BookOf({body, body}));
    const auto one = reader.Read(first, false, nullptr);
    Package same = PackageOf(BookOf({body, body}));
    const auto two = reader.Read(same, false, nullptr);
    CHECK(one && two && one->chunks == two->chunks);
    CHECK(one && two && one->styles == two->styles);
    const size_t at = body.find("paragraph 2000");
    std::string changed = body;
    changed.insert(at, "x");
    Package third = PackageOf(BookOf({changed, body}));
    const auto three = reader.Read(third, false, nullptr);
    size_t other = 0;
    CHECK_EQ(two->chunks.size(), three->chunks.size());
    for (size_t i = 0; i < std::min(two->chunks.size(), three->chunks.size()); i++) other += two->chunks[i] != three->chunks[i];
    CHECK(other >= 1 && other <= 2);
    // Another style sheet: nothing of the old look stays.
    Package fourth = PackageOf(BookOf({changed, body}, "p{color:red}"));
    const auto four = reader.Read(fourth, false, nullptr);
    for (const auto& chunk : four->chunks) {
        if (!chunk->runs.empty()) CHECK_EQ(four->styles->chars[chunk->runs[0].style].color, 0xFFFF0000u);
    }
}

// ---- hostile input, and time --------------------------------------------------------------------------------------------

RGUI_TEST("doc.epub.hostile") {
    const auto start = std::chrono::steady_clock::now();
    const auto repeat = [](const char* text, size_t count) {
        std::string out;
        for (size_t i = 0; i < count; i++) out += text;
        return out;
    };
    // Deeper than XmlReader goes: what came before stays.
    CHECK_EQ(Shown("<p>a</p>" + repeat("<div>", 100000)), "p(a)");
    CHECK_EQ(Shown("<p>a</p>" + repeat("<blockquote>", 400) + "b").compare(0, 11, "p(a) quote["), 0);
    ReadParts(BookOf({repeat("<ul><li>x", 200) + repeat("</li></ul>", 200)}));
    ReadParts(BookOf({repeat("<table><tr><td>", 150) + "x" + repeat("</td></tr></table>", 150)}));

    const auto row = ReadParts(BookOf({"<table><tr>" + repeat("<td/>", 1000000) + "</tr></table>"}));
    CHECK_EQ(row->chunks[0]->cells.size(), 63u);
    const auto spans = ReadParts(BookOf({"<table><tr>" + repeat("<td rowspan=\"65534\" colspan=\"9999\"/>", 3) + repeat("<td rowspan=\"65534\"/>", 60) + "</tr>" +
                                         repeat("<tr/>", 100000) + repeat("<tr><td/></tr>", 50000) + "</table>"}));
    CHECK(spans->chunks[0]->cells.size() < 600000);

    std::string css, body;
    for (int i = 0; i < 20000; i++) css += "div div div p,.c" + std::to_string(i) + " p{color:red}";
    for (int i = 0; i < 20000; i++) body += "<p class=\"c" + std::to_string(i) + "\">x</p>";
    ReadParts(BookOf({repeat("<div>", 300) + body + repeat("</div>", 300)}, css));
    // Long selectors before a '+', each asked of every element.
    std::string siblings, plain;
    for (int i = 0; i < 63; i++) siblings += repeat(".a", 8000 + static_cast<size_t>(i)) + "+p{color:red}";
    for (int i = 0; i < 2000; i++) plain += "<p class=\"a b" + std::to_string(i) + "\">x</p>";
    const auto asked = std::chrono::steady_clock::now();
    ReadParts(BookOf({plain}, siblings));
    CHECK(Milliseconds(asked) < 5000);   // 0.1 s; without a budget 21 s
    ReadParts(BookOf({"<p>" + repeat("<i id=\"a\"/>", 100000) + repeat("<br/>", 100000) + repeat(" ", 100000) + "</p>"}));
    ReadParts(BookOf({repeat("<a href=\"#x\"><p>y</p></a>", 20000)}));
    ReadParts(BookOf({repeat("<li id=\"n\" epub:type=\"footnote\"><a epub:type=\"noteref\" href=\"#n\">1</a></li>", 20000)}), true);
    CHECK_EQ(Shown("<p>" + repeat("a", 3000000) + "</p>").size(), 3000003u);
    const double milliseconds = Milliseconds(start);
    std::fprintf(stderr, "doc.epub.hostile: %.0f ms\n", milliseconds);
    CHECK(milliseconds < 120000);   // a sanitizer build of linear work takes a fifth of it
}

RGUI_TEST("bench.doc_epub") {
    // Chapters of about 1 MB in the engine's style sheet: prose with some of everything, coloured code, formulas.
    struct Document {
        const char* name;
        std::string (*block)(int);
    };
    const Document documents[] = {
        {"mixed", [](int i) {
             return "## Heading " + std::to_string(i) +
                    "\n\nLorem ipsum dolor sit amet, **consectetur** adipiscing elit, sed do `eiusmod` tempor [incididunt](https://example.com) ut "
                    "labore et dolore magna aliqua. Ut enim ad minim veniam, quis *nostrud* exercitation ullamco laboris nisi ut aliquip.\n\n"
                    "- one item\n- another *item*\n\n```c\nint main(void) {\n    return 0;  // nothing\n}\n```\n\n"
                    "| a | b |\n|---|---|\n| cell | cell |\n\n> Cytat z polskimi znakami: za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 g\xC4\x99\xC5\x9Bl\xC4\x85 ja\xC5\xBA\xC5\x84\n\n";
         }},
        {"code", [](int i) {
             return "```c\nstatic int f" + std::to_string(i) + "(const char* s, int n) {\n    if (n > 3) return s[n] + 42;  // the rest\n    return \"x\"[0];\n}\n```\n\n";
         }},
        {"formulas", [](int i) { return "Let $x_{" + std::to_string(i % 500) + "}$ and $y^2$ be such that $x < y$ holds.\n\n"; }},
    };
    for (const Document& document : documents) {
        Parts parts;
        std::string* chapter = nullptr;
        for (size_t size = 1 << 18; !chapter || chapter->size() < 1000000; size += size / 2) {
            std::string markdown;
            for (int i = 0; markdown.size() < size; i++) markdown += document.block(i);
            parts = Built(markdown);
            for (auto& part : parts) {
                if (part.first == "OEBPS/c0001.xhtml") chapter = &part.second;
            }
            CHECK(chapter != nullptr);
            if (!chapter) return;
        }
        double first = 1e9, second = 1e9;
        const size_t middle = chapter->find("</", chapter->size() / 2);
        for (int run = 0; run < static_cast<int>(20 / rgui::test::kSlow); run++) {
            EpubReader reader;
            Package package = PackageOf(parts);
            auto start = std::chrono::steady_clock::now();
            const auto one = reader.Read(package, false, nullptr);
            first = std::min(first, Milliseconds(start));
            chapter->insert(middle, "x");
            Package again = PackageOf(parts);
            chapter->erase(middle, 1);
            start = std::chrono::steady_clock::now();
            const auto two = reader.Read(again, false, nullptr);
            second = std::min(second, Milliseconds(start));
            CHECK(one && two);
        }
        std::fprintf(stderr, "bench.doc_epub: %s, a chapter of %zu bytes read in %.2f ms, after a one-character edit in %.3f ms\n", document.name,
                     chapter->size(), first, second);
    }
}
