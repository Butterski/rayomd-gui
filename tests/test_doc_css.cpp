// SPDX-License-Identifier: Apache-2.0
#include "doc/css.h"
#include "runner.h"

#include <string>
#include <vector>

using namespace rgui::doc;

namespace {

// The style of the last of `path`'s elements, each "name.class.class#id" in the one before it, under `css`.
struct Styled {
    StyleSheet sheet;
    explicit Styled(std::string_view css) { sheet.Add(css); }

    CssStyle operator()(std::string_view path, std::string_view inlineStyle = {}, std::string_view hints = {}) const {
        struct Part {
            std::string name, classes, id;
        };
        std::vector<Part> parts;
        for (size_t at = 0; at < path.size();) {
            const size_t end = std::min(path.find(' ', at), path.size());
            Part part;
            std::string* to = &part.name;
            for (const char c : path.substr(at, end - at)) {
                if (c == '.') {
                    to = &part.classes;
                    if (!to->empty()) *to += ' ';
                } else if (c == '#') {
                    to = &part.id;
                } else {
                    *to += c;
                }
            }
            parts.push_back(std::move(part));
            at = end + 1;
        }
        std::vector<CssElement> elements(parts.size());
        CssStyle style;
        for (size_t i = 0; i < parts.size(); i++) {
            elements[i].name = parts[i].name;
            elements[i].classes = parts[i].classes;
            elements[i].id = parts[i].id;
            elements[i].parent = i > 0 ? &elements[i - 1] : nullptr;
            const bool last = i + 1 == parts.size();
            if (last) elements[i].hints = hints;
            style = sheet.Resolve(elements[i], style, last ? inlineStyle : std::string_view(), 12, 480);
        }
        return style;
    }
};

constexpr Color kRed = 0xFFFF0000, kGreen = 0xFF008000, kBlue = 0xFF0000FF;

} // namespace

RGUI_TEST("doc.css.selectors") {
    const Styled styled(
        "p{color:red} .a{color:green} p.a.b{color:blue} #i{color:#010203} div p em{color:#040506} div > em{color:#070809}"
        "h1, h2 , .x{color:lime} [class~=\"q\"]{color:teal} [id=j]{color:navy} P{font-style:italic}"
        "table>tr > td p{color:orange} k m>n o{color:pink}");
    CHECK_EQ(styled("p").color, kRed);
    CHECK_EQ(styled("p").italic, true);
    CHECK_EQ(styled("p.a").color, kGreen);
    CHECK_EQ(styled("p.b.a").color, kBlue);
    CHECK_EQ(styled("p.a.b#i").color, 0xFF010203u);
    CHECK_EQ(styled("p.ab").color, kRed);
    CHECK_EQ(styled("div p span em").color, 0xFF040506u);
    CHECK_EQ(styled("div em").color, 0xFF070809u);
    CHECK_EQ(styled("div span em").color, kBlack);
    CHECK_EQ(styled("h2").color, 0xFF00FF00u);
    CHECK_EQ(styled("i.x").color, 0xFF00FF00u);
    CHECK_EQ(styled("i.p.q.r").color, 0xFF008080u);
    CHECK_EQ(styled("i#j").color, 0xFF000080u);
    CHECK_EQ(styled("table tr td div p").color, 0xFFFFA500u);
    CHECK_EQ(styled("table x tr td p").color, kRed);
    // A chain further up is found when the nearest one does not fit.
    CHECK_EQ(styled("k m n m x n o").color, 0xFFFFC0CBu);
    CHECK_EQ(styled("m n k o").color, kBlack);

    // What is not known matches nothing, and costs no other rule.
    const Styled unknown("p:first-line, p::before, p:first-child(2), p ~ p, p + , + p, p + > p, p[lang], p[class^=a], p:not(.x), {color:red} p{color:blue}");
    CHECK_EQ(unknown("p").color, kBlue);
    CHECK_EQ(Styled("p:hover{color:red}")("p").color, kBlack);
    CHECK_EQ(Styled("p, p:hover{color:red}")("p").color, kRed);

    StyleSheet typed;
    typed.Add("@namespace epub \"http://www.idpf.org/2007/ops\"; [epub|type~='note']{color:red} [epub\\:type=\"x y\"]{color:blue}"
              " .a\\:b{color:green} .\\31 0{color:teal}");
    CssElement element;
    element.name = "aside";
    element.type = "foot note";
    CHECK_EQ(typed.Resolve(element, {}, {}, 12, 480).color, kRed);
    element.type = "x y";
    CHECK_EQ(typed.Resolve(element, {}, {}, 12, 480).color, kBlue);
    element.type = {};
    element.classes = "a:b";
    CHECK_EQ(typed.Resolve(element, {}, {}, 12, 480).color, kGreen);
    element.classes = "10";
    CHECK_EQ(typed.Resolve(element, {}, {}, 12, 480).color, 0xFF008080u);
}

RGUI_TEST("doc.css.cascade") {
    const Styled styled("p{color:red;color:blue} p{font-weight:700} div p{font-weight:400} p{color:green!important}"
                        ".n{color:red} .n{color:inherit} u.k{color:initial} .m{margin:1px 2px 3px 4px;margin-left:auto}");
    CHECK_EQ(styled("p").color, kGreen);
    CHECK_EQ(styled("p").bold, true);
    CHECK_EQ(styled("div p").bold, false);
    CHECK_EQ(styled("p", "color:red;font-weight:normal").color, kGreen);
    CHECK_EQ(styled("p", "color:red;font-weight:normal").bold, false);
    CHECK_EQ(styled("p", "color:red !important").color, kRed);
    CHECK_EQ(styled("p b.n").color, kGreen);
    CHECK_EQ(styled("p u.k").color, kBlack);
    const CssStyle m = styled("div.m");
    CHECK_NEAR(m.margin.top, 0.75, 1e-6);
    CHECK_NEAR(m.margin.right, 1.5, 1e-6);
    CHECK_NEAR(m.margin.bottom, 2.25, 1e-6);
    CHECK_NEAR(m.margin.left, 0, 1e-6);
    CHECK(m.autoLeft && !m.autoRight);
    // Presentational attributes: over the browser's sheet, under any of the book's.
    CHECK(styled("p", {}, "text-align:right;color:red").align == Align::Right);
    CHECK_EQ(styled("p", {}, "text-align:right;color:red").color, kGreen);
    // Later sheets count over earlier ones, but not over a more specific rule.
    StyleSheet two;
    two.Add("i.x{color:red} i{font-size:20pt}");
    two.Add("i{color:blue;font-size:10pt}");
    CssElement element;
    element.name = "i";
    element.classes = "x";
    CHECK_EQ(two.Resolve(element, {}, {}, 12, 480).color, kRed);
    CHECK_NEAR(two.Resolve(element, {}, {}, 12, 480).size, 10, 1e-6);
    // A copy is a sheet of its own.
    StyleSheet copy = two;
    copy.Add("i{font-size:5pt}");
    CHECK_NEAR(two.Resolve(element, {}, {}, 12, 480).size, 10, 1e-6);
    CHECK_NEAR(copy.Resolve(element, {}, {}, 12, 480).size, 5, 1e-6);
}

RGUI_TEST("doc.css.values") {
    const Styled none("");
    const auto size = [&](const char* css) { return none("i", std::string("font-size:") + css).size; };
    CHECK_NEAR(size("16px"), 12, 1e-6);
    CHECK_NEAR(size("1.5em"), 18, 1e-6);
    CHECK_NEAR(size("2rem"), 24, 1e-6);
    CHECK_NEAR(size("50%"), 6, 1e-6);
    CHECK_NEAR(size("1in"), 72, 1e-4);
    CHECK_NEAR(size("2.54cm"), 72, 1e-3);
    CHECK_NEAR(size("25.4mm"), 72, 1e-3);
    CHECK_NEAR(size("1pc"), 12, 1e-6);
    CHECK_NEAR(size("2ex"), 12, 1e-6);
    CHECK_NEAR(size("x-large"), 18, 1e-6);
    CHECK_NEAR(size("smaller"), 10, 1e-6);
    CHECK_NEAR(size("12"), 12, 1e-6);        // no unit: not valid
    CHECK_NEAR(size("-3pt"), 12, 1e-6);
    CHECK_NEAR(size("1e30pt"), 1000, 1e-6);

    const auto color = [&](const char* css) { return none("i", std::string("color:") + css).color; };
    CHECK_EQ(color("#f80"), 0xFFFF8800u);
    CHECK_EQ(color("#F808"), 0x88FF8800u);
    CHECK_EQ(color("#0563c1"), 0xFF0563C1u);
    CHECK_EQ(color("#0563c180"), 0x800563C1u);
    CHECK_EQ(color("rgb(255, 0,128)"), 0xFFFF0080u);
    CHECK_EQ(color("RGBA(100%, 0%, 0%, .5)"), 0x80FF0000u);
    CHECK_EQ(color("rgb(1 2 3 / 100%)"), 0xFF010203u);
    CHECK_EQ(color("RebeccaPurple"), 0xFF663399u);
    CHECK_EQ(color("aliceblue"), 0xFFF0F8FFu);
    CHECK_EQ(color("yellowgreen"), 0xFF9ACD32u);
    CHECK_EQ(color("transparent"), 0u);
    CHECK_EQ(color("nosuch"), kBlack);
    CHECK_EQ(color("#12"), kBlack);
    CHECK_EQ(none("i", "color:red;background:currentColor").background, kRed);

    const CssStyle font = none("i", "font:italic 600 10pt/1.5 \"Times New Roman\", Georgia,serif");
    CHECK_EQ(font.family, "Times New Roman,Georgia,serif");
    CHECK_NEAR(font.size, 10, 1e-6);
    CHECK_NEAR(font.lineHeight, 1.5, 1e-6);
    CHECK(font.bold && font.italic);
    CHECK_EQ(none("b", "font:12pt x").bold, false);
    CHECK_NEAR(none("b", "font:caption").size, 12, 1e-6);
    CHECK_EQ(none("i", "font-weight:599").bold, false);
    CHECK_NEAR(none("p", "font-size:10pt;line-height:15pt").lineHeight, 1.5, 1e-6);
    CHECK_NEAR(none("p", "line-height:150%").lineHeight, 1.5, 1e-6);

    CssStyle box = none("p", "border:2px solid red;border-left:none;border-bottom-width:thick;padding:10% 1em");
    CHECK_NEAR(box.borders.top.width, 1.5, 1e-6);
    CHECK_EQ(box.borders.top.color, kRed);
    CHECK_NEAR(box.borders.left.width, 0, 1e-6);
    CHECK_NEAR(box.borders.bottom.width, 3.75, 1e-6);
    CHECK_NEAR(box.padding.top, 48, 1e-6);
    CHECK_NEAR(box.padding.left, 12, 1e-6);
    box = none("p", "color:blue;border-style:solid none;border-width:1pt");
    CHECK_NEAR(box.borders.top.width, 1, 1e-6);
    CHECK_EQ(box.borders.top.color, kBlue);
    CHECK_NEAR(box.borders.right.width, 0, 1e-6);
    CHECK_EQ(none("p", "background:url(\"a;b.png\") no-repeat #fff").background, 0xFFFFFFFFu);
    CHECK_EQ(none("mark", "background:none").background, 0u);

    CHECK(none("ul", "list-style:square inside").listStyle == ListStyle::Square);
    CHECK(none("ul", "list-style:none").listStyle == ListStyle::None);
    CHECK(none("p", "white-space:pre-wrap").whiteSpace == WhiteSpace::PreWrap);
    CHECK(none("p", "display:none").display == Display::None);
    CHECK(none("span", "display:block").display == Display::Block);
    CHECK(none("p", "page-break-before:always;break-after:avoid").breakBefore);
    CHECK(none("p", "page-break-before:always;break-after:avoid").keepNext);
    CHECK_NEAR(none("img", "vertical-align:-.25em").rise, -3, 1e-6);
    CHECK(none("img", "width:50%").width.unit == Length::Unit::Percent);
    CHECK_NEAR(none("img", "width:2em").width.value, 24, 1e-6);
    // Underlines go through to what is inside; "none" there does not take them off.
    CHECK_EQ(none("u b", "text-decoration:none").underline, true);
    CHECK_EQ(none("u", "text-decoration:none").underline, false);
    CHECK_EQ(none("u", "text-decoration:underline line-through").strike, true);
}

RGUI_TEST("doc.css.at_rules") {
    const Styled styled("@charset \"UTF-8\"; @import url(x.css); p{color:red} @media print{p{color:blue}} @media amzn-kf8{p{color:blue}}"
                        "@media screen and (min-width:1px){p{color:blue}} @media only screen, print{p{font-weight:bold}}"
                        "@media all{p{font-style:italic} @media print{p{color:blue}}} @supports (a:b){p{color:blue}}"
                        "@page{margin:0} /* p{color:blue} */ i{color:gre/**/en;color:green} <!-- b{color:green} -->");
    CHECK_EQ(styled("p").color, kRed);
    CHECK(styled("p").bold && styled("p").italic);
    CHECK_EQ(styled("i").color, kGreen);
    CHECK_EQ(styled("b").color, kGreen);

    StyleSheet fonts;
    fonts.Add("@font-face{font-family:\"My Font\";font-weight:bold;src:local(x),url(a.woff) format(\"woff\"),url('f/a.ttf')}"
              "@font-face{font-family:Other;font-style:italic;src:url( b.otf )} @font-face{font-family:NoSource}");
    CHECK_EQ(fonts.Fonts().size(), 2u);
    if (fonts.Fonts().size() == 2) {
        CHECK_EQ(fonts.Fonts()[0].family, "My Font");
        CHECK_EQ(fonts.Fonts()[0].source, "f/a.ttf");
        CHECK(fonts.Fonts()[0].bold && !fonts.Fonts()[0].italic);
        CHECK_EQ(fonts.Fonts()[1].source, "b.otf");
        CHECK(fonts.Fonts()[1].italic);
    }
}

RGUI_TEST("doc.css.browser_sheet") {
    const Styled none("");
    CHECK_NEAR(none("h1").size, 24, 1e-6);
    CHECK_NEAR(none("h1").margin.top, 24 * 0.67, 1e-4);
    CHECK(none("h6").bold);
    CHECK_NEAR(none("p").margin.top, 12, 1e-6);
    CHECK_NEAR(none("body").margin.top, 0, 1e-6);
    CHECK_NEAR(none("ul").padding.left, 30, 1e-6);
    CHECK_NEAR(none("ul li ul").margin.top, 0, 1e-6);
    CHECK(none("ol li").listStyle == ListStyle::Decimal);
    CHECK(none("ul li ul li").listStyle == ListStyle::Circle);
    CHECK_EQ(none("a").color, 0xFF0563C1u);
    CHECK(none("a").underline);
    CHECK(none("del").strike);
    CHECK_EQ(none("sup").script, 1);
    CHECK_EQ(none("sub").script, -1);
    CHECK_EQ(none("table tbody tr td").valign, 1);
    CHECK_EQ(Styled("tr{vertical-align:top}")("table tbody tr td").valign, 0);
    CHECK(none("table tr th").align == Align::Center);
    CHECK(none("script").display == Display::None);
    // "monospace" alone is a size smaller in browsers, but not inside itself, nor after a second name.
    CHECK_NEAR(none("code").size, 9.75, 1e-6);
    CHECK_NEAR(none("pre code").size, 9.75, 1e-6);
    CHECK_NEAR(Styled("code{font-family:monospace, monospace}")("code").size, 12, 1e-6);
    CHECK_EQ(Styled("code{font-family:'\"A B\"', \"\", serif}")("code").family, "A B,serif");
}

RGUI_TEST("doc.css.hostile") {
    // Unclosed and stray pieces: no rule after them is lost that a browser would keep.
    CHECK_EQ(Styled("p{color:red")("p").color, kRed);
    CHECK_EQ(Styled("} p{color:red}")("p").color, kRed);
    CHECK_EQ(Styled("p{color:\"red\n;} p{color:red}")("p").color, kRed);
    for (const char* css : {"@", "@media", "@media{", "\\", "p{\\", "[", "p[", "p[class", "p[class=", "p[class=\"", ".", "#", "p>", ">p{color:red}", "p{:}",
                            "p{color:}", "p{color:!important}", "p{font:}", "p{border:}", "/*", "\"", "p{margin:1px 2px 3px 4px 5px}", "*|*{color:red}", "|p{}"}) {
        const Styled broken(css);
        broken("div p.a#b", css);
    }
    // Sheets of many rules and selectors of many parts take bounded time for an element.
    std::string many;
    for (int i = 0; i < 40000; i++) many += "div p" + std::string(i % 7, ' ') + ",x>y z.c" + std::to_string(i) + "{color:red}";
    const Styled large(many);
    std::string deep;
    for (int i = 0; i < 500; i++) deep += "div ";
    size_t work = 0;
    CssElement element;
    element.name = "p";
    large.sheet.Resolve(element, {}, {}, 12, 480, &work);
    CHECK(work <= 100000);
    CHECK_EQ(large(deep + "p").color, kRed);
    std::string chain = "p";
    for (int i = 0; i < 100000; i++) chain += " p";
    CHECK_EQ(Styled(chain + "{color:red} p{color:blue}")("p p").color, kBlue);
    std::string nested(200000, '(');
    CHECK_EQ(Styled("p{color:red} b{" + nested)("p").color, kRed);
}

RGUI_TEST("doc.css.siblings") {
    // An element after another, `before` null for the first of its parent; both in `parent`.
    struct Element {
        const char* name;
        const char* classes = "";
    };
    const auto color = [](const StyleSheet& sheet, const Element* before, const Element& own, const Element& parent) {
        CssElement above, first, element;
        above.name = parent.name;
        above.classes = parent.classes;
        first.name = before ? before->name : "";
        first.classes = before ? before->classes : "";
        first.parent = element.parent = &above;
        element.name = own.name;
        element.classes = own.classes;
        if (before) element.after = sheet.Following(first);
        return sheet.Resolve(element, {}, {}, 12, 480).color;
    };
    StyleSheet sheet;
    sheet.Add("li + li{color:red} .a > .t + *{color:green} hr+h1.x , hr + h2{color:blue} div > :first-child{color:lime}"
              ".u:last-child + b{color:red} b:last-child i{color:red} i{color:teal}");
    const Element li{"li"}, ul{"ul"}, t{"p", "t"}, p{"p"}, a{"div", "s a"}, hr{"hr"}, h1{"h1"}, h1x{"h1", "x"}, h2{"h2"}, div{"div"}, b{"b"}, u{"u", "u"};
    CHECK_EQ(color(sheet, nullptr, li, ul), kBlack);
    CHECK_EQ(color(sheet, &li, li, ul), kRed);
    CHECK_EQ(color(sheet, &p, li, ul), kBlack);
    CHECK_EQ(color(sheet, &t, p, a), kGreen);
    CHECK_EQ(color(sheet, &t, p, ul), kBlack);
    CHECK_EQ(color(sheet, &p, p, a), kBlack);
    CHECK_EQ(color(sheet, &hr, h1, ul), kBlack);
    CHECK_EQ(color(sheet, &hr, h1x, ul), kBlue);
    CHECK_EQ(color(sheet, &hr, h2, ul), kBlue);
    CHECK_EQ(color(sheet, nullptr, p, div), 0xFF00FF00u);
    CHECK_EQ(color(sheet, &u, b, ul), kBlack);
    // Three in a row.
    StyleSheet chain;
    chain.Add("a + b + i{color:red}");
    CssElement one, two, three;
    one.name = "a";
    two.name = "b";
    three.name = "i";
    three.after = chain.Following(two);
    CHECK_EQ(chain.Resolve(three, {}, {}, 12, 480).color, kBlack);
    two.after = chain.Following(one);
    three.after = chain.Following(two);
    CHECK_EQ(chain.Resolve(three, {}, {}, 12, 480).color, kRed);
    CHECK_EQ(StyleSheet().AskedOfSiblings(), 0u);
    // More than there are bits for: the rest match nothing, and what matched before does.
    std::string many;
    for (int i = 0; i < 100; i++) many += ".c" + std::to_string(i) + " + p{color:red}";
    StyleSheet wide;
    wide.Add(many);
    CHECK_EQ(color(wide, &t, p, ul), kBlack);
    const Element first{"p", "c0"}, last{"p", "c99"};
    CHECK_EQ(color(wide, &first, p, ul), kRed);
    CHECK_EQ(color(wide, &last, p, ul), kBlack);

    // Of the last child's rules its margin below.
    const Styled below("p{margin:1em 0 2em} div > p:last-child{margin-bottom:0;color:red} .k{margin-bottom:3pt!important}");
    CHECK_NEAR(below("div p").margin.bottom, 24, 1e-4);
    CHECK_NEAR(below("div p").lastBelow, 0, 1e-4);
    CHECK_EQ(below("div p").color, kBlack);
    CHECK_NEAR(below("ul p").lastBelow, 24, 1e-4);
    CHECK_NEAR(below("div p.k").lastBelow, 3, 1e-4);
}

RGUI_TEST("doc.css.formulas") {
    const Styled styled(".w{--page: min(88vw, 40rem);--pad:1.5} .n{--page:10em}"
                        ".w table{font-size:max(0.5em, min(0.9em, calc(var(--page) / var(--t))))}"
                        ".w th{min-width:min(calc(1em * var(--w)), calc(var(--page) * (var(--w) + var(--pad)) / 100 - 1em * var(--pad)))}"
                        ".a{width:calc(100% - 2em);padding-left:calc(-3px);margin-left:calc( -3pt + 1pt );line-height:calc(1 + .5);gap:1em 2em}"
                        ".f{display:flex;gap:1em 2em} .r{aspect-ratio:3 / 2;width:var(--none, 7pt);height:var(--none)}"
                        ".b{width:calc(1em * 1em);height:calc(1em + 1);max-width:calc(1em / 0);min-width:calc(1em +)}"
                        ".c{width:clamp(1pt, 5pt, 3pt);height:min(3pt, 2pt, 4pt)} .l{width:var(--l);--l:calc(var(--l) + var(--l))}"
                        ".x{overflow-wrap:anywhere}");
    const auto table = [&](const char* path, const char* t) {
        CssElement div, element;
        div.name = "div";
        div.classes = path;
        element.name = "table";
        element.parent = &div;
        const CssStyle above = styled.sheet.Resolve(div, {}, t, 12, 480);
        return styled.sheet.Resolve(element, above, {}, 12, 480).size;
    };
    CHECK_NEAR(table("w", "--t:10"), 0.9 * 12, 1e-4);
    CHECK_NEAR(table("w", "--t:48"), 480 / 48.0, 1e-4);
    CHECK_NEAR(table("w", "--t:500"), 6, 1e-4);
    CHECK_NEAR(table("w n", "--t:12"), 12.0 * 10 / 12, 1e-4);   // an em is the element's that uses it
    CHECK_NEAR(table("w", ""), 12, 1e-4);                       // no --t: as if nothing were said
    CHECK_NEAR(styled("div.w table th", "--w:8").minWidth.value, 480 * 9.5 / 100 - 18, 1e-3);
    CHECK_NEAR(styled("div.w table th", "--w:2").minWidth.value, 0, 1e-6);   // below 0
    CHECK_NEAR(styled("i.a").width.value, 456, 1e-3);
    CHECK_NEAR(styled("i.a").padding.left, 0, 1e-6);
    CHECK_NEAR(styled("i.a").margin.left, -2, 1e-6);
    CHECK_NEAR(styled("i.a").lineHeight, 1.5, 1e-6);
    CHECK_NEAR(styled("i.a").gap, 0, 1e-6);
    CHECK_NEAR(styled("i.f").gap, 24, 1e-6);
    CHECK(styled("i.f").display == Display::Block);
    CHECK_NEAR(styled("i.r").ratio, 1.5, 1e-6);
    CHECK_NEAR(styled("i.r").width.value, 7, 1e-6);
    CHECK(styled("i.r").height.unit == Length::Unit::None);
    CHECK(styled("i.b").width.unit == Length::Unit::None && styled("i.b").height.unit == Length::Unit::None);
    CHECK(styled("i.b").maxWidth.unit == Length::Unit::None && styled("i.b").minWidth.unit == Length::Unit::None);
    CHECK_NEAR(styled("i.c").width.value, 3, 1e-6);
    CHECK_NEAR(styled("i.c").height.value, 2, 1e-6);
    CHECK(styled("i.l").width.unit == Length::Unit::None);      // and in no time
    CHECK(styled("p.x b").anywhere && !styled("p b").anywhere);
    // Variables pass on; a sheet's own over the parent's.
    const Styled passed("a{--c:3pt} b{--c:5pt} i{width:var(--c)}");
    CHECK_NEAR(passed("a u i").width.value, 3, 1e-6);
    CHECK_NEAR(passed("a b u i").width.value, 5, 1e-6);
    std::string many = "a{";
    for (int i = 0; i < 100; i++) many += "--v" + std::to_string(i) + ":" + std::string(i, '1') + ";";
    CHECK(Styled(many + "}")("a").variables->size() <= 16);
    CHECK(!Styled("a{color:red}")("a").variables);
}

RGUI_TEST("doc.css.direction") {
    const Styled styled("ul{margin-inline-start:3pt} .p{padding-left:1pt;padding-inline-start:5pt} .q{padding-inline-start:5pt;padding-left:1pt}"
                        ".b{border:0 solid red;border-inline-start-width:2pt} .r{direction:rtl} .e{text-align:end} .l{text-align:left}");
    // Browsers' indent of a list is where its lines start.
    CHECK_NEAR(styled("ul").padding.left, 30, 1e-6);
    CHECK_NEAR(styled("ul.r").padding.right, 30, 1e-6);
    CHECK_NEAR(styled("ul.r").padding.left, 0, 1e-6);
    CHECK_NEAR(styled("ul.r").margin.right, 3, 1e-6);
    CHECK_NEAR(styled("i.r i.p").padding.right, 5, 1e-6);
    CHECK_NEAR(styled("i.r i.p").padding.left, 1, 1e-6);
    // Of one place said twice the later counts.
    CHECK_NEAR(styled("i.p").padding.left, 5, 1e-6);
    CHECK_NEAR(styled("i.q").padding.left, 1, 1e-6);
    CHECK_NEAR(styled("i.r i.b").borders.right.width, 2, 1e-6);
    CHECK_NEAR(styled("i.r i.b").borders.left.width, 0, 1e-6);
    CHECK(styled("p").align == Align::Left && styled("p.r").align == Align::Right && styled("p.r p").align == Align::Right);
    CHECK(styled("p.e").align == Align::Right && styled("p.r p.e").align == Align::Left);
    CHECK(styled("p.r p.l").align == Align::Left && styled("p.r p.l p").align == Align::Left);
    CHECK(styled("p", {}, "direction:rtl").fromRight && styled("p.r p", "direction:ltr").align == Align::Left);
}
