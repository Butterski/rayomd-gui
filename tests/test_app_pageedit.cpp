// SPDX-License-Identifier: Apache-2.0
// Editing on the DOCX page (app/pageeditor.h): keys on the page against the Markdown they make and what
// the page then shows, built by the engine and read back as the preview does.
#include "app_harness.h"
#include "emoji_font.h"
#include "runner.h"

#include "app/flowbuild.h"
#include "app/pageeditor.h"
#include "text/emoji.h"
#include "ui/texteditor.h"

#include <cstdio>
#include <cstdlib>
#include <iterator>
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
    // With `emoji`, whose switch is on, emoji are pictures in the editor and on the page.
    explicit Rig(std::string_view markdown, bool obsidian = false, rgui::doc::FontLibrary* emoji = nullptr)
        : page(editor), builder_(emoji ? *emoji : rgui::test::DocFonts()) {
        editor.SetEmoji(emoji != nullptr);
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
        context_.SetClipboard([this](std::string copied) { clipboard = std::move(copied); }, nullptr);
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
        page.Key(key, mods, &context_, 600);
        Build();
        return *this;
    }
    Rig& Paste(const std::string& text) {
        page.Paste(text);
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
    // All at once, as a list of emoji gives it.
    Rig& TypeWhole(std::string_view text) {
        page.Type(text);
        Build();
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

    // The page's paragraphs: what each is and its text, spaces of any number as one, none at its ends; the
    // caret's paragraph and how much of its text is before the caret.
    struct Model {
        std::vector<std::string> kinds, texts;
        size_t paragraph = 0, at = 0;
        bool caret = false, selected = false;
        std::string All() const {
            std::string all;
            for (const std::string& text : texts) all += text + "\n";
            return all;
        }
    };
    Model Read() const {
        Model model;
        const rgui::doc::PageMap& map = *page.Map();
        const rgui::doc::Layout& layout = map.Of();
        const TextPosition caret = page.Caret();
        for (uint32_t part = 0; part < layout.parts.size(); part++) {
            const rgui::doc::Chunk& chunk = *layout.parts[part]->chunk;
            for (uint32_t i = 0; i < chunk.paragraphs.size(); i++) {
                const rgui::doc::Paragraph& p = chunk.paragraphs[i];
                const rgui::doc::ParagraphStyle& style = layout.flow->styles->paragraphs[p.style];
                if (!p.sourced && p.textBegin == p.textEnd) continue;
                std::string kind = std::to_string(static_cast<int>(style.role)) + "." + std::to_string(style.level);
                if (p.item) kind += layout.flow->lists[p.list].levels[p.listLevel].ordered ? " number" : " bullet";
                if (p.task) kind += " task";
                std::string text;
                for (uint32_t at = p.textBegin; at <= p.textEnd; at++) {
                    if (caret == TextPosition{part, i, at}) {
                        model.caret = true;
                        model.paragraph = model.texts.size();
                        model.at = text.size();
                    }
                    if (at == p.textEnd) break;
                    if (chunk.text.compare(at, 3, PageEditor::kGhost) == 0) {
                        at += 2;
                        continue;
                    }
                    text += chunk.text[at];
                }
                model.kinds.push_back(kind);
                model.texts.push_back(text);
            }
        }
        TextPosition a, b;
        model.selected = page.Selection(a, b);
        return model;
    }

    rgui::ui::TextEditor editor;
    PageEditor page;
    std::string clipboard;

private:
    rgui::ui::Context context_;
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
    CHECK_EQ(Rig("- [x] \x01" "a").Press(Key::Enter).Markdown(), "- [ ] \n- [x] a");
    CHECK_EQ(Rig("9. \x01" "a\n10. b").Press(Key::Enter).Type("c").Markdown(), "9. \n10. ca\n11. b");
    CHECK_EQ(Rig("> a\x01").Press(Key::Enter).Type("b").Page(), "> a\n> b|");
    CHECK_EQ(Rig("> a\x01").Press(Key::Enter).Press(Key::Enter).Type("b").Page(), "> a\nb|");
    CHECK_EQ(Rig("> a\x01\n>\n> - ").Press(Key::Right).Type("b").Markdown(), "> a\n>\n> - b");   // not on the quote's blank line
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
    // Inline code: the space at both its ends is not of it; a <code> element's text is read as Markdown.
    CHECK_EQ(Rig("`` a \x01``").Type("b").Page(), "ab|");
    CHECK_EQ(Rig("<code>a\x01</code> *b*").Type("*").Page(), "a*| b");
    // A sentence with a display formula in it stays one.
    CHECK_EQ(Rig("a $$x$$ b\x01 c").Type("d").Markdown(), "a $$x$$ bd c");
    CHECK_EQ(Rig("\x01" "a $$x$$ b").Type("!").Markdown(), "!a $$x$$ b");
    CHECK_EQ(Rig("a $$x$$ \x01" "b").Press(Key::Backspace).Markdown(), "a  b");
    CHECK_EQ(Rig("a $$x$$ b\x01 c").Press(Key::Enter).Markdown(), "a $$x$$ b\n\nc");
    CHECK_EQ(Rig("a &amp;\x01 b").Press(Key::Backspace).Markdown(), "a  b");
    CHECK_EQ(Rig("a &amp;\x01 b").Press(Key::Backspace).Page(), "a |b");   // two blanks show as one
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

RGUI_TEST("app.pageedit.clipboard") {
    const auto cut = [](std::string_view from, std::string_view expected, std::string_view rest) {
        Rig rig(from);
        rig.Press(Key::X, kCtrl);
        CHECK_EQ(rig.clipboard, expected);
        CHECK_EQ(rig.Page(), rest);
        const std::string clipboard = rig.clipboard;
        rig.Paste(clipboard);
        return rig.Markdown();
    };
    // Within a paragraph a text keeps its styles and links.
    CHECK_EQ(cut("a **b\x02" "c** d\x01 e", "c d", "a b| e"), "a **bc** d e");
    CHECK_EQ(cut("a \x02[li](u)\x01 b", "li", "a |b"), "a [li](u) b");
    CHECK_EQ(cut("a `x\x02y\x01z`", "y", "a x|z"), "a `xyz`");
    // Paragraphs keep what they are.
    CHECK_EQ(cut("\x02one\n\n## two\n\n- thr\x01" "ee", "one\ntwo\nthr", "* |ee"), "one\n\n## two\n\n- three");
    // Text from elsewhere is Markdown; lines of it without a blank one between them are paragraphs.
    CHECK_EQ(Rig("a \x01 b").Paste("**x**").Markdown(), "a **x** b");
    CHECK_EQ(Rig("a\n\n\x01").Paste("one\ntwo").Markdown(), "a\n\none\n\ntwo");
    CHECK_EQ(Rig("a\x01" "b").Paste("one\ntwo").Markdown(), "aone\n\ntwob");
    // The last item pasted is as deep as the one it takes the place of.
    CHECK_EQ(Rig("a\n\n  - \x01" "b").Paste("1. x\n\n  - ").Markdown(), "a\n\n1. x\n\n  - b");
    CHECK_EQ(Rig("a\x01").Paste("- one\n- two\n").Markdown(), "a\n\n- one\n- two");
    CHECK_EQ(Rig("- a\n- \x01").Paste("- one\n- two").Markdown(), "- a\n- one\n  - two");
    CHECK_EQ(Rig("| a\x01 | b |\n|---|---|\n| c | d |").Paste("1|2\n3").Markdown(), "| a1\\|2<br>3 | b |\n|---|---|\n| c | d |");
    CHECK_EQ(Rig("```\na\x01\n```").Paste("*x*\ny").Markdown(), "```\na*x*\ny\n```");
    // Over a selection.
    CHECK_EQ(Rig("one \x02two\x01 three").Paste("2").Page(), "one 2| three");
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
    CHECK_EQ(Rig("| a | b\x01 |\n|---|---|\n| c | d |").Press(Key::Tab).Page(), "a\nb\n|c\nd");
    CHECK_EQ(Rig("| a | b\x01 |\n|---|---|\n\nc").Press(Key::Tab).Type("d").Markdown(), "| a | b |\n|---|---|\n| d |  |\n\nc");
    CHECK_EQ(Rig("| a | b |\n|---|---|\n| c | d\x01 |").Press(Key::Tab).Type("e").Markdown(), "| a | b |\n|---|---|\n| c | d |\n| e |  |");
}

// Emoji shown as pictures: a step of the caret each, whatever they are made of, and typed and erased whole.
RGUI_TEST("app.pageedit.emoji") {
    const rgui::test::UseEmojiFont font(rgui::test::UseEmojiFont::Kind::Layers);
    rgui::text::FontIndex index;
    rgui::doc::FontLibrary fonts(index);
    fonts.SetEmoji(true);
    for (const std::string emoji : rgui::test::kAllEmoji) {
        if (emoji == rgui::test::kLacking) continue;
        const auto rig = [&](const std::string& markdown) { return Rig(markdown, false, &fonts); };
        CHECK_EQ(rig("a\x01 b").TypeWhole(emoji).Markdown(), "a" + emoji + " b");
        CHECK_EQ(rig("a" + emoji + "\x01" + emoji).Press(Key::Backspace).Page(), "a|" + emoji);
        CHECK_EQ(rig("a\x01" + emoji + "b").Press(Key::Delete).Page(), "a|b");
        CHECK_EQ(rig("a" + emoji + emoji + "\x01" + "b").Press(Key::Left).Page(), "a" + emoji + "|" + emoji + "b");
        CHECK_EQ(rig("a\x01" + emoji + emoji).Press(Key::Right).Page(), "a" + emoji + "|" + emoji);
        CHECK_EQ(rig("**a\x01" + emoji + "** b").Press(Key::Right, kShift).Page(), "a[" + emoji + "] b");
        Rig copied = rig("a\x01" + emoji + "b");
        copied.Press(Key::Right, kShift).Press(Key::X, kCtrl);
        CHECK_EQ(copied.clipboard, emoji);
        CHECK_EQ(copied.Page(), "a|b");
    }
}

// Random keys on documents of every kind of block. What a key did to the page is held against the page before
// it: a letter typed shows where the caret was and changes nothing else, Backspace takes the character before the
// caret, a style changes no text; undoing everything gives the document back.
RGUI_TEST("app.pageedit.random") {
    static const char* const kDocuments[] = {
        "Plain text of one paragraph.",
        "# Title\n\nA **bold** word, *some* text and `code`.\n\n- one\n- two **b**\n  - in *it*\n\n1. first\n2. second\n",
        "> A quote with [a link](https://x.y) and ~~this~~.\n>\n> Its second part.\n\nAfter it.\n",
        "| a | b **c** |\n|---|---|\n| d | `e` |\n\nText\nover two lines.\n",
        "```c\nint x;\n\nreturn;\n```\n\n- [ ] open\n- [x] done\n\n---\n\nEnd <u>under</u> x\\*y &amp; z.\n",
        "***Both*** and **a *b* c** then _d_ __e__ [f **g**](h) i.\n\nSetext\n======\n\nLast.\n",
        "- a\n\n  more of a\n\n- b\n  > in b\n\n10. ten\n11. eleven\n\n#### Deep ####\n",
    };
    static const char* const kTyped[] = {"a", "b", "Z", "7", " ", "*", "_", "`", "[", "]", "(", ")", "<", ">", "&", "~", "#", "-", "+", ".", "!", "|", "\\", "$", ":", "=", "\xC5\xBC", "\xE4\xB8\xAD"};
    const char* env = std::getenv("RGUI_PAGEEDIT_SEEDS");
    const unsigned seeds = env ? static_cast<unsigned>(std::atoi(env)) : 300;
    const char* only = std::getenv("RGUI_PAGEEDIT_SEED");
    const char* emojiEnv = std::getenv("RGUI_COLOR_EMOJI");
    const rgui::test::UseEmojiFont font(rgui::test::UseEmojiFont::Kind::Layers);
    rgui::text::FontIndex index;
    rgui::doc::FontLibrary fonts(index);
    fonts.SetEmoji(true);
    int failures = 0;
    for (unsigned seed = only ? static_cast<unsigned>(std::atoi(only)) : 0; seed < (only ? static_cast<unsigned>(std::atoi(only)) + 1 : seeds) && failures < 10; seed++) {
        std::mt19937 rng(seed);
        const auto pick = [&](size_t n) { return static_cast<size_t>(rng() % n); };
        const std::string start = kDocuments[seed % std::size(kDocuments)], rule = std::to_string(static_cast<int>(rgui::doc::Role::Rule)) + ".";
        // Each sixth with emoji shown as pictures, or all or none (RGUI_COLOR_EMOJI=1, 0).
        const bool emoji = emojiEnv ? *emojiEnv == '1' : seed % 6 == 5;
        Rig rig(start, seed % 5 == 4, emoji ? &fonts : nullptr);
        std::string log;
        const auto fail = [&](const char* what, const Rig::Model& before, const std::string& markdown) {
            failures++;
            std::printf("app.pageedit.random seed %u: %s\n  keys:%s\n  before: %s\n  after:  %s\n  markdown before: %s\n  markdown after:  %s\n", seed, what, log.c_str(),
                        before.All().c_str(), rig.Read().All().c_str(), markdown.c_str(), rig.Markdown().c_str());
        };
        const auto collapsed = [](std::string text) {
            std::string out;
            for (const char c : text) {
                const bool blank = c == ' ' || c == '\n' || c == '\t';
                if (blank && (out.empty() || out.back() == ' ')) continue;
                out += blank ? ' ' : c;
            }
            while (!out.empty() && out.back() == ' ') out.pop_back();
            return out;
        };
        // The box of a new task is no text of the document.
        const auto letters = [](std::string text) {
            for (const std::string_view box : {"\xE2\x98\x90", "\xE2\x98\x91", " ", "\t", "\n", "[]"}) {
                for (size_t at = text.find(box); at != std::string::npos; at = text.find(box, at)) text.erase(at, box.size());
            }
            return text;
        };
        for (int step = 0; step < 40; step++) {
            const Rig::Model before = rig.Read();
            const std::string markdown = rig.Markdown();
            const size_t caret = rig.editor.Caret();
            if (only) std::printf("%s\n[[%s]] caret %zu\n", log.c_str(), markdown.c_str(), rig.editor.Caret());
            const size_t what = pick(100);
            if (what < 45) {
                const bool picture = emoji && pick(3) == 0;
                const std::string typed = picture ? rgui::test::kAllEmoji[pick(std::size(rgui::test::kAllEmoji))] : kTyped[pick(std::size(kTyped))];
                log += " '" + typed + "'";
                if (picture) rig.TypeWhole(typed);
                else rig.Type(typed);
                const Rig::Model after = rig.Read();
                if (!before.caret || before.selected) continue;
                // Beside a rule a paragraph starts.
                if (before.kinds[before.paragraph].compare(0, rule.size(), rule) == 0) {
                    if (typed != " " && (after.texts.size() != before.texts.size() + 1 || after.texts[after.paragraph] != typed)) fail("typing beside a rule starts no paragraph", before, markdown);
                    continue;
                }
                std::vector<std::string> wanted = before.texts;
                std::string& text = wanted[before.paragraph];
                text.insert(before.at, typed);
                const auto shows = [&] {
                    bool same = after.texts.size() == wanted.size();
                    for (size_t i = 0; same && i < wanted.size(); i++) same = collapsed(after.texts[i]) == collapsed(wanted[i]);
                    return same;
                };
                bool same = shows();
                // Of several blanks the page shows one, and none where a line starts: between two of them, and before
                // one, the text typed makes the other show.
                size_t next = caret;
                while (next < markdown.size() && (markdown[next] == '<' || std::string_view("*_~").find(markdown[next]) != std::string_view::npos)) {
                    next = markdown[next] == '<' ? std::min(markdown.find('>', next), markdown.size() - 1) + 1 : next + 1;
                }
                const bool hidden = next < markdown.size() && markdown[next] == ' ' && (before.at == 0 || (caret > 0 && markdown[caret - 1] == ' '));
                for (const size_t blank : {before.at + typed.size(), before.at}) {
                    if (same || !hidden) break;
                    text.insert(blank, " ");
                    same = shows();
                }
                // A space can make a block of what is before it.
                const bool block = typed == " " && after.kinds.size() == before.kinds.size() && after.kinds[before.paragraph] != before.kinds[before.paragraph];
                if (!same && !block) {
                    fail("the typed text is not what shows", before, markdown);
                    break;
                }
                if (only) std::printf("caret from %zu.%zu to %zu.%zu, in the Markdown %zu\n", before.paragraph, before.at, after.paragraph, after.at, rig.editor.Caret());
                if (after.caret && (after.paragraph != before.paragraph || (!block && collapsed(after.texts[after.paragraph].substr(0, after.at)) != collapsed(text.substr(0, before.at + typed.size()))))) {
                    fail("the caret is not behind the typed text", before, markdown);
                    break;
                }
            } else if (what < 60) {
                log += " Back";
                rig.Press(Key::Backspace);
                const Rig::Model after = rig.Read();
                const bool boxed = before.caret && before.kinds[before.paragraph].find("task") != std::string::npos;
                if (before.caret && !before.selected && before.at > (boxed ? before.texts[before.paragraph].find(' ') + 1 : 0)) {
                    std::vector<std::string> wanted = before.texts;
                    std::string& text = wanted[before.paragraph];
                    size_t from = before.at - 1;
                    while (from > 0 && (static_cast<unsigned char>(text[from]) & 0xC0) == 0x80) from--;
                    size_t begin = 0, end = 0;
                    if (emoji && rgui::text::EmojiAround(text, from, begin, end)) from = begin;
                    text.erase(from, before.at - from);
                    bool same = after.texts.size() == wanted.size();
                    for (size_t i = 0; same && i < wanted.size(); i++) same = collapsed(after.texts[i]) == collapsed(wanted[i]);
                    if (!same) {
                        fail("Backspace did not take the character before the caret", before, markdown);
                        break;
                    }
                }
            } else if (what < 66) {
                log += " Enter";
                rig.Press(Key::Enter);
                std::string a, b;
                a = letters(before.All());
                b = letters(rig.Read().All());
                if (!before.selected && a != b && a.find("---") == std::string::npos && a.find("```") == std::string::npos && a.find("***") == std::string::npos && a.find("___") == std::string::npos) {
                    fail("Enter changed the text", before, markdown);
                    break;
                }
            } else if (what < 86) {
                static const Key kMoves[] = {Key::Left, Key::Right, Key::Up, Key::Down, Key::Home, Key::End};
                const Key key = kMoves[pick(std::size(kMoves))];
                const uint8_t mods = static_cast<uint8_t>((pick(3) == 0 ? kShift : 0) | (pick(4) == 0 && key != Key::Up && key != Key::Down ? kCtrl : 0));
                log += " Move" + std::to_string(static_cast<int>(key) - static_cast<int>(Key::Left)) + (mods & kShift ? "s" : "") + (mods & kCtrl ? "c" : "");
                for (size_t n = pick(6) + 1; n > 0; n--) rig.Press(key, mods);
                if (rig.Markdown() != markdown) {
                    fail("moving changed the document", before, markdown);
                    break;
                }
            } else if (what < 88 && before.selected) {
                // Cut and put back: the page as it was.
                log += " CutPaste";
                rig.clipboard.clear();
                rig.Press(Key::X, kCtrl);
                if (rig.clipboard.empty()) continue;
                const Rig::Model without = rig.Read();
                if (without.texts.size() > before.texts.size()) {
                    fail("cutting made paragraphs", before, markdown);
                    break;
                }
                const std::string cut = rig.clipboard;
                rig.Paste(cut);
                const Rig::Model after = rig.Read();
                if (without.texts.size() == before.texts.size() && letters(after.All()) != letters(before.All())) {
                    fail("what was cut does not come back", before, markdown);
                    break;
                }
            } else if (what < 93) {
                static const Key kStyles[] = {Key::B, Key::I, Key::U};
                const Key key = kStyles[pick(std::size(kStyles))];
                log += std::string(" Style") + (key == Key::B ? "B" : key == Key::I ? "I" : "U");
                rig.Press(key, kCtrl);
                const Rig::Model after = rig.Read();
                if (after.texts.size() != before.texts.size() || collapsed(before.All()) != collapsed(after.All())) {
                    fail("a style changed the text", before, markdown);
                    break;
                }
            } else {
                static const Key kOther[] = {Key::Delete, Key::Tab, Key::Digit1, Key::Digit7, Key::Digit8, Key::Digit9};
                const Key key = kOther[pick(std::size(kOther))];
                const uint8_t mods = key == Key::Delete || key == Key::Tab ? static_cast<uint8_t>(pick(3) == 0 && key == Key::Tab ? kShift : 0)
                                     : key == Key::Digit1 ? kCtrl : static_cast<uint8_t>(kCtrl | kShift);
                log += " Key" + std::to_string(static_cast<int>(key));
                rig.Press(key, mods);
            }
            if (!rig.page.Current()) {
                fail("the page did not come up to date", before, markdown);
                break;
            }
        }
        for (int i = 0; i < 400 && rig.editor.Undo(); i++) {
        }
        CHECK_EQ(rig.Markdown(), start);
    }
    CHECK_EQ(failures, 0);
}
