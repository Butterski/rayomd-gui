// SPDX-License-Identifier: Apache-2.0
// Editing on the DOCX page (app/pageeditor.h): keys on the page against the Markdown they make and what
// the page then shows. Random ones are in test_app_pagerandom.cpp.
#include "emoji_font.h"
#include "page_rig.h"

#include "common/file_io.h"
#include "ui/textbuffer.h"

#include <algorithm>
#include <string>
#include <string_view>

namespace {

using rgui::Key;
using rgui::PageEditor;
using rgui::test::kCtrl;
using rgui::test::kShift;
using Rig = rgui::test::PageRig;

} // namespace

RGUI_TEST("app.pageedit.typing") {
    CHECK_EQ(Rig("\x01").Type("Hi there").Markdown(), "Hi there");
    CHECK_EQ(Rig("a \x01" "b").Type("x").Page(), "a x|b");
    // What is typed is what shows.
    for (const std::string_view text : {"2*3*4", "a_b_c", "**x**", "`x`", "[a](b)", "<b>x</b>", "&amp;", "a\\*b", "~~x~~", "$x$", "# x",
                                        "- x", "1. x", "> x", "| a |", "---", "===", "[x]: y", "\\", "a & b < c > d", "100%",
                                        "f(x) = [1, 2]", "x^2^", "__init__", "~", "$5 and $6"}) {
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
    CHECK_EQ(Rig("```c\n\x01```").Type("x").Paste("y\nz").Markdown(), "```c\nxy\nz\n```");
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
    // A task without text ends the list as any item does, and a deeper one goes up a level.
    CHECK_EQ(Rig("- [ ] a\x01").Press(Key::Enter).Press(Key::Enter).Type("b").Markdown(), "- [ ] a\n\nb");
    CHECK_EQ(Rig("- [ ] a\n- [ ] \n- [ ] c\x01").Press(Key::Up).Press(Key::Enter).Type("b").Markdown(), "- [ ] a\n\nb\n\n- [ ] c");
    CHECK_EQ(Rig("- [ ] a\n  - [ ] \x01").Press(Key::Enter).Type("b").Markdown(), "- [ ] a\n- [ ] b");
    // A rule is there still, and a formula as it is written: in one line its comment would take the rest.
    CHECK_EQ(Rig("a\n\n\x01---\n\nb").Press(Key::Enter).Type("x").Markdown(), "a\n\n---\n\nx\n\nb");
    CHECK_EQ(Rig("a\n\n$x$ \x02" "b\n\nc\x01").Press(Key::Enter).Markdown(), "a\n\n$x$\n\n");
    CHECK_EQ(Rig("a\n\n\x01$$\nx % c\n+ y\n$$ {#eq:q}").Press(Key::Enter).Markdown(), "a\n\n\n\n$$\nx % c\n+ y\n$$ {#eq:q}");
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
    // A picture's tag alone on a line would begin a block of HTML.
    CHECK_EQ(Rig("<img src=\"gray.jpg\">\x01 a").Press(Key::Enter, kShift).Markdown(), "<img src=\"gray.jpg\"><br>a");
    CHECK_EQ(Rig("<img src=\"gray.jpg\"> **\x01" "b** c").Press(Key::Enter, kShift).Markdown(), "<img src=\"gray.jpg\"> <br>**b** c");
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
    // A picture that is missing shows its words, and stays a picture.
    CHECK_EQ(Rig("a ![p q](gone.png)\x01 b").Type("x").Markdown(), "a ![p q](gone.png)x b");
    CHECK_EQ(Rig("a ![p q](gone.png)\x01 b").Press(Key::Backspace).Markdown(), "a  b");
    // One of HTML is a thing as any other, by itself and in a link, which stays around it.
    CHECK_EQ(Rig("a <img src=\"gray.jpg\"> b \x01" "c d").Type("*x").Markdown(), "a <img src=\"gray.jpg\"> b *xc d");
    const std::string badge = "<a href=\"u\"><img alt=\"p\" src=\"x.svg\"></a>";
    CHECK_EQ(Rig(badge + "\x01\n\nb").Type("a").Markdown(), badge + "\n\na\n\nb");
    CHECK_EQ(Rig("a <a href=\"u\"><img src=\"gray.jpg\"></a> **b\x01 c**").Press(Key::Enter).Markdown(),
             "a [<img src=\"gray.jpg\">](u) **b**\n\n**c**");
    CHECK_EQ(Rig("[![p](gray.jpg)](u) **b\x01 c**").Press(Key::Enter).Markdown(), "[![p](gray.jpg)](u) **b**\n\n**c**");
    CHECK_EQ(Rig("a ![p q](gone.png)\x01 b").Press(Key::Left).Type("*").Markdown(), "a *![p q](gone.png) b");
    CHECK_EQ(Rig("\x01![p q](gone.png)").Type("x").Markdown(), "x\n\n![p q](gone.png)");
    CHECK_EQ(Rig("- [ ] ![p q](gone.png)\x01").Type("x").Markdown(), "- [ ] ![p q](gone.png)\n\n  x");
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
    CHECK_EQ(Rig("- a\n\n-.\x01").Press(Key::Backspace).Page(), "* a\n-|");
    CHECK_EQ(Rig("# \x01- a").Press(Key::Backspace).Page(), "|- a");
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
    // What goes whole leaves no lines between it, and a note goes with all that refers to it.
    CHECK_EQ(Rig("on\x02" "e\n\ntwo\n\n- a\n- b\n\n| c\x01" "d |\n|---|").Press(Key::Backspace).Markdown(), "on\n\n\n| d |\n|---|");
    CHECK_EQ(Rig("one[^1]\n\ntwo\n\nthree\n\n[^1]: n\n").Press(Key::A, kCtrl).Press(Key::Backspace).Markdown(), "\n\n");
    CHECK_EQ(Rig("a[^1] b[^2] c[^3]\n\n[^1]: o\x02ne\n[^2]: two\n[^3]: th\x01ree\n").Press(Key::Backspace).Markdown(),
             "a[^1] b[^2] c[^3]\n\n[^1]: o\n[^2]: \n[^3]: ree\n");
    // A figure goes with its caption, and leaves no paragraph.
    CHECK_EQ(Rig("One\n\n\x02![Rig](gray.jpg){#fig:r}\n\nTw\x01o").Press(Key::Backspace).Markdown(), "One\n\no");
    CHECK_EQ(Rig("$$x$$ {#eq:a}\x02\n\nab\x01" "c").Press(Key::Backspace).Markdown(), "$$x$$ {#eq:a}\n\nc");
    CHECK_EQ(Rig("<a href=\"u\"><img src=\"gray.jpg\"></a>\x02\n\n\x01**b**").Press(Key::Backspace).Markdown(),
             "<a href=\"u\"><img src=\"gray.jpg\"></a>**b**");
    // An address between '<' and '>' is no HTML.
    CHECK_EQ(Rig("1. \x01<https://a.b>").Press(Key::Backspace).Markdown(), "<https://a.b>");
    // A line's end in a listing, delimiters without text in a heading, and a link whose address has parentheses.
    CHECK_EQ(Rig("```\na\x02" "b\n\x01" "cd\n```").Press(Key::Backspace).Markdown(), "```\nacd\n```");
    CHECK_EQ(Rig("# ~~\x01x~~ y").Press(Key::Delete).Markdown(), "#  y");   // as after any word
    CHECK_EQ(Rig("[![](gray.jpg)](https://e.com/a_(b))\x02 c\n\nd\x01").Press(Key::Backspace).Markdown(),
             "[![](gray.jpg)](https://e.com/a_(b))");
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
    CHECK_EQ(Rig("- a\n  - \x01" "b").Paste("- x\n- y").Markdown(), "- a\n  - x\n  - yb");
    CHECK_EQ(Rig("> - \x01" "b").Paste("- x\n- y").Markdown(), "> - x\n> - yb");
    CHECK_EQ(Rig("- \x01" "b").Paste("- x\n  - y").Markdown(), "- x\n  - y\n\n- b");   // but for one deeper than it
    CHECK_EQ(Rig("a\x01").Paste("- one\n- two\n").Markdown(), "a\n\n- one\n- two");
    CHECK_EQ(Rig("- a\n- \x01").Paste("- one\n- two").Markdown(), "- a\n- one\n  - two");
    CHECK_EQ(Rig("| a\x01 | b |\n|---|---|\n| c | d |").Paste("1|2\n3").Markdown(), "| a1\\|2<br>3 | b |\n|---|---|\n| c | d |");
    CHECK_EQ(Rig("```\na\x01\n```").Paste("*x*\ny").Markdown(), "```\na*x*\ny\n```");
    // Over a selection.
    CHECK_EQ(Rig("one \x02two\x01 three").Paste("2").Page(), "one 2| three");
    // Where the page has no place it is a paragraph of its own, as what is typed there.
    CHECK_EQ(Rig("---\ntitle: a\n---\n\x01").Paste("b *c*").Page(), "b c|");
    CHECK_EQ(Rig("<!-- a -->\x01").Paste("- b\n- c").Page(), "* b\n* c|");
    CHECK_EQ(Rig("<!-- a \x01").Paste("b").Markdown(), "<!-- a ");   // all below is in it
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
    // The line under a heading goes with it, a rule between two paragraphs does not.
    Rig heading("\x02" "a\n---\n\nb\x01"), rule("\x02" "a\n\n---\n\nb\x01");
    heading.page.Set(PageEditor::Block::Body);
    CHECK_EQ(heading.Markdown(), "a\n\nb");
    rule.page.Set(PageEditor::Block::Heading2);
    CHECK_EQ(rule.Markdown(), "a\n\n---\n\nb");
    Rig marked("\x02# a\n---\n\nb\x01");
    marked.page.Set(PageEditor::Block::Heading2);
    CHECK_EQ(marked.Markdown(), "# a\n---\n\nb");
    // A picture's tag that was in an item does not take the next item into its HTML.
    CHECK_EQ(Rig("1. \x01" "a\n\n   <img src=\"gray.jpg\">\n2. b").Press(Key::Backspace).Markdown(), "a\n\n<img src=\"gray.jpg\">\n\n2. b");
    CHECK_EQ(Rig("- x\n  - \x01" "a\n\n    <img src=\"gray.jpg\">\n  - b").Press(Key::Backspace).Markdown(),
             "- x\n- a\n\n  <img src=\"gray.jpg\">\n\n  - b");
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
    // What the page has only for the caret is no place to stop at, and only where it needs that.
    CHECK_EQ(Rig("a\x01\n\nb").Type(" ").Press(Key::Right).Page(), "a\n|b");
    for (const std::string_view markdown : {"# a \x01`b`", "| a \x01`b` |\n|---|", "```\n    \x01\nb\n```"}) {
        CHECK_EQ(Rig(markdown).page.GhostOf().at, rgui::doc::kNoSource);
    }
}

// Emoji shown as pictures: a step of the caret each, whatever they are made of, and typed and erased whole.
RGUI_TEST("app.pageedit.emoji") {
    const rgui::test::UseEmojiFont font(rgui::test::UseEmojiFont::Kind::Layers);
    rgui::text::FontIndex index;
    rgui::doc::FontLibrary fonts(index);
    fonts.SetEmoji(true);
    for (const std::string emoji : rgui::test::kAllEmoji) {
        if (emoji == rgui::test::kLacking) continue;
        const auto rig = [&](const std::string& markdown) { return Rig(markdown, false, false, &fonts); };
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
        // Before the next build too.
        Rig fast = rig("a **" + emoji + "\x01** b");
        fast.page.Type("x");
        for (int i = 0; i < 2; i++) fast.page.Key(Key::Backspace, 0, nullptr, 600);
        fast.Build();
        CHECK_EQ(fast.Markdown(), "a  b");
    }
}

// Names of figures and the like: "Figure 1: " and "fig. 1" are the engine's text, "~" here for the no-break space in it.
namespace {

// The page with what a missing picture shows in its place left out.
std::string Named(const Rig& rig) {
    std::string page = rig.Page();
    for (size_t at = page.find("\xC2\xA0"); at != std::string::npos; at = page.find("\xC2\xA0", at)) page.replace(at, 2, "~");
    return page;
}

constexpr std::string_view kFigure = "![The rig](gone.png){#fig:rig}\n\n";

} // namespace

RGUI_TEST("app.pageedit.references") {
    const std::string figure(kFigure);
    const auto after = [&](const Rig& rig) { return rig.Markdown().substr(figure.size()); };
    // One thing for the caret, for Backspace and for Delete.
    CHECK_EQ(after(Rig(figure + "See @fig:rig\x01 here.").Press(Key::Left).Type("x")), "See x[@fig:rig] here.");
    CHECK_EQ(after(Rig(figure + "See @fig:rig\x01 here.").Press(Key::Backspace)), "See  here.");
    CHECK_EQ(after(Rig(figure + "See \x01@fig:rig here.").Press(Key::Delete)), "See  here.");
    CHECK_EQ(after(Rig(figure + "See [@fig:rig; @fig:rig]\x01 here.").Press(Key::Backspace)), "See  here.");
    CHECK_EQ(after(Rig(figure + "**@fig:rig**\x01 here.").Press(Key::Backspace)), " here.");
    // What is typed beside it stays beside it.
    for (const std::string_view text : {"x", "s and", "2", "-a", ".b", "*", "@", ":x", "]", "\xC5\xBC"}) {
        const std::string typed(text);
        Rig behind(figure + "See @fig:rig\x01 here.");
        CHECK_EQ(Named(behind.Type(text)).substr(Named(behind).rfind("See")), "See fig.~1" + typed + "| here.");
        Rig before(figure + "See \x01@fig:rig here.");
        CHECK_EQ(Named(before.Type(text)).substr(Named(before).rfind("See")), "See " + typed + "|fig.~1 here.");
    }
    // A name that is typed is text.
    Rig typed(figure + "See \x01.");
    CHECK_EQ(Named(typed.Type("@fig:rig")).substr(Named(typed).rfind("See")), "See @fig:rig|.");
    CHECK_EQ(after(Rig(figure + "a \x01").Type("me@x.y")), "a me@x.y");
    // Cut, pasted, moved between letters, styled.
    const auto moved = [&](const std::string& from) {
        Rig rig(figure + from);
        rig.Press(Key::X, kCtrl).Press(Key::Home);
        const std::string clipboard = rig.clipboard;
        rig.Paste(clipboard);
        return after(rig);
    };
    CHECK_EQ(moved("See \x02@fig:rig\x01."), "[@fig:rig]See .");
    CHECK_EQ(moved("See \x02*a* @fig:rig, \x01" "b."), "_a_ @fig:rig, See b.");
    CHECK_EQ(after(Rig(figure + "See \x02@fig:rig\x01.").Press(Key::B, kCtrl)), "See **@fig:rig**.");
    CHECK_EQ(after(Rig(figure + "a @fig:rig\x01 b").Press(Key::Enter)), "a @fig:rig\n\nb");
    CHECK_EQ(after(Rig(figure + "a @fig:rig\n\n\x01" "b").Press(Key::Backspace)), "a [@fig:rig]b");
    CHECK_EQ(after(Rig(figure + "| @fig:rig\x01 |\n|---|\n").Type("|x")), "| @fig:rig\\|x |\n|---|\n");
    // An emoji before one in parentheses.
    CHECK_EQ(Rig("\x01(@fig:r)\n\n![Rig](gray.jpg){#fig:r}").Type("\xE2\x9C\x85").Markdown(),
             "\xE2\x9C\x85(@fig:r)\n\n![Rig](gray.jpg){#fig:r}");
}

RGUI_TEST("app.pageedit.captions") {
    static constexpr std::string_view kTable = "\n\n| a |\n|---|\n| b |\n";
    const std::string table(kTable);
    // Its words are edited where they are written.
    CHECK_EQ(Rig("![The rig\x01](gone.png){#fig:rig}").Type("s *x*]").Markdown(), "![The rigs *x\\*\\]](gone.png){#fig:rig}");
    CHECK_EQ(Rig("![The\x01 rig](gone.png){#fig:rig}").Press(Key::Backspace).Markdown(), "![Th rig](gone.png){#fig:rig}");
    CHECK_EQ(Rig(": Runs\x01 {#tbl:r}" + table).Type(" of").Markdown(), ": Runs of {#tbl:r}" + table);
    CHECK_EQ(Rig("```{#lst:x caption=\"Code\x01\"}\nx\n```").Type(" \"a\"").Markdown(), "```{#lst:x caption=\"Code &#34;a&#34;\"}\nx\n```");
    CHECK_EQ(Rig("![The \x02rig\x01](gone.png){#fig:rig}").Press(Key::B, kCtrl).Markdown(), "![The **rig**](gone.png){#fig:rig}");
    // The caret stands behind the number.
    CHECK_EQ(Rig(": Runs\x01 {#tbl:r}" + table).Press(Key::Home).Type("x").Markdown(), ": xRuns {#tbl:r}" + table);
    CHECK_EQ(Rig("a\x01\n\n: Runs {#tbl:r}" + table).Press(Key::Right).Type("x").Markdown(), "a\n\n: xRuns {#tbl:r}" + table);
    // At their ends nothing joins them, and Enter goes on below a picture's.
    CHECK_EQ(Rig("a\n\n: \x01Runs {#tbl:r}" + table).Press(Key::Backspace).Markdown(), "a\n\n: Runs {#tbl:r}" + table);
    CHECK_EQ(Rig("![The rig\x01](gone.png){#fig:rig}\n\nb").Press(Key::Delete).Markdown(), "![The rig](gone.png){#fig:rig}\n\nb");
    CHECK_EQ(Rig("![The rig\x01](gone.png){#fig:rig}").Press(Key::Enter).Type("x").Markdown(), "![The rig](gone.png){#fig:rig}\n\nx");
    // Emptied and written again.
    CHECK_EQ(Rig("![\x02The rig\x01](gone.png){#fig:rig}").Press(Key::Backspace).Type("A").Markdown(), "![A](gone.png){#fig:rig}");
    CHECK_EQ(Rig("```{#lst:x caption=\"\x02" "Code\x01\"}\nx\n```").Press(Key::Backspace).Type(" A").Markdown(),
             "```{#lst:x caption=\" A\"}\nx\n```");
    // A formula with a name leaves its sentence in pieces: what is typed beside it, and what is taken, leave it whole.
    const std::string named = "# H {#sec:h}\n\n";
    const auto sentence = [&](const std::string& text) { return Rig(named + text); };
    const auto rest = [&](const Rig& rig) { return rig.Markdown().substr(named.size()); };
    CHECK_EQ(rest(sentence("a $$ x $$ {#eq:e} b\x01").Type("c")), "a $$ x $$ {#eq:e} bc");
    CHECK_EQ(rest(sentence("a $$ x $$ {#eq:e} \x01" "b").Press(Key::Backspace)), "a $$ x $$ {#eq:e} b");
    CHECK_EQ(rest(sentence("- a $$ x $$ {#eq:e} \x01" "b").Press(Key::Backspace)), "- a $$ x $$ {#eq:e} b");
    CHECK_EQ(rest(sentence("a $$ x $$ {#eq:e} \x01" "b").Press(Key::Left).Type("c")), "a $$ x $$ {#eq:e}\n\nc\n\nb");
    CHECK_EQ(rest(sentence("a $$ x $$ {#eq:e} \x01" "b").Press(Key::Left).Press(Key::Left).Type("c")), "a \n\nc\n\n$$ x $$ {#eq:e} b");
    CHECK_EQ(rest(sentence("a $$ x $$ {#eq:e} \x01" "b").Press(Key::Left).Press(Key::Backspace)), "a  b");
    CHECK_EQ(rest(sentence("a\n\n\x01$$ x $$ {#eq:e}").Press(Key::Backspace)), "a\n\n$$ x $$ {#eq:e}");
    CHECK_EQ(rest(sentence("a\n\n$$ x $$ {#eq:e}\x01").Paste("b")), "a\n\n$$ x $$ {#eq:e}\n\nb");
    CHECK_EQ(rest(sentence("a $$ x $$ {#eq:e} b\x01").Press(Key::Digit1, kCtrl)), "a $$ x $$ {#eq:e} b");
    CHECK_EQ(rest(sentence("a\x02" "a $$ x $$ {#eq:e} b\x01" "b").Press(Key::Delete)), "a  b");
    // From a paragraph into a caption and out of it.
    CHECK_EQ(Rig("one t\x02wo\n\n: Runs\x01 of it {#tbl:r}" + table).Press(Key::Delete).Markdown(), "one t\n\n:  of it {#tbl:r}" + table);
    // The number is not copied, alone neither.
    Rig alone("a\n\n![\x02" "b\x01](gone.png){#fig:x}");
    alone.Press(Key::X, kCtrl).Press(Key::Home, kCtrl).Press(Key::Down).Press(Key::Home, kShift).Press(Key::C, kCtrl);
    CHECK(alone.Paste(alone.clipboard.empty() ? "" : alone.clipboard).Markdown().find("Figure") == std::string::npos);
    Rig rig("a\x01\n\n: Runs {#tbl:r}" + table);
    rig.Press(Key::Down).Press(Key::Home).Press(Key::End, kShift).Press(Key::C, kCtrl).Press(Key::Home, kCtrl).Paste(rig.clipboard);
    CHECK_EQ(rig.Markdown(), "Runsa\n\n: Runs {#tbl:r}" + table);
    // Text that would be a name or a caption is text.
    CHECK_EQ(Rig("# Method \x01").Type("{#sec:m}").Page(), "h1 Method {#sec:m}|");
    CHECK_EQ(Rig("a $$x$$ \x01").Type("{#eq:m} b").Page().find("{#eq:m} b|") != std::string::npos, true);
    CHECK_EQ(Rig("```{#lst:x}\nx\n```\n\n\x01").Type(": a").Page(), "` x\n: a|");
    CHECK_EQ(Named(Rig("# A @sec:x\x01\n\n# B {#sec:x}").Type("y")), "h1 A sec.~2y|\nh1 B");
    CHECK_EQ(Named(Rig("# A \x01\n\n# B {#sec:x}").Type("@sec:x")), "h1 A @sec:x|\nh1 B");
    CHECK_EQ(Rig("> ```c\n> \x01```").Type("x").Paste("y\nz").Markdown(), "> ```c\n> xy\n> z\n> ```");
    // A heading keeps its name.
    CHECK_EQ(Rig("# Method\x01 {#sec:m}\n\nSee @sec:m").Type("s").Markdown(), "# Methods {#sec:m}\n\nSee @sec:m");
    CHECK_EQ(Rig("# Meth\x01od {#sec:m}\n\nSee @sec:m").Press(Key::Enter).Markdown(), "# Meth {#sec:m}\n\nod\n\nSee @sec:m");
    CHECK_EQ(Rig("# \x02Method\x01 {#sec:m}\n\nSee @sec:m").Press(Key::Backspace).Type("b").Markdown(), "# b {#sec:m}\n\nSee @sec:m");
    CHECK_EQ(Rig("# \x02Method\x01 {#sec:m}\n\nmore").Press(Key::Backspace).Press(Key::Backspace).Markdown(), "\n\nmore");
    CHECK_EQ(Rig("# Method\x01 {#sec:m}\n\nmore").Press(Key::Delete).Markdown(), "# Methodmore {#sec:m}");
}

// What an edit does not touch stays: words that are not selected, tables with their caption below them, comments, the rest
// of a sentence with a named formula in it; and what is typed goes where the caret is.
RGUI_TEST("app.pageedit.keeps") {
    const std::string table = "| a |\n|---|\n| b |\n", note = "a[^1] b\n\n[^1]: note";
    // The caret in a note: at the end of the file, and behind a list whose lines have the note's.
    CHECK_EQ(Rig(note + "\x01").Type("x y").Markdown(), note + "x y");
    CHECK_EQ(Rig("- a[^1]\n- b\n\n[^1]: no\x01te\n").Press(Key::Right).Type("x").Markdown(), "- a[^1]\n- b\n\n[^1]: notxe\n");
    CHECK_EQ(Rig("x[^1] a &amp; \x01[^1]==b==\n\n[^1]: c\n", true).Type("\"y").Page().find("& \"y|") != std::string::npos, true);
    // Markdown that shows nothing, and lines that would start a block, where a paragraph is written anew.
    CHECK_EQ(Rig("a <!-- b --> c \x01*d* e").Type("*").Markdown(), "a <!-- b --> c \\**d* e");
    CHECK_EQ(Rig("![](gray.jpg) a \x01*d* e").Type("*f").Markdown(), "![](gray.jpg) a \\*f*d* e");
    CHECK_EQ(Rig("a **b**  \n&gt;\x01*c* d").Press(Key::B, kCtrl).Type(">").Page(), "a b/>>|c d");
    // A row keeps its quote, a rule goes, code changes as a whole.
    CHECK_EQ(Rig("> | a | b |\n> |---|---|\n> | \x01" "c | d |").Press(Key::Backspace).Markdown(), "> | a | b |\n> |---|---|\n> | c | d |");
    CHECK_EQ(Rig("a\n\n\x01---\n\nb").Press(Key::Backspace).Markdown(), "a\n\n\nb");
    CHECK_EQ(Rig("```\na\nb\x01\n```\n\nc").Press(Key::Digit8, kCtrl | kShift).Markdown(), "- a\n- b\n\nc");
    CHECK_EQ(Rig("a b\x01\n---").Type(" c").Markdown(), "a b c\n---");
    const std::string named = "# H {#sec:h}\n\n", figure = "![The rig](gray.jpg){#fig:rig}\n";
    CHECK_EQ(Rig(figure + "\na[^1]\x01\n\n[^1]: c").Type("x").Markdown(), figure + "\na[^1]x\n\n[^1]: c");
    CHECK_EQ(Rig(named + "a `\x01").Type(" `").Page(), "h1 H\na ` `|");
    CHECK_EQ(Rig("a\x02" "b\n\n![The\x01 rig](gray.jpg){#fig:rig}\n").Press(Key::Delete).Markdown(), "a\n\n![ rig](gray.jpg){#fig:rig}\n");
    CHECK_EQ(Rig("a\n\n\x01\n\n" + table + "\n: Runs {#tbl:r}\n").Press(Key::Delete).Markdown(), "a\n\n" + table + "\n: Runs {#tbl:r}\n");
    CHECK_EQ(Rig(named + "a \x01" "b $$ y $$ {#eq:e} c `d`").Type("`").Page(), "h1 H\na `|b\n\xEF\xBF\xBC\nc d");
    CHECK_EQ(Rig(named + "$$ y $$ {#eq:e}\x01 + b").Type("x").Markdown(), named + "$$ y $$ {#eq:e}\n\nx\n\n\\+ b");
    CHECK_EQ(Rig("# On\x01" "e {#sec:o} ##\n").Press(Key::Enter).Markdown(), "# On {#sec:o}\n\ne\n");
    CHECK_EQ(Rig("# \x01$x$ {#sec:o}").Type("a").Markdown(), "# a$x$ {#sec:o}");
    CHECK_EQ(Rig(figure.substr(0, figure.size() - 1) + "\x01").Press(Key::Enter, kShift).Type("x").Markdown(), figure + "\nx");
    Rig fast("\x01" + figure);
    fast.page.Key(Key::Enter, 0, nullptr, 600);
    CHECK_EQ(fast.TypeFast("ab").Markdown(), "\n\nab\n\n" + figure);
    // Enter in an empty last line leaves the code, and the keys behind it are for the paragraph below.
    Rig code("```\nab\n\x01\n```");
    code.page.Key(Key::Enter, 0, nullptr, 600);
    CHECK_EQ(code.TypeFast("[x").Markdown(), "```\nab\n```\n\n[x");
}

// Enter where a line of a paragraph ends begins the new paragraph with the next one, and the caret is there.
RGUI_TEST("app.pageedit.enter_at_line_end") {
    const auto entered = [](const char* markdown, uint8_t mods = 0) { return Rig(markdown).Press(Key::Enter, mods).Type("x").Markdown(); };
    CHECK_EQ(entered("one\x01\ntwo\n"), "one\n\nxtwo\n");
    CHECK_EQ(entered("**one\x01**\ntwo\n"), "**one**\n\nxtwo\n");
    CHECK_EQ(entered("> one\x01\n> two\n"), "> one\n>\n> xtwo\n");
    CHECK_EQ(entered("- one\x01\n  two\n"), "- one\n- xtwo\n");
    CHECK_EQ(entered("one\x01\ntwo\n", kShift), "one  \nxtwo\n");
}

// A fence that nothing ends yet takes text below it, once.
RGUI_TEST("app.pageedit.open_fence") {
    CHECK_EQ(Rig("```\x01").Type("a").Type("b").Markdown(), "```\nab");
    CHECK_EQ(Rig("> ```\x01\n\nc\n").Type("a").Type("b").Markdown(), "> ```\n> ab\n\nc\n");
    CHECK_EQ(Rig("a\n\n```c\x01").Type("b").Markdown(), "a\n\n```c\nb");
    CHECK_EQ(Rig("```\n```\x01").Type("a").Markdown(), "```\na\n```");
}

// A key before the build takes back a letter, not a part of what it is written as, nor the end of the style it was in.
RGUI_TEST("app.pageedit.fast_backspace_in_style") {
    for (const char* const letter : {"c", "<", "~"}) {
        Rig rig("**ab\x01** d");
        rig.page.Type(" ");
        rig.page.Type(letter);
        rig.page.Key(Key::Backspace, 0, nullptr, 600);
        rig.Build();
        CHECK_EQ(rig.Markdown(), "**ab**  d");
    }
}

// Of several spaces side by side, which the page shows as one, Backspace takes the last.
RGUI_TEST("app.pageedit.spaces_erased") {
    CHECK_EQ(Rig("n\x01").Type("  ").Press(Key::Backspace).Markdown(), "n ");
    CHECK_EQ(Rig("n\x01").Type("  ").Press(Key::Backspace).Press(Key::Backspace).Markdown(), "n");
    CHECK_EQ(Rig("a hot\x01\ncode").Type(" ").Press(Key::Backspace).Markdown(), "a hot\ncode");
    CHECK_EQ(Rig("| a\x01 |\n|---|").Type(" ").Press(Key::Backspace).Markdown(), "| a |\n|---|");
    CHECK_EQ(Rig("```\na\x01 b\n```").Type(" ").Press(Key::Backspace).Markdown(), "```\na b\n```");
    // Behind code that ends a heading or a cell.
    CHECK_EQ(Rig("# `x\x01`").Type(" ").Press(Key::Backspace).Markdown(), "# `x`");
    CHECK_EQ(Rig("| `x\x01` |\n|--|").Type(" ").Press(Key::Backspace).Markdown(), "| `x` |\n|--|");
    // Of two side by side the page shows one, the other behind code or a link too.
    CHECK_EQ(Rig("a `b\x01` c").Type(" Q").Markdown(), "a `b Q` c");
    CHECK_EQ(Rig("a [b\x01](u) c").Type(" Q").Markdown(), "a [b Q](u) c");
    CHECK_EQ(Rig("a `b\x01` c").Type(" ").Press(Key::Backspace).Markdown(), "a `b` c");
    CHECK_EQ(Rig("a [b\x01](u) c").Type(" ").Press(Key::Backspace).Markdown(), "a [b](u) c");
    CHECK_EQ(Rig("a `b\x01`\nc").Type(" ").Press(Key::Backspace).Markdown(), "a `b`\nc");
    CHECK_EQ(Rig("[a](u) b\x01\nc").Type(" Q").Markdown(), "[a](u) b Q\nc");
}

// What is typed in place of text, over a selection or after Backspace, stands where that stood.
RGUI_TEST("app.pageedit.replacing") {
    const auto over = [](std::string_view markdown) { return Rig(markdown).Type("Q").Markdown(); };
    CHECK_EQ(over("\x02One\x01 two"), "Q two");
    CHECK_EQ(over("- \x02One\x01 `two`\n- b"), "- Q `two`\n- b");
    CHECK_EQ(over("| **\x02One\x01** two |\n|---|"), "| Q two |\n|---|");
    CHECK_EQ(over("\x02One\x01\ntwo"), "Q two");
    CHECK_EQ(over("\x02One\n\nt\x01wo three"), "Qwo three");
    CHECK_EQ(over("\x02One\n\ntwo\x01 three"), "Q three");
    CHECK_EQ(Rig("On\x01 two").Press(Key::Backspace).Press(Key::Backspace).Type("Q").Markdown(), "Q two");
    CHECK_EQ(Rig("\x02One\x01 two").Paste("Q").Markdown(), "Q two");
    // Where the blank could not stay without text before it.
    CHECK_EQ(over("- \x02One\x01 two\n  - b"), "- Q two\n  - b");
    CHECK_EQ(over("1. a\n\n   \x02One\x01 **two**"), "1. a\n\n   Q **two**");
    // At a line's end or start, of which the page shows a blank.
    CHECK_EQ(over("`a`\n\x02" "b\x01 c"), "`a`\nQ c");
    CHECK_EQ(over("a\n**\x02" "b\x01 c**"), "a\nQ **c**");
    CHECK_EQ(over("> a\n> \x02`b`,\x01 c"), "> a\n> Q c");
    CHECK_EQ(over("[\x02One\x01 two](u)"), "Q [two](u)");
    CHECK_EQ(over("[\x02One\x01\ntwo](u)"), "Q [two](u)");
    CHECK_EQ(over("- [ ] [\x02One\x01 two](u)"), "- [ ] Q [two](u)");
    // Code shows a blank at its start, and what is typed there is code.
    CHECK_EQ(over("`\x02One\x01 two`"), "`Q two`");
    CHECK_EQ(over("[`\x02One\x01 two`](u)"), "[`Q two`](u)");
    CHECK_EQ(over("a\n\n    \x02" "b\x01\n    c"), "a\n\n    Q\n    c");
    CHECK_EQ(over("`a` \x02" "b\x01\nc"), "`a` Q\nc");
    // Behind a link, not in it.
    CHECK_EQ(over("a [b](u) **\x02" "c\x01** d"), "a [b](u) Q d");
    // Below a heading and behind a line break, where the line stays empty until then.
    CHECK_EQ(over("# One\n\x02two\x01\n\nx"), "# One\nQ\n\nx");
    CHECK_EQ(over("One  \n\x02two\x01"), "One  \nQ");
    CHECK_EQ(over("One  \n\x02two\x01  \nthree"), "One<br>Q<br>three");
    CHECK_EQ(over("\x02One\x01  \ntwo"), "Q<br>two");
    CHECK_EQ(over("| a<br>\x02One\x01 **two** |\n|---|"), "| a<br>Q **two** |\n|---|");
    CHECK_EQ(over("- a  \n  **\x02" "b\x01**"), "- a<br>Q");
    CHECK_EQ(Rig("# One\x01").Press(Key::Enter, kShift).Type("Q").Markdown(), "# One<br>Q");
    // The last items of a list.
    CHECK_EQ(over("1. a\n2. \x02" "b\n3. c\x01\n4. d"), "1. a\n2. Q\n4. d");
    CHECK_EQ(over("- a\n- \x02![Rig](gray.jpg){#fig:r}\n\nb\x01"), "- a\n- Q");
    // Behind a line's end, above text that is right below a heading that goes, and a paste.
    CHECK_EQ(over("a\n\x02" "b\n\nc\x01"), "a Q");
    CHECK_EQ(over("> <https://a.b>\n> \x02" "b\n>\n> c\x01"), "> <https://a.b> Q");
    CHECK_EQ(over("\x02" "a\n# b\x01\nc"), "Q\n\nc");
    CHECK_EQ(over("a\x02" "b\n# c\x01\nd"), "aQ\n\nd");
    CHECK_EQ(Rig("- \x02One\x01 two\n  - b").Paste("Q").Markdown(), "- Q two\n  - b");
}

// Words of real documents typed over: the page has the letter in their place, and all else as it was.
RGUI_TEST("app.pageedit.words") {
    for (const char* const name : {"/README.md", "/external/rayomd/tester.md"}) {
        std::string markdown;
        CHECK(RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(std::string(rgui::test::SourceDir()) + name), 1u << 20, markdown));
        markdown = rgui::ui::NormalizeEditorText(markdown);
        Rig rig(markdown);
        size_t words = 0, next = 0;
        for (size_t from = 0, to = 0; from < markdown.size(); from = to + 1) {
            to = std::min(markdown.find_first_of(" \n", from), markdown.size());
            const std::string word = markdown.substr(from, to - from);
            const bool letters = std::all_of(word.begin(), word.end(), [](char c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; });
            if (from < next || word.empty() || !letters) continue;
            rig.editor.Select(from, to);
            rig.Build();
            const std::string selected = "[" + word + "]";
            std::string wanted = rig.Page();
            const size_t at = wanted.find(selected);
            if (at == std::string::npos || wanted.find(selected, at + 1) != std::string::npos) continue;   // not shown, or not told apart
            CHECK_EQ(rig.Type("Q").Page(), wanted.replace(at, selected.size(), "Q|"));
            while (rig.editor.Undo()) {}
            words++;
            next = to + markdown.size() / 150;
        }
        CHECK(words > 50);
    }
}

// What a key would make of the text around it is written as text, and what shows nothing there stays.
RGUI_TEST("app.pageedit.around_a_key") {
    CHECK_EQ(Rig("![](x.jpg) a \x01*d* e<!-- b -->").Type("*").Markdown(), "![](x.jpg) a \\**d* e<!-- b -->");
    CHECK_EQ(Rig("a \x01" "b $$ y $$ {#eq:e} c `d` e").Type("`").Markdown(), "a \\`b $$ y $$ {#eq:e} c `d` e");   // the sentence goes on
    CHECK_EQ(Rig("a **b**  \n&gt;\x01*c* d").Type(">").Page(), "a b/>>|c d");   // no quote on a later line
    CHECK_EQ(Rig("a **b**  \n\\#\x01*c* d").Type("*").Page(), "a b/#*|c d");
    CHECK_EQ(Rig("# On\x01" "e {x}\n\nt").Press(Key::Enter).Markdown(), "# On\n\ne {x}\n\nt");   // no name
    CHECK_EQ(Rig("# On\x01" "e {#sec:x}\n\nt").Press(Key::Enter).Markdown(), "# On {#sec:x}\n\ne\n\nt");
    CHECK_EQ(Rig("*a* \x01 *b*").Type("`").Page(), "a `| b");
    CHECK_EQ(Rig("b\x01$$y$$ {#eq:e}").Type("\\").Markdown(), "b\\\\$$y$$ {#eq:e}");   // no escape for the formula
    CHECK_EQ(Rig("[]\x01$$y$${#eq:e}]()}").Press(Key::Backspace).Markdown(), "\\[$$y$${#eq:e}]()}");   // no link around it
    CHECK_EQ(Rig("a\n~~b\x01~~ r").Press(Key::Backspace).Markdown(), "a\n r");   // no fence
    CHECK_EQ(Rig("1. +\x01+\n   a").Press(Key::Enter, kShift).Markdown(), "1. \\+  \n   \\+\n   a");   // no item, whatever comes behind it
}

// What an edit puts at a line's start, or into another block, stays the text it was.
RGUI_TEST("app.pageedit.stays_text") {
    // Behind a comment that has a line for itself now.
    CHECK_EQ(Rig("$$ y $$ {#eq:e}\x01 <!-- c -->+ ").Press(Key::Enter).Type("x").Markdown(), "$$ y $$ {#eq:e}\n\nx\n\n<!-- c -->\n\n\\+ ");
    CHECK_EQ(Rig("$$ y $$ {#eq:e}\x01 <!-- c -->2) ").Paste("`c`").Markdown(), "$$ y $$ {#eq:e}\n\n`c`\n\n<!-- c -->\n\n2\\) ");
    // A colon behind a note's number or a link is no definition, and those stay what they are.
    CHECK_EQ(Rig("a[^1]\n\n[^1]&#58;\x01 $$ y $$ {#eq:e}\n\n[^1]: n\n").Paste("b\nc").Markdown(),
             "a[^1]\n\n[^1]&#58;b\n\nc$$ y $$ {#eq:e}\n\n[^1]: n\n");
    CHECK_EQ(Rig("[^1]&#58;\x01\n![](x.jpg)\n\n[^1]: n\n").Press(Key::Delete).Markdown(), "[^1]&#58;![](x.jpg)\n\n[^1]: n\n");
    // A name typed in a heading with a line under it is text; a heading would not show a picture.
    CHECK_EQ(Rig("{#fig:e}\n\na\x01q}\n-").Type("{#sec:z}").Page(), "{#fig:e}\nh2 a{#sec:z}|q}");
    CHECK_EQ(Rig("#\x01![b](gray.jpg)").Type(" ").Markdown(), "\\# ![b](gray.jpg)");
    // A note referred to again is one still.
    CHECK_EQ(Rig("a[^1]\n\nb[^1] c\x01* d*\n\n[^1]: n\n").Type("*").Markdown(), "a[^1]\n\nb[^1] c** d*\n\n[^1]: n\n");
    CHECK_EQ(Rig("a[^1]\n\nb\x02[^1] c\x01 d\n\n[^1]: n\n").Press(Key::B, kCtrl).Markdown(), "a[^1]\n\nb[^1] **c** d\n\n[^1]: n\n");
    // A mark alone in front of a blank that stays, or of the text of a later line.
    CHECK_EQ(Rig("+\x02\n\nb\x01 ").Press(Key::Delete).Type("c").Page(), "+c|");
    CHECK_EQ(Rig("-\x02\n!\x01 b").Press(Key::Delete).Type("c").Page(), "-c| b");
    CHECK_EQ(Rig("`\x01\n\n`\n\\* ").Press(Key::Delete).Page(), "`|` *");
    CHECK_EQ(Rig("![](x)![](x)\x01\n\n![").Press(Key::Delete).Type("c").Markdown(), "![](x)![](x)c!\\[");
    // A list pasted above a paragraph takes its first line only as one that says there what it said.
    CHECK_EQ(Rig("\x01" "b\n\n-").Paste("- i\n- j").Markdown(), "- i\n- jb\n\n\\-");
    CHECK_EQ(Rig("\x01`  \n`").Paste("- i\n- j").Page(), "* i\n* j\n|`/`");
    CHECK_EQ(Rig("\x01<!-- c -->*e\n.*").Paste("- i\n- j").Page(), "* i\n* j|*e\n.*");
}

// Code by its indentation goes on in the blank line that ends it, which the page would not show.
RGUI_TEST("app.pageedit.indented_code") {
    Rig code("    code\x01\n\nx");
    CHECK_EQ(code.Press(Key::Enter).Type("y").Markdown(), "    code\n    y\n\nx");
    CHECK_EQ(code.Press(Key::Enter).Press(Key::Enter).Type("z").Markdown(), "    code\n    y\n\nz\n\nx");
    CHECK_EQ(Rig("- i\n\n      code\x01").Press(Key::Enter).Type("y").Markdown(), "- i\n\n      code\n      y");
    CHECK_EQ(Rig("\tcode\x01\n\nx").Press(Key::Enter).Type("y").Markdown(), "\tcode\n\ty\n\nx");
}

// What is only Obsidian's stays as it is written when its paragraph is written anew.
RGUI_TEST("app.pageedit.note_links") {
    const auto entered = [](const std::string& markdown) { return Rig(markdown, true).Press(Key::Enter).Markdown(); };
    CHECK_EQ(entered("See [[note]] for more\x01 of it."), "See [[note]] for more\n\nof it.");
    CHECK_EQ(Rig("See for\x01 %%not now%% more", true).Press(Key::Enter).Type("a").Markdown(), "See for\n\n%%not now%% amore");
    CHECK_EQ(Rig("**for\x01 %%not now%% more**", true).Press(Key::Enter).Type("a").Page(), "for\na|more");
    CHECK_EQ(entered("See [[note|that]] **for\x01 more** of%%not now%% it. ^id"),
             "See [[note|that]] **for**\n\n**more** of%%not now%% it. ^id");

    CHECK_EQ(Rig("See [[note]]\x01 for", true).Press(Key::Enter, kShift).Markdown(), "See [[note]]  \nfor");
    CHECK_EQ(Rig("- ![[note]] b\x01", true).Press(Key::Enter, kShift).Type("c").Markdown(), "- ![[note]] b  \n  c");
    CHECK_EQ(Rig("![[note]]\x01\n", true).Press(Key::Enter, kShift).Type("a").Markdown(), "![[note]]  \na\n");
    CHECK_EQ(Rig("a [[\xC5\xBC\xC3\xB3]] b\x01", true).Page(), "a \xC5\xBC\xC3\xB3 b|");
    // A formula that the page has in the title above it: what is typed there gets a place of its own.
    const std::string markdown = Rig("> [!NOTE] T &#96;\n>\n> $$x$$ {#eq:q}\x01", true).Type("a").Type("b").Markdown();
    CHECK_EQ(markdown, "> [!NOTE] T &#96;\n>\n> $$x$$ {#eq:q}\n\nab");
}
