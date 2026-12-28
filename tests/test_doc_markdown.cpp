// SPDX-License-Identifier: Apache-2.0
#include "doc/docx_reader.h"
#include "doc/epub_reader.h"
#include "doc/formula.h"
#include "doc/markdown.h"
#include "doc_testing.h"
#include "runner.h"

#include "common/file_io.h"
#include "core/dialect.h"
#include "core/inline_markdown.h"
#include "core/markdown_parser.h"
#include "rayomd/tiny_pdf.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

using namespace rgui::doc;
using rgui::test::CheckFlow;
namespace engine = TinyPdf::Internal;

namespace {

struct Random {
    uint32_t state;
    uint32_t operator()(uint32_t below) {
        state = state * 1664525 + 1013904223;
        return (state >> 8) % below;
    }
};

InlineSpan Span(std::string text, const char* styles = "", std::string link = {}) {
    InlineSpan span;
    span.text = std::move(text);
    span.link = std::move(link);
    for (const char* s = styles; *s; s++) {
        switch (*s) {
        case 'b': span.bold = true; break;
        case 'i': span.italic = true; break;
        case 's': span.strike = true; break;
        case 'u': span.underline = true; break;
        case 'c': span.code = true; break;
        case 'm': span.mark = true; break;
        case '^': span.script = 1; break;
        case ',': span.script = -1; break;
        case 'r': span.raw = true; break;
        }
    }
    return span;
}
std::string Inline(const std::vector<InlineSpan>& spans, InlinePlace place = InlinePlace::Within, bool obsidian = false) {
    return InlineMarkdown(spans, place, obsidian);
}

// One character of text with its styles, as a line: what the spans say, and what the engine's parser reads.
// White space has no emphasis of its own; a script has no other style, and in a link the engine shows it as it
// shows the rest ("?").
struct Shown {
    std::string text;
    std::vector<std::string> styles;   // of each byte
};

void Add(Shown& shown, const std::string& text, std::string style, std::string_view link, bool script) {
    for (const char c : text) {
        std::string own = style;
        if (script && link.empty()) own.erase(std::remove_if(own.begin(), own.end(), [](char s) { return s != '^' && s != ','; }), own.end());
        if (script && !link.empty()) own = "?";
        if (c == ' ' || c == '\t') own.erase(std::remove_if(own.begin(), own.end(), [](char s) { return s == 'b' || s == 'i' || s == 's'; }), own.end());
        shown.text += c;
        shown.styles.push_back(own + ">" + std::string(link));
    }
}

Shown Wanted(const std::vector<InlineSpan>& spans) {
    Shown shown;
    for (const InlineSpan& span : spans) {
        const std::string style = std::string(span.bold ? "b" : "") + (span.italic ? "i" : "") + (span.strike ? "s" : "") + (span.underline ? "u" : "") +
                                  (span.code && span.script == 0 ? "c" : "") + (span.mark ? "m" : "") + (span.script > 0 ? "^" : span.script < 0 ? "," : "");
        Add(shown, span.text, style, span.link, span.script != 0);
    }
    return shown;
}

Shown Read(const std::string& markdown) {
    engine::InlineRuns runs;
    engine::ParseInlineRuns(markdown, runs);
    Shown shown;
    for (const engine::InlineRun& run : runs.runs) {
        const std::string style = std::string(run.bold ? "b" : "") + (run.italic ? "i" : "") + (run.strike ? "s" : "") +
                                  (run.decor & engine::kDecorUnderline ? "u" : "") + (run.code ? "c" : "") + (run.decor & engine::kDecorMark ? "m" : "") +
                                  (run.math == engine::InlineMath::Sup ? "^" : run.math == engine::InlineMath::Sub ? "," : "");
        if (run.math == engine::InlineMath::Inline || run.math == engine::InlineMath::Display || run.lineBreak) {
            Add(shown, "\x01", "formula", {}, false);
            continue;
        }
        Add(shown, std::string(runs.Text(run)), style, runs.Url(run), false);
    }
    return shown;
}

void Trim(Shown& shown) {
    const auto blank = [](char c) { return c == ' ' || c == '\t'; };
    size_t begin = 0, end = shown.text.size();
    while (begin < end && blank(shown.text[begin])) begin++;
    while (end > begin && blank(shown.text[end - 1])) end--;
    shown.text = shown.text.substr(begin, end - begin);
    shown.styles = std::vector<std::string>(shown.styles.begin() + static_cast<std::ptrdiff_t>(begin), shown.styles.begin() + static_cast<std::ptrdiff_t>(end));
}

std::string Difference(const Shown& a, const Shown& b) {
    if (a.text != b.text) return "text \"" + b.text + "\"";
    for (size_t i = 0; i < a.text.size(); i++) {
        const bool linked = a.styles[i][0] == '?' && b.styles[i].size() >= a.styles[i].size() - 1 &&
                            b.styles[i].compare(b.styles[i].size() - (a.styles[i].size() - 1), std::string::npos, a.styles[i], 1, std::string::npos) == 0;
        if (a.styles[i] != b.styles[i] && !linked) return "byte " + std::to_string(i) + " wants " + a.styles[i] + ", is " + b.styles[i];
    }
    return {};
}

} // namespace

// ---- inline --------------------------------------------------------------------------------------------------

RGUI_TEST("doc.markdown.inline_styles") {
    CHECK_EQ(Inline({Span("a "), Span("bold", "b"), Span(" "), Span("it", "i"), Span(" "), Span("no", "s"), Span(" "), Span("x", "c")}), "a **bold** _it_ ~~no~~ `x`");
    // Spaces at the edges of a style go outside; between two of one style they join them.
    CHECK_EQ(Inline({Span("a"), Span(" b ", "b"), Span("c")}), "a **b** c");
    CHECK_EQ(Inline({Span("a", "b"), Span(" "), Span("b", "b")}), "**a b**");
    CHECK_EQ(Inline({Span("a", "b"), Span("b", "b"), Span("c", "bi"), Span("d", "i")}), "**ab<i>c</i>**_d_");
    CHECK_EQ(Inline({Span("one two ", "b"), Span("three", "bi"), Span(" four")}), "**one two _three_** four");
    CHECK_EQ(Inline({Span("one ", "bi"), Span("two ", "i"), Span("three", "is")}), "_**one** two ~~three~~_");
    CHECK_EQ(Inline({Span("un"), Span("believ", "i"), Span("able")}), "un*believ*able");
    CHECK_EQ(Inline({Span("H"), Span("2", ","), Span("O, m"), Span("2", "^"), Span(" "), Span("u", "u"), Span(" "), Span("m", "m")}),
             "H<sub>2</sub>O, m<sup>2</sup> <u>u</u> <mark>m</mark>");
    CHECK_EQ(Inline({Span("a`b", "c"), Span(" "), Span("`", "c"), Span(" "), Span(" ", "c")}), "``a`b`` `` ` `` ` `");
    CHECK_EQ(Inline({Span("x", "bc")}), "**<code>x</code>**");
    CHECK_EQ(Inline({Span("see "), Span("the page", "b", "https://x.org/a_b"), Span(" now")}), "see **[the page](https://x.org/a_b)** now");
    CHECK_EQ(Inline({Span("a ", "", "#x"), Span("b", "b", "#x"), Span(" c", "", "#x")}), "[a **b** c](#x)");
    CHECK_EQ(Inline({Span("https://x.org/?a=1&b", "", "https://x.org/?a=1&b"), Span(" "), Span("a@b.org", "", "mailto:a@b.org")}), "<https://x.org/?a=1&b> <a@b.org>");
    CHECK_EQ(Inline({Span("a", "", "b c(d"), Span(" "), Span("e", "", "f(g)")}), "[a](<b c(d>) [e](f(g))");
    CHECK_EQ(Inline({Span("a ", "b"), Span("$x$", "r"), Span(" b", "b"), Span("<br>", "r"), Span("c")}), "**a $x$ b**<br>c");
    CHECK_EQ(Inline({Span("")}), "");
    CHECK_EQ(Inline({Span("  ", "b")}), "  ");
}

RGUI_TEST("doc.markdown.inline_escapes") {
    const auto text = [](const char* t, InlinePlace place = InlinePlace::Within, bool obsidian = false) { return Inline({Span(t)}, place, obsidian); };
    // What is no syntax where it stands stays as it is.
    for (const char* plain : {"Plain text, with (brackets) - and dashes!", "snake_case_name", "2 * 3 * 4", "5*3", "a < b > c", "a & b", "R&D", "costs $5 and $10",
                              "[x] and [y]", "~5 minutes~", "50% of # - + 1. x", "C:\\Users\\x", "a: b @ c", "5` long", "http:x", "za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87", "a_", "_b", "** x", "x | y"}) {
        CHECK_EQ(text(plain), plain);
    }
    CHECK_EQ(text("a*b*c"), "a\\*b*c");
    CHECK_EQ(text("**a**"), "\\*\\*a**");
    CHECK_EQ(text("_a_"), "\\_a_");
    CHECK_EQ(text("`a`"), "\\`a`");
    CHECK_EQ(text("$x$"), "\\$x$");
    CHECK_EQ(text("[a](b)"), "\\[a](b)");
    CHECK_EQ(text("![a](b)"), "!\\[a](b)");
    CHECK_EQ(text("<b>x</b>"), "&lt;b>x&lt;/b>");
    CHECK_EQ(text("&copy; &nosuch;"), "&amp;copy; &nosuch;");
    CHECK_EQ(text("\\* \\a"), "\\\\* \\a");
    CHECK_EQ(text("~~a~~"), "&#126;&#126;a~~");
    CHECK_EQ(text("see http://x.org"), "see http&#58;//x.org");
    CHECK_EQ(text("me@x.org"), "me&#64;x.org");
    CHECK_EQ(Inline({Span("a]b", "", "u")}), "[a&#93;b](u)");
    CHECK_EQ(Inline({Span("wow!"), Span("a", "", "u")}), "wow\\![a](u)");
    CHECK_EQ(Inline({Span("a*", "b"), Span("*b")}), "**a\\***\\*b");
    CHECK_EQ(Inline({Span("*", "^")}), "<sup>&#42;</sup>");

    const auto line = [&](const char* t) { return text(t, InlinePlace::Line); };
    CHECK_EQ(line("# a"), "\\# a");
    CHECK_EQ(line("#a"), "#a");
    CHECK_EQ(line("- a"), "\\- a");
    CHECK_EQ(line("-a"), "-a");
    CHECK_EQ(line("+ a"), "\\+ a");
    CHECK_EQ(line("* a"), "\\* a");
    CHECK_EQ(line("1. a"), "1\\. a");
    CHECK_EQ(line("12) a"), "12\\) a");
    CHECK_EQ(line("1.5 a"), "1.5 a");
    CHECK_EQ(line("> a"), "&gt; a");
    CHECK_EQ(line("---"), "\\---");
    CHECK_EQ(line("* * *"), "\\* * *");
    CHECK_EQ(line("```"), "\\`\\`\\`");
    CHECK_EQ(line("~~~ a"), "&#126;&#126;&#126; a");
    CHECK_EQ(line("[ ] a"), "\\[ ] a");
    CHECK_EQ(line("[TOC]"), "\\[TOC]");
    CHECK_EQ(line("[a]: b"), "\\[a]: b");
    CHECK_EQ(line("[!NOTE]"), "\\[!NOTE]");
    CHECK_EQ(line("<div class"), "&lt;div class");
    CHECK_EQ(line("$$"), "\\$\\$");
    CHECK_EQ(line("\\pagebreak"), "\\\\pagebreak");
    CHECK_EQ(line("==="), "===");
    CHECK_EQ(line("| a |"), "| a |");
    CHECK_EQ(line("      a"), "   a");

    CHECK_EQ(text("a | b", InlinePlace::Cell), "a \\| b");
    CHECK_EQ(text("a\\|b", InlinePlace::Cell), "a\\\\\\|b");
    CHECK_EQ(Inline({Span("a|b", "c")}, InlinePlace::Cell), "`a\\|b`");
    CHECK_EQ(Inline({Span("a\nb")}, InlinePlace::Cell), "a<br>b");
    CHECK_EQ(text("C #", InlinePlace::Heading), "C \\#");
    CHECK_EQ(text("C#", InlinePlace::Heading), "C#");

    CHECK_EQ(text("==a== [[b]] 5%%", InlinePlace::Within, true), "&#61;&#61;a== \\[[b]] 5&#37;%");
    CHECK_EQ(text("==a== [[b]] 5%%"), "==a== [[b]] 5%%");
}

// Any spans, at any place: the engine's parser reads them back.
RGUI_TEST("doc.markdown.inline_reads_back") {
    static const char* const kAlphabet[] = {"*", "*", "_", "_", "`", "`", "~", "~~", "[", "]", "(", ")", "](", "<", ">", "&", "\\", "$", "$$", "|", "!", "#", "-", "+", "=", "==", ":", "@",
                                            ".", "1", "1.", "a", "b", "B", " ", " ", " ", "  ", "\t", "^", "%%", "[[", "]]", "copy;", "&copy;", "http://", "https://a.b/c_d", "x@y.zz",
                                            "<b>", "</", "<!--", "-->", "<br>", "\xC5\xBC", "\xE2\x82\xAC", "\xF0\x9F\x98\x80", "word", "word ", " two words "};
    static const char* const kLinks[] = {"", "", "", "", "", "https://x.org/a_(b)?c=1&d", "#a b", "u*v", "mailto:x@y.zz", "https://a.b/c_d", "x|y", "a\\b<c>", "$1", "a==b=="};
    Random random{7};
    size_t failures = 0;
    for (int round = 0; round < 20000 && failures < 12; round++) {
        std::vector<InlineSpan> spans(random(6) + 1);
        const bool busy = random(3) != 0;
        for (InlineSpan& span : spans) {
            for (uint32_t i = random(busy ? 6 : 3) + 1; i > 0; i--) span.text += kAlphabet[random(std::size(kAlphabet))];
            if (random(2)) {
                span.bold = random(3) == 0;
                span.italic = random(3) == 0;
                span.strike = random(5) == 0;
                span.underline = random(7) == 0;
                span.mark = random(8) == 0;
                span.code = random(5) == 0;
                span.script = random(9) == 0 ? (random(2) ? 1 : -1) : 0;
            }
            span.link = kLinks[random(std::size(kLinks))];
            if (random(12) == 0) span.text = span.link;
        }
        const InlinePlace place = static_cast<InlinePlace>(random(4));
        const bool obsidian = random(3) == 0;
        const std::string markdown = Inline(spans, place, obsidian);
        const engine::KeepSymbolsScope symbols(true);
        const engine::DialectScope dialect(obsidian ? TinyPdf::MarkdownDialect::Obsidian : TinyPdf::MarkdownDialect::GitHub);
        Shown wanted = Wanted(spans);
        std::string source = markdown, problem;
        if (place == InlinePlace::Line) {
            // The only paragraph of a document.
            const std::vector<engine::Block> blocks = engine::ParseMarkdown(markdown);
            Trim(wanted);
            if (blocks.size() == 1 && blocks[0].type == engine::BlockType::Paragraph) source = blocks[0].text;
            else if (!blocks.empty() || !wanted.text.empty()) problem = "no paragraph";
            else source.clear();
        } else if (place == InlinePlace::Heading) {
            const std::vector<engine::Block> blocks = engine::ParseMarkdown("# " + markdown);
            Trim(wanted);
            // The parser keeps a heading's text alone.
            if (blocks.size() != 1 || blocks[0].type != engine::BlockType::Heading) problem = "no heading";
            else if (blocks[0].text != wanted.text) problem = "heading \"" + blocks[0].text + "\"";
        } else if (place == InlinePlace::Cell) {
            const std::vector<engine::Block> blocks = engine::ParseMarkdown("| a | b |\n|---|---|\n| " + markdown + " | z |\n");
            Trim(wanted);
            if (blocks.size() != 1 || blocks[0].type != engine::BlockType::Table || blocks[0].rows.size() != 2 || blocks[0].rows[1][1] != "z") problem = "no cell";
            else source = blocks[0].rows[1][0];
        } else if (obsidian) {
            engine::RewriteObsidian(markdown, source);
        }
        if (problem.empty() && place != InlinePlace::Heading) {
            Shown read = Read(source);
            if (place != InlinePlace::Within) Trim(read);
            problem = Difference(wanted, read);
        }
        if (problem.empty()) continue;
        failures++;
        std::string given;
        for (const InlineSpan& s : spans) {
            given += "{" + s.text + "|" + (s.bold ? "b" : "") + (s.italic ? "i" : "") + (s.strike ? "s" : "") + (s.underline ? "u" : "") + (s.mark ? "m" : "") +
                     (s.code ? "c" : "") + (s.script ? "^" : "") + "|" + s.link + "} ";
        }
        rgui::test::Fail(__FILE__, __LINE__, "round " + std::to_string(round) + " place " + std::to_string(int(place)) + (obsidian ? " obsidian" : "") + ": " + problem +
                                                 "\n  spans " + given + "\n  markdown " + markdown);
    }
}

RGUI_TEST("doc.markdown.inline_text") {
    CHECK_EQ(InlineText("a **b** [c](d) `e*` &amp; \\* x<sup>2</sup>"), "a b c e* & * x2");
    CHECK_EQ(InlineText("x $a$ y ![p](q.png) z[^1] `![n](o)`"), "x \xEF\xBF\xBC y \xEF\xBF\xBC z\xEF\xBF\xBC ![n](o)");
    CHECK_EQ(InlineText("a  \nb\nc<br>d [![p](q)](r)"), "a\nb c\nd \xEF\xBF\xBC");
}

RGUI_TEST("bench.doc_markdown_inline") {
    const std::vector<InlineSpan> plain = {Span("Lorem ipsum dolor sit amet, consectetur adipiscing elit, sed do eiusmod tempor incididunt ut labore et dolore "
                                                "magna aliqua. Ut enim ad minim veniam, quis nostrud exercitation ullamco laboris nisi ut")};
    const std::vector<InlineSpan> styled = {Span("Lorem ipsum "), Span("dolor sit", "b"), Span(" amet, "), Span("consectetur", "i"), Span(" adipiscing (elit), sed do "), Span("eiusmod", "c"),
                                            Span(" tempor "), Span("incididunt ut", "", "https://example.com/a_b"), Span(" labore & dolore * magna_aliqua. Ut enim ad minim veniam, quis nostrud "),
                                            Span("exercitation", "bi"), Span(" ullamco")};
    for (const auto* spans : {&plain, &styled}) {
        size_t size = 0;
        double best = 1e9;
        for (int round = 0; round < 20; round++) {
            const auto start = std::chrono::steady_clock::now();
            for (int i = 0; i < 1000; i++) size += Inline(*spans, InlinePlace::Line).size();
            best = std::min(best, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / 1000);
        }
        std::fprintf(stderr, "bench.doc_markdown_inline: %s, %zu bytes: %.2f us\n", spans == &plain ? "plain" : "styled", size / 20000, best);
    }
}

// ---- documents ------------------------------------------------------------------------------------------------

namespace {

using Parts = std::vector<std::pair<std::string, std::string>>;

const std::string& PartOf(const Parts& parts, std::string_view name) {
    static const std::string kNone;
    for (const auto& part : parts) {
        if (part.first == name) return part.second;
    }
    return kNone;
}

Package PackageOf(const Parts& parts) {
    Package package;
    for (const auto& part : parts) package.Add(part.first, std::make_shared<const std::string>(part.second));
    return package;
}

// The parts of the file the engine writes, through its ZIP.
Parts Built(const std::string& markdown, const std::string& path, bool epub) {
    TinyPdf::PdfOptions options;
    options.sourcePath = path;
    std::string bytes;
    CHECK((epub ? TinyPdf::BuildEpub(markdown, options, bytes) : TinyPdf::BuildDocx(markdown, options, bytes)).Ok());
    Package package;
    std::string error;
    CHECK(package.Open(std::move(bytes), &error));
    Parts parts;
    for (const std::string& name : package.Names()) {
        const std::shared_ptr<const std::string> part = package.Part(name);
        if (part) parts.push_back({name, *part});
    }
    return parts;
}

std::shared_ptr<const Flow> FlowOf(const Parts& parts, bool epub) {
    Package package = PackageOf(parts);
    std::string error;
    std::shared_ptr<const Flow> flow;
    if (epub) {
        EpubReader reader;
        flow = reader.Read(package, true, &error);
    } else {
        DocxReader reader;
        flow = reader.Read(package, {}, {}, &error);
    }
    if (!flow) {
        rgui::test::Fail(__FILE__, __LINE__, "not read: " + error);
        return std::make_shared<const Flow>();
    }
    CHECK_EQ(CheckFlow(*flow), "");
    return flow;
}

// The folder a document's Markdown and its pictures go to; its path with the file's name.
std::string WriteDocument(const MarkdownDocument& document) {
    static int number = 0;
    const std::filesystem::path folder = std::filesystem::path(rgui::test::BuildDir()) / "markdown-documents" / std::to_string(number++);
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    std::filesystem::create_directories(folder / "images", ec);
    for (const MarkdownDocument::Picture& picture : document.pictures) CHECK(RayoMd::File::WriteAll(folder / picture.name, *picture.bytes));
    CHECK(RayoMd::File::WriteAll(folder / "document.md", document.text));
    return (folder / "document.md").string();
}

// Text runs of one format that follow each other as one, as a reader shows them (the engine starts a run where it
// dropped a link), and the emphasis of spaces at a run's edges taken off.
std::string Joined(const std::string& xml) {
    std::string out, lastFormat;
    out.reserve(xml.size());
    size_t textEnd = std::string::npos;   // in `out`, of a text run that ends there
    const auto add = [&](std::string format, const std::string& text) {
        if (text.empty()) return;
        if (text.find_first_not_of(' ') == std::string::npos) {
            for (const char* emphasis : {"<w:b/><w:bCs/>", "<w:i/><w:iCs/>", "<w:strike/>"}) {
                const size_t at = format.find(emphasis);
                if (at != std::string::npos) format.erase(at, std::string(emphasis).size());
            }
            if (format == "<w:rPr></w:rPr>") format.clear();
        }
        if (textEnd == out.size() && format == lastFormat) out.resize(out.size() - 12);
        else out += "<w:r>" + format + "<w:t>";
        out += text + "</w:t></w:r>";
        lastFormat = format;
        textEnd = out.size();
    };
    for (size_t at = 0; at < xml.size();) {
        const size_t end = xml.compare(at, 5, "<w:r>") == 0 ? xml.find("</w:r>", at) : std::string::npos;
        if (end == std::string::npos) {
            const size_t next = std::min(xml.find("<w:r>", at + 1), xml.size());
            out.append(xml, at, next - at);
            textEnd = std::string::npos;
            at = next;
            continue;
        }
        const std::string run = xml.substr(at + 5, end - at - 5);
        at = end + 6;
        const size_t text = run.compare(0, 7, "<w:rPr>") == 0 ? run.find("</w:rPr>") + 8 : 0;
        const size_t open = run.compare(text, 4, "<w:t") == 0 && (run[text + 4] == '>' || run[text + 4] == ' ') ? run.find('>', text) + 1 : std::string::npos;
        if (open == std::string::npos || run.find("</w:t>", open) + 6 != run.size()) {
            out += "<w:r>" + run + "</w:r>";
            textEnd = std::string::npos;
            continue;
        }
        const std::string format = run.substr(0, text), shown = run.substr(open, run.size() - 6 - open);
        const size_t first = std::min(shown.find_first_not_of(' '), shown.size()), last = shown.find_last_not_of(' ') + 1;
        add(format, shown.substr(0, first));
        if (first < last) {
            add(format, shown.substr(first, last - first));
            add(format, shown.substr(last));
        }
    }
    return out;
}

std::string Around(const std::string& text, size_t at, size_t before, size_t after) {
    const size_t begin = at > before ? at - before : 0;
    return text.substr(begin, at - begin + after);
}

bool ReadsFormulas() { return !OmmlToTex("<m:oMath><m:r><m:t>x</m:t></m:r></m:oMath>").empty(); }

// Without the widths of tables' columns: the engine measures cells as they are written, "&nbsp;" and "````" too.
std::string WithoutGrids(std::string xml) {
    for (size_t at = 0; (at = xml.find("<w:tblGrid>", at)) != std::string::npos;) xml.erase(at, xml.find("</w:tblGrid>", at) - at);
    return xml;
}

// Markdown to DOCX or EPUB, that as Markdown, and that to the format again: the same markup.
std::string RoundTrip(const std::string& name, const std::string& markdown, const std::string& path, bool epub) {
    const Parts first = Built(markdown, path, epub);
    if (!ReadsFormulas() && PartOf(first, "word/document.xml").find("<m:oMath") != std::string::npos) return {};
    const MarkdownDocument document = ToMarkdown(*FlowOf(first, epub));
    const std::string written = WriteDocument(document);
    const Parts second = Built(document.text, written, epub);
    for (const auto& part : first) {
        const bool compared = epub ? part.first.compare(0, 7, "OEBPS/c") == 0 && part.first != "OEBPS/content.opf"
                                   : part.first == "word/document.xml" || part.first == "word/endnotes.xml" || part.first == "word/footnotes.xml";
        if (!compared) continue;
        const std::string again = WithoutGrids(Joined(PartOf(second, part.first))), before = WithoutGrids(Joined(part.second));
        if (again == before) continue;
        const size_t at = static_cast<size_t>(std::mismatch(again.begin(), again.begin() + static_cast<std::ptrdiff_t>(std::min(again.size(), before.size())), before.begin()).first - again.begin());
        const std::string text = document.text.size() > 6000 ? document.text.substr(0, 0) : document.text;
        rgui::test::Fail(__FILE__, __LINE__, name + (epub ? " (epub) " : " (docx) ") + part.first + " differs at " + std::to_string(at) + "\n--- first\n" + Around(before, at, 700, 300) +
                                                 "\n--- second\n" + Around(again, at, 100, 300) + "\n--- markdown\n" + text);
        break;
    }
    return document.text;
}

} // namespace

RGUI_TEST("doc.markdown.round_trips") {
    const std::string path = std::string(rgui::test::SourceDir()) + "/test.md";
    const std::pair<const char*, const char*> documents[] = {
        {"paragraphs", "One **bold** _it_ ~~no~~ `code` <u>un</u> <mark>m</mark> x<sup>2</sup> y<sub>1</sub>.  \nNext line\n\n<div align=\"center\">\n\nmid *dle*\n\n</div>\n\nend\n\n<p align=\"right\">right</p>\n"},
        {"headings", "# One\n\n## Two *x*\n\n## Two\n\n###### Six #\n\n[a](#one) [b](#two-1) [c](#two-x) **[d](https://x.org/a_b?c=1&d)** [`e`](https://x.org)\n"},
        {"lists", "- a\n- b\n  - c\n    - d\n\n    more of c\n- e\n\n  second\n\n  ```\n  code\n\n  x\n  ```\n\ntext\n\n3. x\n4. y\n   1. z\n9. w\n\n- [ ] t\n- [x] u\n  - [ ] v\n- p\n"},
        {"quotes", "> a\n>\n> b\n\n> - c\n>\n> > d\n\ntext\n\n> [!NOTE]\n> alert\n\n> [!CAUTION]\n> - list\n>\n> more\n\n- item\n\n  > quoted\n\n  - deeper\n\n    > > twice\n"},
        {"code", "```\nplain\n\n\ttab  x\n```\n\n```\nanother\n```\n\n```python\ndef f(x):\n    return \"a\"  # c\n```\n\n```diff\n x\n+y\n-z\n```\n\n````\n```\n````\n\n    indented\n"},
        {"tables", "| a | b | c |\n|:--|:-:|--:|\n| 1 | **2** | `x\\|y` |\n| | a<br>b | [l](https://x.org) |\n\n| d | e |\n|---|---|\n| \\| | \\\\ |\n\n- x\n\n  | f | g |\n  |---|---|\n  | 1 | 2 |\n"},
        {"rules and breaks", "a\n\n---\n\nb\n\n\\pagebreak\n\nc\n\n\\pagebreak\n\n# d\n\n- e\n\n\\pagebreak\n\n| f | g |\n|---|---|\n| 1 | 2 |\n"},
        {"pictures", "![alt [x] *y*](assets/rayomd.png)\n\n[![l](assets/rayomd.png)](https://x.org)\n\n<img src=\"assets/rayomd.png\" alt=\"small\" width=\"40\">\n\n![a](assets/rayomd.png) ![b](assets/rayomd.png)\n\n"
                     "![gone](nothing.png)\n\n```mermaid\ngraph TD\n  A[x] --> B\n```\n\n- i\n\n  ![in](assets/rayomd.png)\n"},
        {"notes", "a[^x] b[^y] again[^x]\n\n[^x]: one **b**\n[^y]: two[^z]\n\n    - list\n\n    more\n[^z]: only from two\n"},
        {"contents", "# T\n\n[TOC]\n\n## a\n\n### b\n\ntext\n"},
        {"anchors", "<a id=\"here\"></a>\n\ntext [there](#there) [here](#here) [top](#top)\n\n<a id=\"there\"></a>\n\n## Head\n"},
        {"escapes", "\\# no\n\n\\- no\n\n1\\. no\n\n\\*a\\* \\_b\\_ \\`c\\` \\[d](e) &lt;b> &amp;amp; ~~&#126;~~ \\$x$\n\n&gt; no\n\n\\[ ] no\n\n\\[TOC]\n\n\\\\pagebreak\n"},
    };
    for (const auto& document : documents) RoundTrip(document.first, document.second, path, false);
    if (ReadsFormulas()) {
        RoundTrip("formulas", "Inline $a^2 + \\frac{b}{c}$ and $x$.\n\n$$\n\\sum_{i=1}^{n} i\n$$\n\nIn $$\\int x$$ text, $$y$$, and\n\n$$z$$ after\n\n- a $$b$$\n- $$c$$ d\n\n$y$\n\n| $a$ | b |\n|---|---|\n| $\\alpha$ | c |\n", path, false);
    }
}

RGUI_TEST("doc.markdown.round_trips_of_files") {
    const std::filesystem::path root = std::filesystem::path(rgui::test::SourceDir());
    std::vector<std::filesystem::path> files = {root / "README.md", root / "external/rayomd/README.md"};
    if (ReadsFormulas()) files.push_back(root / "external/rayomd/tester.md");
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(root / "external/rayomd/docs/development", ec)) {
        if (entry.path().extension() == ".md") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    for (const std::filesystem::path& file : files) {
        std::string text;
        if (!RayoMd::File::ReadAll(file, 64u << 20, text)) continue;
        RoundTrip(file.filename().string(), text, file.string(), false);
        // An EPUB leaves out some white space: what is written of it stays the same from there on.
        const MarkdownDocument once = ToMarkdown(*FlowOf(Built(text, file.string(), true), true));
        const MarkdownDocument twice = ToMarkdown(*FlowOf(Built(once.text, WriteDocument(once), true), true));
        if (once.text != twice.text) {
            const size_t at = static_cast<size_t>(std::mismatch(once.text.begin(), once.text.begin() + static_cast<std::ptrdiff_t>(std::min(once.text.size(), twice.text.size())), twice.text.begin()).first - once.text.begin());
            rgui::test::Fail(__FILE__, __LINE__, file.filename().string() + " (epub) once and twice differ\n--- once\n" + Around(once.text, at, 200, 300) + "\n--- twice\n" + Around(twice.text, at, 200, 300));
        }
    }
}

// ---- documents of others ------------------------------------------------------------------------------------------

namespace {

constexpr char kRelationships[] = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";

// A DOCX as Word writes one, around `body`: Word's names of styles, three lists.
Parts WordFile(const std::string& body, const std::string& notes = {}, const std::string& relations = {}) {
    const auto style = [](const char* id, const char* name, const char* more) {
        return std::string("<w:style w:type=\"paragraph\" w:styleId=\"") + id + "\"><w:name w:val=\"" + name + "\"/>" + more + "</w:style>";
    };
    const auto level = [](int at, const char* format, const char* text, int left) {
        return "<w:lvl w:ilvl=\"" + std::to_string(at) + "\"><w:start w:val=\"1\"/><w:numFmt w:val=\"" + format + "\"/><w:lvlText w:val=\"" + text +
               "\"/><w:pPr><w:ind w:left=\"" + std::to_string(left) + "\" w:hanging=\"360\"/></w:pPr></w:lvl>";
    };
    return {{"_rels/.rels", "<Relationships><Relationship Id=\"rId1\" Type=\"" + std::string(kRelationships) + "/officeDocument\" Target=\"word/document.xml\"/></Relationships>"},
            {"word/_rels/document.xml.rels", "<Relationships><Relationship Id=\"n\" Type=\"" + std::string(kRelationships) + "/footnotes\" Target=\"footnotes.xml\"/>"
                                             "<Relationship Id=\"l\" Type=\"x/hyperlink\" Target=\"https://x.org/\" TargetMode=\"External\"/>" + relations + "</Relationships>"},
            {"word/styles.xml", "<w:styles><w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/></w:style>" +
                                    style("Heading1", "heading 1", "<w:pPr><w:outlineLvl w:val=\"0\"/></w:pPr><w:rPr><w:b/></w:rPr>") +
                                    style("Heading2", "heading 2", "<w:pPr><w:outlineLvl w:val=\"1\"/></w:pPr>") + style("Title", "Title", "") +
                                    style("Quote", "Quote", "<w:rPr><w:i/></w:rPr>") + style("ListParagraph", "List Paragraph", "<w:pPr><w:ind w:left=\"720\"/></w:pPr>") +
                                    style("Own", "Own Heading", "<w:pPr><w:outlineLvl w:val=\"2\"/></w:pPr>") + "</w:styles>"},
            {"word/numbering.xml", "<w:numbering><w:abstractNum w:abstractNumId=\"0\">" + level(0, "bullet", "\xEF\x82\xB7", 720) + level(1, "bullet", "o", 1440) +
                                       "</w:abstractNum><w:abstractNum w:abstractNumId=\"1\">" + level(0, "decimal", "%1.", 720) + level(1, "lowerLetter", "%2.", 1440) +
                                       "</w:abstractNum><w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num><w:num w:numId=\"2\"><w:abstractNumId w:val=\"1\"/></w:num></w:numbering>"},
            {"word/footnotes.xml", "<w:footnotes><w:footnote w:type=\"separator\" w:id=\"-1\"><w:p/></w:footnote>" + notes + "</w:footnotes>"},
            {"word/media/image1.png", std::string("\x89PNG\r\n\x1a\n\0\0\0\rIHDR\0\0\0\x20\0\0\0\x10\x08\x06\0\0\0", 29) + "rest"},
            {"word/document.xml", "<w:document><w:body>" + body + "<w:sectPr><w:pgSz w:w=\"12240\" w:h=\"15840\"/></w:sectPr></w:body></w:document>"}};
}
std::string Para(const std::string& runs, const std::string& properties = {}) {
    return "<w:p>" + (properties.empty() ? std::string() : "<w:pPr>" + properties + "</w:pPr>") + runs + "</w:p>";
}
std::string R(const std::string& text, const std::string& properties = {}) {
    return "<w:r>" + (properties.empty() ? std::string() : "<w:rPr>" + properties + "</w:rPr>") + "<w:t xml:space=\"preserve\">" + text + "</w:t></w:r>";
}
std::string Styled(const char* style) { return std::string("<w:pStyle w:val=\"") + style + "\"/>"; }
std::string Listed(int list, int level) {
    return Styled("ListParagraph") + "<w:numPr><w:ilvl w:val=\"" + std::to_string(level) + "\"/><w:numId w:val=\"" + std::to_string(list) + "\"/></w:numPr>";
}
std::string TableOf(const std::string& rows, int columns) {
    std::string grid;
    for (int i = 0; i < columns; i++) grid += "<w:gridCol w:w=\"2000\"/>";
    return "<w:tbl><w:tblPr/><w:tblGrid>" + grid + "</w:tblGrid>" + rows + "</w:tbl>";
}
std::string CellOf(const std::string& content, const std::string& properties = {}) {
    return "<w:tc>" + (properties.empty() ? std::string() : "<w:tcPr>" + properties + "</w:tcPr>") + content + "</w:tc>";
}

std::string FromWord(const std::string& body, const std::string& notes = {}, const std::string& relations = {}) {
    return ToMarkdown(*FlowOf(WordFile(body, notes, relations), false)).text;
}

} // namespace

RGUI_TEST("doc.markdown.word_text") {
    // Runs cut in the middle of words, direct bold, a heading in bold, one by its outline level alone.
    CHECK_EQ(FromWord(Para(R("The title"), Styled("Title")) + Para(R("Chap") + R("ter"), Styled("Heading1")) + Para(R("Own"), Styled("Own")) + Para(R("")) + Para("") +
                      Para(R("Some te") + R("xt, bo", "<w:b/>") + R("ld ", "<w:b/>") + R("and ") + R("it", "<w:i/>") + R("alics", "<w:i/>") + "<w:r><w:tab/></w:r>" + R("a*b*") + R("."))),
             "# The title\n\n# Chapter\n\n### Own\n\nSome te**xt, bold** and _italics_ a\\*b*.\n");
    CHECK_EQ(FromWord(Para(R("All bold", "<w:b/>"), "<w:rPr><w:b/></w:rPr>") + Para(R("mid"), "<w:jc w:val=\"center\"/>") + Para(R("dle"), "<w:jc w:val=\"center\"/>") + Para(R("end"))),
             "**All bold**\n\n<div align=\"center\">\n\nmid\n\ndle\n\n</div>\n\nend\n");
    // A line break, a page break, a link by field, a highlighted and an underlined word.
    CHECK_EQ(FromWord(Para(R("a") + "<w:r><w:br/></w:r>" + R("b") + "<w:r><w:br w:type=\"page\"/></w:r>") + Para(R("c ", "<w:highlight w:val=\"yellow\"/>") + R("d", "<w:u w:val=\"single\"/>")) +
                      Para("<w:hyperlink r:id=\"l\">" + R("si", "<w:u w:val=\"single\"/>") + R("te") + "</w:hyperlink>")),
             "a<br>b\n\n\\pagebreak\n\n<mark>c </mark><u>d</u>\n\n[site](https://x.org/)\n");
    // Paragraphs in a typewriter font as code, with an empty line; one word in it inline.
    const std::string mono = "<w:rFonts w:ascii=\"Consolas\" w:hAnsi=\"Consolas\"/>";
    CHECK_EQ(FromWord(Para(R("int a;", mono)) + Para("", "<w:rPr>" + mono + "</w:rPr>") + Para(R("  b(*a);", mono)) + Para(R("text ") + R("x_y", mono))),
             "```\nint a;\n\n  b(*a);\n```\n\ntext `x_y`\n");
    CHECK_EQ(FromWord(Para(R("wise"), Styled("Quote")) + Para(R("words"), Styled("Quote")) + Para(R("me"))), "> _wise_\n>\n> _words_\n\nme\n");
    CHECK_EQ(FromWord(Para("", "<w:pBdr><w:bottom w:val=\"single\" w:sz=\"6\"/></w:pBdr>") + Para(R("a"))), "---\n\na\n");
    // Links inside the document go to a heading's anchor, or to one made for them.
    const auto mark = [](int id, const char* name) { return "<w:bookmarkStart w:id=\"" + std::to_string(id) + "\" w:name=\"" + name + "\"/><w:bookmarkEnd w:id=\"" + std::to_string(id) + "\"/>"; };
    CHECK_EQ(FromWord(Para("<w:hyperlink w:anchor=\"_Ref1\">" + R("one") + "</w:hyperlink> <w:hyperlink w:anchor=\"spot\">" + R("two") + "</w:hyperlink><w:hyperlink w:anchor=\"none\">" + R("three") + "</w:hyperlink>") +
                      Para(mark(1, "_Ref1") + mark(2, "unused") + R("A Heading!"), Styled("Heading2")) + Para(mark(3, "spot") + R("here"))),
             "[one](#a-heading)[two](#spot)three\n\n## A Heading!\n\n<a id=\"spot\"></a>\n\nhere\n");
}

RGUI_TEST("doc.markdown.word_lists_and_tables") {
    CHECK_EQ(FromWord(Para(R("a"), Listed(1, 0)) + Para(R("b"), Listed(1, 1)) + Para(R("c"), Listed(1, 0)) + Para(R("more of c"), "<w:ind w:left=\"720\"/>") + Para(R("one"), Listed(2, 0)) +
                      Para(R("two"), Listed(2, 0)) + Para(R("deep"), Listed(2, 1)) + Para(R("text")) + Para(R("three"), Listed(2, 0))),
             "- a\n  - b\n- c\n\n  more of c\n\n1. one\n2. two\n   1. deep\n\ntext\n\n3. three\n");
    CHECK_EQ(FromWord(Para(R("deep first"), Listed(1, 1)) + Para(R("then"), Listed(1, 0))), "- deep first\n- then\n");
    // Merged cells spread out, a nested table and a list as their text, columns as they are aligned.
    const std::string right = "<w:jc w:val=\"right\"/>";
    CHECK_EQ(FromWord(TableOf("<w:tr>" + CellOf(Para(R("a", "<w:b/>"))) + CellOf(Para(R("b"), right), "<w:gridSpan w:val=\"2\"/>") + "</w:tr><w:tr>" + CellOf(Para(R("x")), "<w:vMerge w:val=\"restart\"/>") +
                                  CellOf(Para(R("1"), right)) + CellOf(Para(R("p")) + Para(R("q|r")) + Para(R("s"), Listed(1, 0))) + "</w:tr><w:tr>" + CellOf(Para(""), "<w:vMerge/>") +
                                  CellOf(TableOf("<w:tr>" + CellOf(Para(R("i"))) + CellOf(Para(R("j"))) + "</w:tr>", 2) + Para("")) + "</w:tr>", 3)),
             "| a | b |  |\n| --- | --: | --- |\n| x | 1 | p<br>q\\|r<br>\xE2\x80\xA2 s |\n|  | i<br>j |  |\n");
    // A table of one column is a frame: what it holds stands without it.
    CHECK_EQ(FromWord(TableOf("<w:tr>" + CellOf(Para(R("framed")) + Para(R("two"))) + "</w:tr>", 1) + Para(R("after"))), "framed\n\ntwo\n\nafter\n");
}

RGUI_TEST("doc.markdown.word_notes_and_pictures") {
    const std::string note = "<w:footnote w:id=\"2\"><w:p>" + R("", "<w:vertAlign w:val=\"superscript\"/>") + "<w:r><w:footnoteRef/></w:r>" + R(" The note") + "</w:p>" + Para(R("goes on")) + "</w:footnote>" +
                             "<w:footnote w:id=\"5\"><w:p><w:r><w:footnoteRef/></w:r>" + R(" 1. x") + "</w:p></w:footnote>";
    CHECK_EQ(FromWord(Para(R("b") + "<w:r><w:footnoteReference w:id=\"5\"/></w:r>" + R(" a") + "<w:r><w:footnoteReference w:id=\"2\"/></w:r>" + R(".")), note),
             "b[^1] a[^2].\n\n[^1]: 1\\. x\n\n[^2]: The note\n\n    goes on\n");

    const auto picture = [](int wide, int high, const char* alt) {
        return "<w:r><w:drawing><wp:inline><wp:extent cx=\"" + std::to_string(wide * 9525) + "\" cy=\"" + std::to_string(high * 9525) + "\"/><wp:docPr id=\"1\" name=\"p\" descr=\"" + alt +
               "\"/><a:graphic><a:graphicData><pic:pic><pic:blipFill><a:blip r:embed=\"i\"/></pic:blipFill></pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r>";
    };
    const std::string relation = "<Relationship Id=\"i\" Type=\"x/image\" Target=\"media/image1.png\"/>";
    const auto flow = FlowOf(WordFile(Para(picture(32, 16, "own size")) + Para(picture(64, 32, "a big one")) + Para(R("in ") + picture(32, 16, "l[i]ne") + R(" text")), {}, relation), false);
    const MarkdownDocument document = ToMarkdown(*flow, "images/my report-");
    CHECK_EQ(document.text, "![own size](<images/my report-1.png>)\n\n<img src=\"images/my report-1.png\" alt=\"a big one\" width=\"64\">\n\n"
                            "in ![l\\[i&#93;ne](<images/my report-1.png>) text\n");
    CHECK_EQ(document.pictures.size(), 1u);
    if (document.pictures.size() == 1) CHECK_EQ(document.pictures[0].name, "images/my report-1.png");
}

RGUI_TEST("doc.markdown.epub_round_trips") {
    const std::string path = std::string(rgui::test::SourceDir()) + "/test.md";
    RoundTrip("text", "# One\n\nText **bold** _it_ ~~no~~ `c` <u>u</u> <mark>m</mark> x<sup>2</sup>  \nnext [l](#two) [x](https://x.org)\n\n## Two\n\n<div align=\"center\">\n\nmid\n\n</div>\n\nend\n\n---\n\nz\n", path, true);
    RoundTrip("lists", "- a\n- b\n  - c\n\n    more\n- [ ] t\n- [x] u\n\ntext\n\n3. x\n4. y\n   1. z\n9. w\n", path, true);
    RoundTrip("quotes", "> a\n>\n> - b\n>\n> > c\n\n> [!WARNING]\n> care\n\n- i\n\n  > q\n", path, true);
    RoundTrip("code", "```\na\n\n\tb\n```\n\n```python\ndef f(x):\n    return \"a\"  # c\n```\n\n```diff\n x\n+y\n-z\n```\n\n```\nlast\n```\n", path, true);
    RoundTrip("tables", "| a | b | c |\n|:--|:-:|--:|\n| 1 | **2** | `x\\|y` |\n", path, true);
    RoundTrip("chapters", "a\n\n\\pagebreak\n\n# b\n\n\\pagebreak\n\nc[^1] d[^x]\n\n[^1]: one\n[^x]: two\n\n    three\n", path, true);
    RoundTrip("pictures", "![p](assets/rayomd.png)\n\n```mermaid\ngraph TD\n  A --> B\n```\n\n<img src=\"assets/rayomd.png\" alt=\"s\" width=\"40\">\n", path, true);
}

RGUI_TEST("bench.doc_markdown") {
    std::string markdown;
    for (int i = 0; markdown.size() < 900000; i++) {
        markdown += "## Heading " + std::to_string(i) + "\n\nLorem ipsum dolor sit amet, **consectetur** adipiscing elit, sed do `eiusmod` tempor [incididunt](https://example.com) ut "
                    "labore et dolore magna aliqua. Ut enim ad minim veniam, quis *nostrud* exercitation ullamco laboris nisi ut aliquip.\n\n- one item\n- another *item*\n\n"
                    "```c\nint main(void) {\n    return 0;  // nothing\n}\n```\n\n| a | b |\n|---|---|\n| cell | cell |\n\n> A quote of some words\n\n";
    }
    const Parts parts = Built(markdown, "x.md", false);
    const auto flow = FlowOf(parts, false);
    double best = 1e9;
    size_t size = 0;
    for (int round = 0; round < 10; round++) {
        const auto start = std::chrono::steady_clock::now();
        size = ToMarkdown(*flow).text.size();
        best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    std::fprintf(stderr, "bench.doc_markdown: a document.xml of %zu bytes to %zu bytes of Markdown in %.1f ms\n", PartOf(parts, "word/document.xml").size(), size, best);
}

RGUI_TEST("doc.markdown.hostile") {
    const auto start = std::chrono::steady_clock::now();
    const auto repeat = [](const std::string& text, size_t size) {
        std::string out;
        while (out.size() < size) out += text;
        return out;
    };
    // Text of nothing but openers, each of which looks for its end.
    for (const char* text : {"http://a(", "*a ", "`", "`a``", "[", "[a](", "![", "$a ", "~~a ", "<a ", "a@b.c", "\\", "&#", "_*", "**a", "]", ")(", "==a ", "[[", "%%", "^a", "#", "|"}) {
        for (const bool obsidian : {false, true}) CHECK(Inline({Span(repeat(text, 200000))}, InlinePlace::Line, obsidian).size() <= 2200000);
        InlineText(repeat(text, 200000));
    }
    std::vector<InlineSpan> spans;
    for (int i = 0; i < 50000; i++) spans.push_back(Span("a", i % 2 ? "b" : i % 3 ? "i" : "bis", i % 5 ? "" : "#x"));
    CHECK(!Inline(spans).empty());
    // Quotes and lists deeper than the engine reads: their marks do not add up to more than their text.
    const auto page = [&](const std::string& body) {
        return ToMarkdown(*FlowOf({{"META-INF/container.xml", "<container><rootfiles><rootfile full-path=\"p.opf\"/></rootfiles></container>"},
                                   {"p.opf", "<package><manifest><item id=\"a\" href=\"a.xhtml\"/></manifest><spine><itemref idref=\"a\"/></spine></package>"},
                                   {"a.xhtml", "<html><body>" + body + "</body></html>"}}, true)).text;
    };
    CHECK(page(repeat("<blockquote><ul><li>", 4000) + repeat("<p>x</p>", 200000) + repeat("</li></ul></blockquote>", 4600)).size() < 5000000);
    CHECK(page(repeat("<a id=\"a\"/><a href=\"#a\"><p>y</p></a>", 400000)).size() < 4000000);
    CHECK(page("<table>" + repeat("<tr><td rowspan=\"9\">x</td></tr>", 300000) + "</table>").size() < 9000000);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(120));
    std::fprintf(stderr, "doc.markdown.hostile: %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
}
