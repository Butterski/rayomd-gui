// SPDX-License-Identifier: Apache-2.0
// Editing on the DOCX page (app/pageeditor.h): keys on the page against the Markdown they make and what
// the page then shows, built by the engine and read back as the preview does.
#include "app_harness.h"
#include "runner.h"

#include "app/flowbuild.h"
#include "app/pageeditor.h"
#include "ui/texteditor.h"

#include <cstdio>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace {

using rgui::Key;
using rgui::PageEditor;
using rgui::doc::TextPosition;

// An editor with its page, built again after every step as the preview would.
class Rig {
public:
    explicit Rig(std::string_view markdown, bool obsidian = false) : page(editor), builder_(rgui::test::DocFonts()) {
        if (obsidian) options_.dialect = TinyPdf::MarkdownDialect::Obsidian;
        page.SetObsidian(obsidian);
        // "|" is where the caret starts, "^" where the selection does.
        std::string text(markdown);
        size_t caret = text.find('\x01'), anchor = text.find('\x02');
        if (anchor != std::string::npos) {
            text.erase(anchor, 1);
            if (caret != std::string::npos && caret > anchor) caret--;
        }
        if (caret != std::string::npos) {
            text.erase(caret, 1);
            if (anchor != std::string::npos && anchor > caret) anchor--;
        }
        editor.SetText(text);
        editor.SetLayout(500, 400, 8, 16);
        if (caret == std::string::npos) caret = 0;
        editor.Select(anchor == std::string::npos ? caret : anchor, caret);
        Build();
    }

    void Build() {
        for (int i = 0; i < 4; i++) {
            const rgui::doc::Ghost ghost = page.GhostOf();
            std::string text = editor.CopyText();
            if (ghost.at != rgui::doc::kNoSource) text.insert(ghost.at, PageEditor::kGhost);
            const auto result = builder_.Build(text, options_, rgui::ExportFormat::Docx, 0, ghost);
            CHECK(result.map != nullptr);
            page.SetMap(result.map, editor.Revision());
            page.Sync(nullptr);
            if (page.Current() && page.GhostOf().at == ghost.at) return;
        }
    }

    Rig& Press(Key key, uint8_t mods = 0) {
        page.Key(key, mods, nullptr, 600);
        Build();
        return *this;
    }
    Rig& Type(std::string_view text) {
        for (size_t i = 0; i < text.size();) {
            size_t length = 1;
            while (i + length < text.size() && (static_cast<unsigned char>(text[i + length]) & 0xC0) == 0x80) length++;
            page.Type(text.substr(i, length));
            i += length;
            Build();
        }
        return *this;
    }
    // Several characters before the next build comes.
    Rig& TypeFast(std::string_view text) {
        for (const char c : text) page.Type(std::string_view(&c, 1));
        Build();
        return *this;
    }

    std::string Markdown() const { return editor.CopyText(); }

    // The page's own text: a line a paragraph, "|" at the caret, "[" and "]" around a selection, a mark for
    // what the paragraph is.
    std::string Page() const {
        const rgui::doc::PageMap& map = *page.Map();
        std::string out;
        TextPosition begin, end;
        const bool selected = page.Selection(begin, end);
        const rgui::doc::Layout& layout = map.Of();
        for (uint32_t part = 0; part < layout.parts.size(); part++) {
            const rgui::doc::Chunk& chunk = *layout.parts[part]->chunk;
            for (uint32_t i = 0; i < chunk.paragraphs.size(); i++) {
                const rgui::doc::Paragraph& p = chunk.paragraphs[i];
                const rgui::doc::ParagraphStyle& style = layout.flow->styles->paragraphs[p.style];
                if (!p.sourced && p.textBegin == p.textEnd) continue;   // behind a last table
                if (!out.empty()) out += '\n';
                switch (style.role) {
                case rgui::doc::Role::Heading: out += "h" + std::to_string(style.level) + " "; break;
                case rgui::doc::Role::Quote: out += "> "; break;
                case rgui::doc::Role::Code: out += "` "; break;
                case rgui::doc::Role::Rule: out += "---"; break;
                default: break;
                }
                if (p.item) {
                    const auto& level = layout.flow->lists[p.list].levels[p.listLevel];
                    out += std::string(p.listLevel, ' ') + (level.ordered ? "1. " : "* ");
                }
                for (uint32_t at = p.textBegin; at <= p.textEnd; at++) {
                    const TextPosition here{part, i, at};
                    if (selected && here == begin) out += '[';
                    if (selected && here == end) out += ']';
                    if (!selected && here == page.Caret()) out += '|';
                    if (at == p.textEnd) break;
                    if (chunk.text.compare(at, 3, PageEditor::kGhost) == 0) {
                        at += 2;
                        if (!selected && (TextPosition{part, i, at + 1} == page.Caret()) && at + 1 != p.textEnd) out += '|';
                        continue;
                    }
                    out += chunk.text[at] == '\n' ? '/' : chunk.text[at];
                }
            }
        }
        return out;
    }

    rgui::ui::TextEditor editor;
    PageEditor page;

private:
    rgui::FlowBuilder builder_;
    TinyPdf::PdfOptions options_;
};

constexpr uint8_t kCtrl = rgui::kModCtrl;
constexpr uint8_t kShift = rgui::kModShift;

} // namespace

RGUI_TEST("app.pageedit.typing") {
    CHECK_EQ(Rig("\x01").Type("Hi there").Markdown(), "Hi there");
    CHECK_EQ(Rig("a \x01" "b").Type("x").Page(), "a x|b");
    // What is typed is what shows.
    for (const std::string_view text : {"2*3*4", "a_b_c", "**x**", "`x`", "[a](b)", "<b>x</b>", "&amp;", "a\\*b", "~~x~~", "$x$", "# x", "- x", "1. x", "> x",
                                        "| a |", "---", "===", "[x]: y", "\\", "a & b < c > d", "100%", "f(x) = [1, 2]", "x^2^", "__init__", "~", "$5 and $6"}) {
        Rig rig("Text \x01.");
        rig.Type(text);
        CHECK_EQ(rig.Page(), "Text " + std::string(text) + "|.");
    }
    // In the format of the text before it.
    CHECK_EQ(Rig("**bo\x01ld** x").Type("l").Markdown(), "**bolld** x");
    CHECK_EQ(Rig("**bold\x01** x").Type("er").Markdown(), "**bolder** x");
    CHECK_EQ(Rig("a **b\x01** c").Type(" d").Markdown(), "a **b d** c");
    CHECK_EQ(Rig("`co\x01" "de`").Type("*").Markdown(), "`co*de`");
    // Before the next build.
    CHECK_EQ(Rig("abc\x01").TypeFast("def ghi*j").Page(), "abcdef ghi*j|");
    // Over a selection.
    CHECK_EQ(Rig("one \x02two\x01 three").Type("2").Page(), "one 2| three");
}

RGUI_TEST("app.pageedit.blocks_typed") {
    CHECK_EQ(Rig("\x01").Type("# Title").Markdown(), "# Title");
    CHECK_EQ(Rig("a\n\n\x01").Type("- one").Page(), "a\n* one|");
    CHECK_EQ(Rig("\x01").Type("1. one").Page(), "1. one|");
    CHECK_EQ(Rig("\x01").Type("> quote").Page(), "> quote|");
    CHECK_EQ(Rig("\x01").Type("[ ] task").Markdown(), "- [ ] task");
    CHECK_EQ(Rig("\x01").Type("- [x] done").Markdown(), "- [x] done");
    CHECK_EQ(Rig("\x01").Type("---").Press(Key::Enter).Type("x").Page(), "---\nx|");
    CHECK_EQ(Rig("\x01").Type("```c").Press(Key::Enter).Type("int x;").Markdown(), "```c\nint x;\n```");
}

RGUI_TEST("app.pageedit.enter") {
    CHECK_EQ(Rig("one\x01two").Press(Key::Enter).Markdown(), "one\n\ntwo");
    CHECK_EQ(Rig("one \x01two").Press(Key::Enter).Page(), "one\n|two");
    CHECK_EQ(Rig("one\x01").Press(Key::Enter).Type("two").Page(), "one\ntwo|");
    CHECK_EQ(Rig("one\x01\n\nthree").Press(Key::Enter).Type("two").Page(), "one\ntwo|\nthree");
    CHECK_EQ(Rig("one\x01\n- b").Press(Key::Enter).Type("two").Page(), "one\ntwo|\n* b");
    CHECK_EQ(Rig("# He\x01" "ad").Press(Key::Enter).Page(), "h1 He\n|ad");
    CHECK_EQ(Rig("# Head\x01").Press(Key::Enter).Type("x").Page(), "h1 Head\nx|");
    CHECK_EQ(Rig("Head\x01\n====\ny").Press(Key::Enter).Type("x").Page(), "h1 Head\nx|\ny");
    CHECK_EQ(Rig("- a\x01\n- b").Press(Key::Enter).Type("x").Page(), "* a\n* x|\n* b");
    CHECK_EQ(Rig("- a\x01\n- b").Press(Key::Enter).Press(Key::Enter).Type("x").Page(), "* a\nx|\n* b");
    CHECK_EQ(Rig("1. a\x01\n2. b\n3. c").Press(Key::Enter).Type("x").Markdown(), "1. a\n2. x\n3. b\n4. c");
    CHECK_EQ(Rig("- [x] a\x01").Press(Key::Enter).Type("b").Markdown(), "- [x] a\n- [ ] b");
    CHECK_EQ(Rig("> a\x01").Press(Key::Enter).Type("b").Page(), "> a\n> b|");
    CHECK_EQ(Rig("> a\x01").Press(Key::Enter).Press(Key::Enter).Type("b").Page(), "> a\nb|");
    CHECK_EQ(Rig("```\na\x01" "b\n```").Press(Key::Enter).Page(), "` a\n` |b");
    CHECK_EQ(Rig("```\na\x01\n```\n\nz").Press(Key::Enter).Press(Key::Enter).Type("x").Page(), "` a\nx|\nz");
    // Styles go on on both sides.
    CHECK_EQ(Rig("**bo\x01ld** x").Press(Key::Enter).Markdown(), "**bo**\n\n**ld** x");
    CHECK_EQ(Rig("a [li\x01nk](u) b").Press(Key::Enter).Markdown(), "a [li](u)\n\n[nk](u) b");
    CHECK_EQ(Rig("a b\x01").Press(Key::Enter, kShift).Type("c").Page(), "a b/c|");
    CHECK_EQ(Rig("| a\x01 | b |\n|---|---|\n| c | d |").Press(Key::Enter).Type("x").Markdown(), "| a<br>x | b |\n|---|---|\n| c | d |");
}

RGUI_TEST("app.pageedit.erasing") {
    CHECK_EQ(Rig("abc\x01").Press(Key::Backspace).Page(), "ab|");
    CHECK_EQ(Rig("a\\*\x01" "b").Press(Key::Backspace).Markdown(), "ab");
    CHECK_EQ(Rig("a &amp;\x01 b").Press(Key::Backspace).Page(), "a | b");
    CHECK_EQ(Rig("a **b\x01** c").Press(Key::Backspace).Markdown(), "a  c");
    CHECK_EQ(Rig("a [b\x01](u) c").Press(Key::Backspace).Markdown(), "a  c");
    CHECK_EQ(Rig("a **\x01" "b** c").Press(Key::Delete).Markdown(), "a  c");
    CHECK_EQ(Rig("one\n\n\x01two").Press(Key::Backspace).Page(), "one|two");
    CHECK_EQ(Rig("one\x01\n\ntwo").Press(Key::Delete).Page(), "one|two");
    CHECK_EQ(Rig("one\n\n\x01").Press(Key::Backspace).Page(), "one|");
    CHECK_EQ(Rig("a\n- \x01item").Press(Key::Backspace).Page(), "a\n|item");
    CHECK_EQ(Rig("- a\n- \x01" "b\n- c").Press(Key::Backspace).Page(), "* a\n|b\n* c");
    CHECK_EQ(Rig("- a\n- \x01" "b\n- c").Press(Key::Backspace).Press(Key::Backspace).Page(), "* a|b\n* c");
    CHECK_EQ(Rig("- a\n  - \x01" "b").Press(Key::Backspace).Page(), "* a\n* |b");
    CHECK_EQ(Rig("# \x01Head").Press(Key::Backspace).Markdown(), "Head");
    CHECK_EQ(Rig("a\n\n> \x01q").Press(Key::Backspace).Page(), "a\n|q");
    CHECK_EQ(Rig("**one**\n\n**\x01two**").Press(Key::Backspace).Page(), "one|two");
    CHECK_EQ(Rig("a\n\n---\n\n\x01" "b").Press(Key::Backspace).Page(), "a\n|b");
    CHECK_EQ(Rig("```\na\n\x01" "b\n```").Press(Key::Backspace).Page(), "` a|b");
    // Words.
    CHECK_EQ(Rig("one two\x01").Press(Key::Backspace, kCtrl).Page(), "one |");
    CHECK_EQ(Rig("\x01one two").Press(Key::Delete, kCtrl).Page(), "|two");
    // Selections.
    CHECK_EQ(Rig("one \x02two \x01three").Press(Key::Backspace).Page(), "one |three");
    CHECK_EQ(Rig("a **b\x02" "c** d *e\x01" "f*").Press(Key::Delete).Page(), "a b|f");
    CHECK_EQ(Rig("on\x02" "e\n\ntwo\n\nth\x01ree").Press(Key::Backspace).Page(), "on|ree");
    CHECK_EQ(Rig("\x02one\n\n\x01two").Press(Key::Backspace).Page(), "|two");
    CHECK_EQ(Rig("a\n\n\x02- x\n- \x01y").Press(Key::Backspace).Page(), "a\n* |y");
    CHECK_EQ(Rig("| a\x02" "b | c |\n|---|---|\n| d | e\x01" "f |").Press(Key::Delete).Page(), "a|\n\n\nf");
    CHECK_EQ(Rig("x\x02y\n\n```\nab\x01" "c\n```").Press(Key::Delete).Page(), "x|\n` c");
}

RGUI_TEST("app.pageedit.undo") {
    Rig rig("one\n\ntwo\x01");
    rig.Press(Key::Enter).Type("three").Press(Key::B, kCtrl).Type("x");
    for (int i = 0; i < 10; i++) rig.Press(Key::Z, kCtrl);
    CHECK_EQ(rig.Markdown(), "one\n\ntwo");
}

RGUI_TEST("app.pageedit.styles") {
    CHECK_EQ(Rig("one \x02two\x01 three").Press(Key::B, kCtrl).Markdown(), "one **two** three");
    CHECK_EQ(Rig("one **\x02two\x01** three").Press(Key::B, kCtrl).Markdown(), "one two three");
    CHECK_EQ(Rig("one\x02 two \x01three").Press(Key::I, kCtrl).Page(), "one [two] three");
    CHECK_EQ(Rig("a\x02" "b\n\nc\x01" "d").Press(Key::B, kCtrl).Markdown(), "a**b**\n\n**c**d");
    CHECK_EQ(Rig("\x01").Press(Key::B, kCtrl).Type("bold").Press(Key::B, kCtrl).Type(" not").Markdown(), "**bold** not");
    CHECK_EQ(Rig("a\x01").Press(Key::I, kCtrl).Type("b").Markdown(), "a*b*");
}

RGUI_TEST("app.pageedit.set_block") {
    CHECK_EQ(Rig("one\x01 two").Press(Key::Digit2, kCtrl).Markdown(), "## one two");
    CHECK_EQ(Rig("## one\x01 two").Press(Key::Digit2, kCtrl).Markdown(), "one two");
    CHECK_EQ(Rig("## one\x01 two").Press(Key::Digit3, kCtrl).Markdown(), "### one two");
    CHECK_EQ(Rig("\x02one\n\ntwo\x01").Press(Key::Digit8, kCtrl | kShift).Markdown(), "- one\n- two");
    CHECK_EQ(Rig("\x02one\n\ntwo\x01").Press(Key::Digit7, kCtrl | kShift).Markdown(), "1. one\n2. two");
    CHECK_EQ(Rig("- \x02one\n- two\x01").Press(Key::Digit8, kCtrl | kShift).Markdown(), "one\n\ntwo");
    CHECK_EQ(Rig("- a\n- b\x01").Press(Key::Tab).Page(), "* a\n * b|");
    CHECK_EQ(Rig("- a\n  - b\x01").Press(Key::Tab, kShift).Page(), "* a\n* b|");
    Rig quote("a\n\nb\x01\n\nc");
    quote.page.Set(PageEditor::Block::Quote);
    quote.Build();
    CHECK_EQ(quote.Page(), "a\n> b|\nc");
    quote.page.Set(PageEditor::Block::Quote);
    quote.Build();
    CHECK_EQ(quote.Page(), "a\nb|\nc");
    Rig code("a\n\n\x02*b*\n\nc\x01");
    code.page.Set(PageEditor::Block::Code);
    code.Build();
    CHECK_EQ(code.Markdown(), "a\n\n```\nb\nc\n```");
}

RGUI_TEST("app.pageedit.moving") {
    CHECK_EQ(Rig("a\\*\x01" "b").Press(Key::Left).Page(), "a|*b");
    CHECK_EQ(Rig("one\x01\n\ntwo").Press(Key::Right).Page(), "one\n|two");
    CHECK_EQ(Rig("one\x01\n\ntwo").Press(Key::Down).Page(), "one\ntwo|");
    CHECK_EQ(Rig("one two\x01").Press(Key::Left, kCtrl).Page(), "one |two");
    CHECK_EQ(Rig("one two\x01").Press(Key::Home).Page(), "|one two");
    CHECK_EQ(Rig("one\n\ntwo\x01").Press(Key::Home, kCtrl).Page(), "|one\ntwo");
    CHECK_EQ(Rig("one two\x01").Press(Key::Left, kCtrl | kShift).Page(), "one [two]");
    CHECK_EQ(Rig("| a\x01 | b |\n|---|---|\n| c | d |").Press(Key::Tab).Page(), "a\n|b\nc\nd");
    CHECK_EQ(Rig("| a | b |\n|---|---|\n| c | d\x01 |").Press(Key::Tab).Type("e").Markdown(), "| a | b |\n|---|---|\n| c | d |\n| e |  |");
}
