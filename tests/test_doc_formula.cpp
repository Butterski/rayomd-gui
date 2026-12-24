// SPDX-License-Identifier: Apache-2.0
// Office Math and MathML as TeX. The engine is the oracle of the Office Math reader: what it writes
// for a formula, read back and written again, must be the same bytes.
#include "runner.h"

#include "core/math_layout.h"
#include "core/math_parser.h"
#include "core/omml.h"
#include "doc/formula.h"
#include "doc/math.h"
#include "gfx/path.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {
namespace {
#include "core/math_symbols.inc"
} // namespace
} // namespace TinyPdf::Internal

namespace {

using rgui::doc::MathmlToTex;
using rgui::doc::OmmlToTex;

namespace Engine = TinyPdf::Internal;

std::string Omml(std::string_view tex, bool display) {
    std::string omml;
    Engine::MathParseResult parsed;
    if (!Engine::AppendOmml(omml, tex, display, parsed)) omml.clear();
    return omml;
}

// Whether the formula, written by the engine as Office Math, comes back as TeX for the same markup.
void RoundTrip(const std::string& tex, bool display) {
    const std::string omml = Omml(tex, display);
    if (omml.empty()) {
        rgui::test::Fail(__FILE__, __LINE__, "the engine writes no Office Math for " + tex);
        return;
    }
    const std::string back = OmmlToTex(omml);
    const std::string again = Omml(back, display);
    if (again == omml) return;
    size_t at = 0;
    while (at < again.size() && at < omml.size() && again[at] == omml[at]) at++;
    at = at > 40 ? at - 40 : 0;
    rgui::test::Fail(__FILE__, __LINE__, std::string(display ? "display " : "inline ") + tex + "  ->  " + back +
     "\n    had " +
                     omml.substr(at, 200) + "\n    got " + again.substr(at < again.size() ? at : again.size(), 200));
}

// The markup of one inline m:oMath around `content`.
std::string Math(std::string_view content) {
    return "<m:oMath xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\">" + std::string(content) +
        "</m:oMath>";
}

struct Case {
    const char* markup;
    const char* tex;
};

void Expect(const std::string& got, const Case& test) {
    if (got != test.tex) {
        rgui::test::Fail(__FILE__, __LINE__, std::string(test.markup) + "\n    expected " + test.tex +
                                                 "\n    got      " + got);
    }
}

const char* const kFormulas[] = {
    // Letters, digits, punctuation, spaces.
    "x", "abc", "2x+3y=5", "x,y;z:w", "f(x)=y!", "a/b", "[0,1)", "a@b", "50\\%", "\\$5\\&\\#\\_", "\\{x\\}",
    "a\\backslash b", "a\\,b\\:c\\;d\\ e~f\\quad g\\qquad h\\enspace i", "a\\!b", "a\\hspace{3em}b",
    "a\\hspace{0.3em}b\\kern 2pt c", "\"x\"", "`x", "a<b>c", "a-b*c", "x?", "a\\colon b", "a.b",
    // Greek, variants, styles.
    "\\alpha\\beta x", "\\Gamma\\varGamma\\Delta\\varDelta", "\\mathit{\\Alpha}\\Alpha",
    "\\epsilon\\varepsilon\\phi\\varphi", "\\mathrm{\\alpha}\\alpha", "\\Upsilon\\varUpsilon", "\\mathbf{x}",
    "\\mathbf{\\alpha\\Gamma x1}", "\\boldsymbol{x+\\alpha=\\Gamma}", "\\boldsymbol{f(x)}", "\\mathbb{R}^n",
    "\\mathbb{ABC1}", "\\mathcal{L}(x)", "\\mathcal{ABC}", "\\mathfrak{g}", "\\mathsf{A}\\mathtt{B}", "\\mathrm{d}x",
    "\\mathrm{const}\\cdot x", "\\mathit{diff}", "\\R\\N\\Z\\Q\\C", "\\mathbf{\\mathit{x}}y", "{\\bf a b} c",
    "\\boldsymbol{\\nabla}\\times\\mathbf{E}", "\\mathbf{v}\\boldsymbol{+}\\mathbf{w}", "\\boldsymbol{\\%\\sum}",
    "\\mathrm{d2}", "\\hbar\\imath\\jmath\\ell\\Re\\Im\\wp", "\\pmb{x}",
    // Relations, negation, arrows, dots.
    "a\\le b\\geq c\\neq d\\approx e\\equiv f", "a\\not=b", "a\\not\\in B", "a\\not\\le b", "\\not\\sim", "\\not x",
    "\\not\\mathbf{x}", "\\not\\to", "\\not\\simeq", "a\\nmid b", "a\\mid b", "\\not{ab}", "a\\not{b}",
    "\\not\\frac{1}{2}", "\\nRightarrow\\nleq\\nsubseteq\\nvDash\\notni", "a\\to b\\mapsto c\\implies d\\iff e",
    "1,\\ldots,n", "a+\\cdots+b", "\\vdots\\ddots", "a\\dots b", "\\therefore\\because", "a\\pm b\\mp c",
    // Scripts and primes.
    "x^2", "x_i", "x_i^2", "x^{2n}", "x_{i,j}^{k+1}", "x^{y^{z}}", "{x^2}^3", "{x_1}^2", "x^2_{}", "^2", "{}^2",
    "a{}^2", "{}_a^bX", "x_{{}}", "x^{{}2}", "f'", "f''(x)", "x'^2", "x_1'^2", "x'_1", "f^\\prime",
    "f^{\\prime\\prime}", "f^{\\prime*}", "\\prime", "x\\prime y", "x'''''''''", "'", "{ab}^2", "12^2", "{12}^2",
    "\\mathbf{x}^2", "\\mathrm{ab}_{c}", "\\text{ab}^2", "\\left(x\\right)^2", "\\frac{a}{b}^2", "\\sqrt{x}^2",
    "\\hat{x}_i^2", "x^\\alpha y", "x^{-1}", "x^{+}", "x^*", "x^{**}", "x^{\\text{max}}", "x_{\\mathrm{max}}",
    "{\\,}^2", "\\alpha^\\beta_\\gamma", "x^{\\frac12}", "|_a^b", "=_a", "e^{i\\pi}+1=0", "x^{'}", "a^{b'}", "x^)",
    "x^[", "x^]", "x_{\\sin}",
    // Fractions and roots.
    "\\frac{a}{b}", "\\frac12", "\\frac{1}{1+\\frac{1}{x}}", "\\dfrac{\\sum_a b}{c}", "\\tfrac12",
    "\\cfrac{1}{2+\\cfrac{1}{3}}", "\\binom{n}{k}", "\\dbinom{n}{k}\\tbinom ab", "a\\over b", "{a+b\\over c+d}",
    "{n\\choose k}", "{a\\atop b}", "x{a\\atop b}y", "\\frac{}{}", "\\frac{}{2}", "\\left({a\\atop b}\\right)",
    "\\left[{a\\atop b}\\right]", "\\sqrt{2}", "\\sqrt x", "\\sqrt[3]{x+y}", "\\sqrt[n+1]{\\sqrt{x}}", "\\sqrt[{]}]{x}",
    "\\sqrt{}", "\\sqrt[{}]{x}", "\\sqrt{[}", "\\frac{\\alpha}{\\beta}x", "\\sqrt\\alpha b",
    // Big operators and their arguments.
    "\\sum_{i=1}^n i^2", "\\sum_{i=1}^{n} (i+1)", "\\sum x", "\\sum^n x", "\\sum_i", "\\sum_i=1", "\\sum_i+x",
    "\\sum_i{}+x", "\\sum_i{}x", "\\sum_i{ab}c", "\\sum_i\\sum_j a_{ij}", "\\sum\\limits_i x", "\\sum\\nolimits_i x",
    "\\int_0^1 f(x)\\,dx", "\\int\\limits_0^1 f", "\\int f\\,dx", "\\iint_D f", "\\iiint_V f\\oint_C g",
    "\\prod_{k}k\\coprod_k k", "\\bigcup_{i}A_i", "\\bigcup_i^n A", "\\bigcap\\limits_i A", "\\bigcup\\nolimits_i A",
    "\\bigoplus_i\\bigotimes_j\\bigvee_k\\bigwedge_l\\bigodot_m\\biguplus_n\\bigsqcup_o V", "{\\sum}_i x", "\\sum'",
    "\\sum'_i x", "\\sum^{\\prime}_i x", "{\\sum_i}x", "\\sum_i|x|", "\\sum_i(x)", "\\sum_i\\,x", "\\int_a^b -x\\,dx",
    "\\sum_i\\frac{1}{i}", "\\sum_i\\mathbf{x}y", "\\sum_i\\text{a}", "\\sum_i\\left(x\\right)",
    "\\sum_1\\sum_2\\sum_3\\sum_4\\sum_5\\sum_6\\sum_7\\sum_8\\sum_9\\sum_a\\sum_b x", "\\frac{\\sum_i}{2}x",
    "\\sum_i{\\sum_j}x", "\\sum_i=\\sum_jx", "\\sum_i\\sum_j=x", "\\sum_{i}\\sin x", "\\sum_i\\sin=x",
    "\\sum_{\\substack{a\\\\b}}x", "x_{\\begin{gathered}a\\\\b\\end{gathered}}", "\\sum_{\\sum_i i}x",
    "{\\sum\\limits_i}x", "\\int_{-\\infty}^{\\infty}e^{-x^2}dx=\\sqrt{\\pi}", "\\smallint_a b", "\\mathop{X}_a",
    "\\overset{!}{\\sum}x", "\\boldsymbol{\\sum_i x}",
    // Functions.
    "\\sin x", "\\sin(x)", "\\sin", "\\sin=x", "{\\sin}x", "\\mathrm{sin}x", "\\sin^2 x", "\\sin^{-1}(x)", "{\\sin}^2x",
    "\\sin^2", "\\sin\\cos x", "\\log_2 n", "\\lim_{x\\to 0}f(x)", "\\lim_{x\\to 0}", "\\lim\\limits_a x",
    "\\lim\\nolimits_a x", "{\\lim_a}x", "\\max_{a}^{b}c", "\\argmax_x f(x)", "\\liminf_n\\limsup_n a",
    "\\operatorname{foo}x", "\\operatorname{foo}", "\\operatorname*{ess\\,sup}_x f", "\\operatorname{foo-bar}x",
    "\\operatorname{foo-bar}", "\\operatorname{a*}x", "\\operatorname{}x", "\\operatorname{x^2}y",
    "\\operatorname{\\mathit{f}}x", "\\operatorname{\\alpha\\Gamma}x", "\\sgn(x)", "\\tr", "a\\bmod b",
    "a\\equiv b\\pmod n", "a\\mod b", "a\\pod b", "\\sin{}x", "\\sin{x+y}z",
    "\\sin\\sin\\sin\\sin\\sin\\sin\\sin\\sin\\sin\\sin x", "\\gcd(a,b)", "\\Pr[X]", "\\sin'x", "\\det A",
    "\\exp\\left(x\\right)", "\\operatorname*{foo}_a^b x", "\\sin\\frac{x}{2}", "\\sin|x|", "\\ln\\sum_i x",
    "\\sin\\,x", "\\bmod\\cup[", "\\underset{a}{\\bmod}", "\\boldsymbol{\\max\\colon}", "\\sin\\boldsymbol{=}x",
    "\\foo-\\bar", "\\operatorname{a+b}x",
    // Delimiters.
    "\\left(\\frac{a}{b}\\right)", "\\left[x\\right)", "\\left\\{x\\right\\}", "\\left.x\\right|_{0}^{1}",
    "\\left|x\\right|", "\\left\\|x\\right\\|", "\\left\\langle x\\middle|y\\right\\rangle",
    "\\left(a\\middle|b\\middle/c\\right)", "\\left(a\\middle|b\\middle|c\\right)", "\\left(\\middle.\\right)",
    "\\left(\\right)", "\\left\\lfloor x\\right\\rfloor\\left\\lceil y\\right\\rceil", "\\left/x\\right\\backslash",
    "\\left\\uparrow x\\right\\Downarrow", "\\left\\updownarrow x\\right\\Updownarrow", "|x|", "\\|x\\|", "|x|+|y|",
    "|x", "{|}x{|}", "|x+|y||", "\\big(x\\big)", "\\Bigl[x\\Bigr]", "\\bigm|", "\\Big\\|x", "\\lvert x\\rvert",
    "\\rvert x\\lvert", "\\langle x|y\\rangle", "\\lfloor x\\rfloor", "\\abs{x}\\norm{v}",
    "\\bra{a}\\ket{b}\\braket{c}", "\\left(\\left(x\\right)\\right)", "\\left(x_1,\\ldots,x_n\\right)",
    "\\left<x\\right>", "\\left(^2\\right)", "\\{x\\mid x>0\\}", "a|b|c|d",
    // Accents and decorations.
    "\\hat{x}\\check{x}\\tilde{x}\\acute{x}\\grave{x}\\dot{x}\\ddot{x}\\dddot{x}\\breve{x}\\bar{x}\\mathring{x}\\vec{x}",
    "\\widehat{ABC}", "\\widetilde{ab}", "\\hat{ab}", "\\hat{\\imath}", "\\hat{}", "\\bar{\\bar{x}}",
    "\\overline{a+b}\\underline{c}", "\\overrightarrow{AB}\\overleftarrow{AB}\\overleftrightarrow{AB}",
    "\\overbrace{a+b}^{n}\\underbrace{c+d}_{m}", "\\underbrace{x}", "\\underbrace{x}^a_b", "\\overset{a}{b}",
    "\\underset{a}{b}", "\\overset{a}{\\underset{b}{c}}", "\\underset{a}{\\overset{b}{c}}", "\\stackrel{def}{=}",
    "x\\overset{!}{=}y", "\\underset{x}{\\max}y", "\\xrightarrow{f}", "\\xrightarrow[a]{b}", "\\xleftarrow[a+b]{}",
    "\\xrightarrow[{]}]{b}", "\\overset{\\prime}{x}", "\\overset{}{x}", "\\boxed{x=1}",
    "\\cancel{x}\\bcancel{y}\\xcancel{z}", "\\phantom{x}\\hphantom{x}\\vphantom{x}", "\\substack{a\\\\b}", "\\fbox{a}",
    "{\\underbrace{x}}_a", "\\overset{a}{\\bigcup}",
    // Text.
    "\\text{if }x>0", "\\text{a  b}", "\\text{a\\ \\ b}", "\\text{50\\% of \\$5 \\& \\#1 a\\_b \\{c\\}}",
    "\\text{a\\textbackslash b}", "\\text{don't}", "\\text{``quoted''}",
    "\\text{za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 it's}", "\\textbf{bold}\\textit{it}", "\\textbf{\\textit{both}}",
    "\\text{a $x^2$ b}", "\\text{a\\textbf{b}c}", "\\textbf{a\\dots b}", "\\text{a\\dots}", "\\text{a^b~c}",
    "\\text{a\\~b}", "\\mbox{x y}", "\\text{ }", "\\text{-}", "x\\text{ and }y", "\\text{a-b}",
    // Environments.
    "\\begin{matrix}a&b\\\\c&d\\end{matrix}", "\\begin{pmatrix}a&b\\\\c&d\\end{pmatrix}",
    "\\begin{bmatrix}1\\end{bmatrix}", "\\begin{Bmatrix}a&b\\end{Bmatrix}", "\\begin{vmatrix}a&b\\\\c&d\\end{vmatrix}",
    "\\begin{Vmatrix}a\\\\b\\end{Vmatrix}", "\\begin{pmatrix*}[r]1&2\\\\-1&3\\end{pmatrix*}",
    "\\begin{matrix*}[l]a\\\\b\\end{matrix*}", "\\left(\\begin{array}{cc|c}1&2&3\\\\4&5&6\\end{array}\\right)",
    "\\begin{array}{lcr}a&b&c\\end{array}", "\\begin{array}{cc}a\\\\b\\end{array}",
    "\\begin{smallmatrix}a&b\\\\c&d\\end{smallmatrix}", "f(x)=\\begin{cases}1&x>0\\\\0&\\text{else}\\end{cases}",
    "\\begin{cases}a\\\\b\\end{cases}", "\\begin{rcases}a&b\\\\c&d\\end{rcases}",
    "\\begin{dcases}\\sum_a b&c\\end{dcases}", "\\begin{aligned}a&=b\\\\&=c\\end{aligned}",
    "\\begin{aligned}a&=b&c&=d\\\\e&=f&g&=h\\end{aligned}", "a&=b\\\\c&=d", "a\\\\b",
    "\\begin{gathered}a\\\\b\\end{gathered}", "\\begin{gather}a\\\\b\\end{gather}",
    "\\begin{align}a&=b\\tag{1}\\\\c&=d\\tag{2}\\end{align}", "\\begin{gather}a\\tag{A}\\\\b\\end{gather}",
    "x=1\\tag{1}", "x=1\\tag*{*}", "\\begin{equation}a=b\\tag{3}\\end{equation}",
    "\\begin{align}a&=b\\tag{1}\\end{align}", "\\begin{multline}a\\\\+b\\end{multline}",
    "\\begin{eqnarray}a&=&b\\\\c&=&d\\end{eqnarray}", "\\begin{split}a&=b\\\\&+c\\end{split}",
    "\\begin{matrix}a&\\\\&b\\end{matrix}", "\\begin{matrix}&\\\\&\\end{matrix}", "\\begin{matrix}\\end{matrix}",
    "\\begin{matrix}a\\\\{}\\end{matrix}", "\\begin{matrix}\\\\a\\end{matrix}", "\\begin{matrix}a\\\\[x]\\end{matrix}",
    "\\begin{matrix}a\\\\{*}\\end{matrix}",
    "\\begin{pmatrix}\\frac{1}{2}&\\begin{matrix}a\\\\b\\end{matrix}\\end{pmatrix}",
    "\\begin{aligned}&{}^2\\\\&^2\\end{aligned}", "\\begin{aligned}a&\\\\b&c\\end{aligned}",
    "\\begin{aligned}\\sum_i&x\\\\y&z\\end{aligned}", "\\begin{matrix}\\sum_i&x\\end{matrix}",
    "\\begin{matrix}\\sum_i\\\\x\\end{matrix}", "\\begin{array}{c|c}a&b\\\\\\hline c&d\\end{array}",
    "\\begin{matrix}\\sum_a b\\end{matrix}", "\\begin{aligned}\\lim_a b\\end{aligned}", "\\begin{foo}a&b\\end{foo}",
    "\\left\\{\\begin{matrix}a\\\\b\\end{matrix}\\right.",
    "\\left\\{\\begin{aligned}a&=b\\\\c&=d\\end{aligned}\\right.",
    // Classes, styles, ignored commands, the author's shorthands.
    "\\displaystyle\\sum_a b", "\\textstyle\\sum_a b", "{\\displaystyle\\sum_a b}c", "\\textcolor{red}{x}y",
    "\\mathrel{x}\\mathbin{y}", "a\\nonumber", "\\ref{eq}", "\\smash{x}y",
    // Whole formulas.
    "x=\\frac{-b\\pm\\sqrt{b^2-4ac}}{2a}", "\\nabla\\cdot\\mathbf{E}=\\frac{\\rho}{\\varepsilon_0}",
    "\\zeta(s)=\\sum_{n=1}^{\\infty}\\frac{1}{n^s}=\\prod_p\\frac{1}{1-p^{-s}}",
    "\\frac{\\partial^2 u}{\\partial t^2}=c^2\\nabla^2u",
    "\\int_{\\partial\\Omega}\\omega=\\int_\\Omega\\mathrm{d}\\omega", "P(A\\mid B)=\\frac{P(B\\mid A)P(A)}{P(B)}",
    "A=\\begin{pmatrix}a_{11}&\\cdots&a_{1n}\\\\\\vdots&\\ddots&\\vdots\\\\a_{m1}&\\cdots&a_{mn}\\end{pmatrix}",
    "\\lim_{n\\to\\infty}\\left(1+\\frac{1}{n}\\right)^n=e", "i\\hbar\\frac{\\partial}{\\partial t}\\Psi=\\hat{H}\\Psi",
};

RGUI_TEST("doc.formula.office_round_trip") {
    for (const char* tex : kFormulas) {
        RoundTrip(tex, false);
        RoundTrip(tex, true);
    }
}

// Formulas whose markup comes back changed, and why.
RGUI_TEST("doc.formula.office_no_round_trip") {
    const Case cases[] = {
        // In an m:eqArr "&" is Office Math's alignment mark, so the one TeX typesets there reads as that.
        {"\\begin{gathered}a\\&b\\\\c\\end{gathered}", "\\begin{aligned}a&b\\\\c\\end{aligned}"},
        // The hyphen and star of a name are the minus and the asterisk of a formula when no name is around them.
        {"\\operatorname{-}", "-"},
        // The engine's run of a prime and what follows it in one font reads as a prime and a superscript.
        {"x^{{\\prime y}}", "x'^y"},
        // Letters the formula fonts lack go to the text font, letters of a mathematical alphabet to theirs.
        {"\xD0\xB6", "\\text{\xD0\xB6}"},
        {"\xF0\x9D\x90\x80", "\\mathbf{A}"},
        // The solidus of \not over a group lands on its last character, which has a negation of its own.
        {"\\not{a\\in}", "a\\not\\in"},
    };
    for (const Case& test : cases) {
        const std::string omml = Omml(test.markup, false);
        const std::string back = OmmlToTex(omml);
        Expect(back, test);
        CHECK(Omml(back, false) != omml);
    }
}

RGUI_TEST("doc.formula.office_every_symbol") {
    using namespace TinyPdf::Internal;
    for (const MathCommand& command : kMathCommands) {
        const std::string tex = std::string("\\") + (kMathCommandNames + command.name);
        switch (command.kind) {
        case kCmdGlyph: case kCmdComposite: case kCmdNegated: case kCmdDelimiter: case kCmdBlackboard: case kCmdOpName:
            for (const std::string& formula : {tex, "a" + tex + " b", "x_" + tex, tex + "_a^b x", "\\boldsymbol{" +
             tex + "}",
                                               "\\mathrm{" + tex + "}", "\\mathbf{a" + tex + "}", "\\not" + tex}) {
                RoundTrip(formula, false);
                RoundTrip(formula, true);
            }
            break;
        case kCmdAccent: case kCmdOverUnder: case kCmdEnclose: case kCmdPhantom: case kCmdPaired: case kCmdMathFont:
            for (const std::string& formula : {tex + "{x}", tex + "{x+1}y", tex + "{x}^2", "\\sum_i" + tex + "{ab}c"}) {
                RoundTrip(formula, false);
                RoundTrip(formula, true);
            }
            break;
        default:
            break;
        }
    }
    for (unsigned c = 0x21; c < 0x7F; c++) {
        if (kMathAscii[c - 0x20].fontClass == 0) continue;
        RoundTrip(std::string(1, static_cast<char>(c)), false);
        RoundTrip("a" + std::string(1, static_cast<char>(c)) + "b", true);
    }
}

// Word's markup, its run properties and control properties in the places it puts them.
#define W_RPR "<w:rPr><w:rFonts w:ascii=\"Cambria Math\" w:hAnsi=\"Cambria Math\"/><w:lang w:val=\"en-US\"/></w:rPr>"
#define CTRL "<m:ctrlPr><w:rPr><w:rFonts w:ascii=\"Cambria Math\" w:hAnsi=\"Cambria Math\"/><w:i/></w:rPr></m:ctrlPr>"
#define R(text) "<m:r>" W_RPR "<m:t>" text "</m:t></m:r>"
#define UP(text) "<m:r><m:rPr><m:sty m:val=\"p\"/></m:rPr>" W_RPR "<m:t>" text "</m:t></m:r>"
#define E(content) "<m:e>" content "</m:e>"

RGUI_TEST("doc.formula.office_word") {
    const Case cases[] = {
        // Runs.
        {R("a+b=c"), "a+b=c"},
        {R("E=m") "<m:sSup><m:sSupPr>" CTRL "</m:sSupPr>" E(R("c")) "<m:sup>" R("2") "</m:sup></m:sSup>", "E=mc^2"},
        {"<m:r><m:rPr><m:sty m:val=\"b\"/></m:rPr><w:rPr><w:b/></w:rPr><m:t>v</m:t></m:r>", "\\mathbf{v}"},
        {"<m:r><m:rPr><m:sty m:val=\"bi\"/></m:rPr><m:t>f(x)=1</m:t></m:r>", "\\boldsymbol{f(x)=1}"},
        {"<m:r><m:rPr><m:scr m:val=\"double-struck\"/></m:rPr><m:t>R</m:t></m:r>", "\\mathbb{R}"},
        {"<m:r><m:rPr><m:scr m:val=\"script\"/><m:sty m:val=\"p\"/></m:rPr><m:t>L</m:t></m:r>", "\\mathcal{L}"},
        {"<m:r><m:rPr><m:scr m:val=\"fraktur\"/><m:sty m:val=\"p\"/></m:rPr><m:t>gA</m:t></m:r>", "\\mathfrak{gA}"},
        {"<m:r><m:rPr><m:scr m:val=\"sans-serif\"/></m:rPr><m:t>A</m:t></m:r>", "\\mathsf{A}"},
        {"<m:r><m:rPr><m:scr m:val=\"monospace\"/></m:rPr><m:t>x</m:t></m:r>", "\\mathtt{x}"},
        {"<m:r><m:rPr><m:nor/></m:rPr>" W_RPR "<m:t xml:space=\"preserve\"> if </m:t></m:r>" R("x"), "\\text{ if }x"},
        {"<m:r><m:rPr><m:nor/></m:rPr><w:rPr><w:b/><w:i w:val=\"0\"/></w:rPr><m:t>max &amp; 5%</m:t></m:r>",
         "\\textbf{max \\& 5\\%}"},
        {R("&lt;x&gt;") "<m:r><m:t>&#x3B1;</m:t></m:r>", "<x>\\alpha"},
        {"<m:r><m:t> x </m:t></m:r>", "x"},
        {R("\xF0\x9D\x91\xA5\xF0\x9D\x90\x80\xF0\x9D\x94\xB8\xE2\x84\x8B\xF0\x9D\x9B\xBC\xF0\x9D\x9F\x8F\xE2\x84\x8E"),
         "x\\mathbf{A}\\mathbb{A}\\mathcal{H}\\alpha\\mathbf{1}h"},
        {UP("\xCE\x93") R("\xCE\x93") UP("\xCF\x80"), "\\Gamma\\varGamma\\mathrm{\\pi}"},
        {R("x\xE2\x80\x89y\xE2\x81\x9Fz\xE2\x80\x83w\xC2\xA0v"), "x\\,y\\:z\\quad w~v"},
        {R("\xD1\x81\xD0\xBA\xD0\xBE\xD1\x80") R("=v"), "\\text{\xD1\x81\xD0\xBA\xD0\xBE\xD1\x80}=v"},
        {R("L\xC3\xA4nge"), "\\text{L\xC3\xA4nge}"},
        {R("a\xE2\x8A\x95" "b\xE2\x89\xA0" "c\xE2\x89\xB0" "d\xE2\x88\x9D\xCC\xB8" "e\xE2\xA9\xBD" "f\xE2\x8B\x83"),
         "a\\oplus b\\neq c\\nleq d\\not\\propto e\\leq f\\bigcup"},
        {R("f'(x)"), "f'(x)"},
        {UP("sin") R("x"), "{\\sin}x"},
        {UP("rank") R("=1"), "\\mathrm{rank}=1"},
        {R("x") "<w:del w:id=\"1\">" R("old") "</w:del><w:ins w:id=\"2\">" R("y")
         "</w:ins><w:bookmarkStart w:id=\"3\" w:name=\"b\"/>", "xy"},
        {"<m:r><w:rPr><w:rFonts w:ascii=\"Cambria Math\"/></w:rPr><w:br/><m:t>x</m:t></m:r>", "x"},
        {"<m:unknown>" R("x") "</m:unknown>", "x"},
        // Fractions and roots.
        {"<m:f><m:fPr>" CTRL "</m:fPr><m:num>" R("a") "</m:num><m:den>" R("b+1") "</m:den></m:f>", "\\frac a{b+1}"},
        {"<m:f><m:fPr><m:type m:val=\"bar\"/></m:fPr><m:num/><m:den>" R("2") "</m:den></m:f>", "\\frac{}2"},
        {"<m:f><m:fPr><m:type m:val=\"noBar\"/>" CTRL "</m:fPr><m:num>" R("a") "</m:num><m:den>" R("b")
         "</m:den></m:f>", "{a\\atop b}"},
        {"<m:f><m:fPr><m:type m:val=\"lin\"/></m:fPr><m:num>" R("a") "</m:num><m:den>" R("b") "</m:den></m:f>", "{a/b}"},
        {"<m:f><m:fPr><m:type m:val=\"skw\"/></m:fPr><m:num>" R("1") "</m:num><m:den>" R("2") "</m:den></m:f>", "{^1/{}_2}"},
        {"<m:d><m:dPr>" CTRL "</m:dPr>" E("<m:f><m:fPr><m:type m:val=\"noBar\"/></m:fPr><m:num>" R("n")
         "</m:num><m:den>" R("k") "</m:den></m:f>") "</m:d>", "\\binom nk"},
        {"<m:rad><m:radPr><m:degHide m:val=\"1\"/>" CTRL "</m:radPr><m:deg/>" E(R("x")) "</m:rad>", "\\sqrt x"},
        {"<m:rad><m:radPr><m:degHide m:val=\"on\"/></m:radPr><m:deg/>" E(R("x+1")) "</m:rad>", "\\sqrt{x+1}"},
        {"<m:rad><m:radPr>" CTRL "</m:radPr><m:deg>" R("3") "</m:deg>" E(R("x")) "</m:rad>", "\\sqrt[3]x"},
        // Scripts.
        {"<m:sSub><m:sSubPr>" CTRL "</m:sSubPr>" E(R("x")) "<m:sub>" R("i,j") "</m:sub></m:sSub>", "x_{i,j}"},
        {"<m:sSubSup><m:sSubSupPr><m:alnScr/>" CTRL "</m:sSubSupPr>" E(R("x")) "<m:sub>" R("i") "</m:sub><m:sup>"
         R("2") "</m:sup></m:sSubSup>", "x_i^2"},
        {"<m:sPre><m:sPrePr>" CTRL "</m:sPrePr><m:sub>" R("6") "</m:sub><m:sup>" R("14") "</m:sup>" E(UP("C"))
         "</m:sPre>", "_6^{14}\\mathrm{C}"},
        {R("a") "<m:sPre><m:sub>" R("6") "</m:sub><m:sup/>" E(R("C")) "</m:sPre>", "a{}_6C"},
        {"<m:sSup>" E(R("f")) "<m:sup>" R("\xE2\x80\xB2") "</m:sup></m:sSup>", "f'"},
        {"<m:sSup>" E(R("ab")) "<m:sup>" R("n") "</m:sup></m:sSup>", "{ab}^n"},
        {"<m:sSup>" E("") "<m:sup>" R("n") "</m:sup></m:sSup>", "^n"},
        {"<m:sSup>" E(R("x")) "<m:sup><m:argPr><m:argSz m:val=\"-1\"/></m:argPr>" R("n") "</m:sup></m:sSup>", "x^n"},
        // N-ary operators.
        {"<m:nary><m:naryPr><m:chr m:val=\"\xE2\x88\x91\"/><m:limLoc m:val=\"undOvr\"/>" CTRL "</m:naryPr><m:sub>"
         R("i=1") "</m:sub><m:sup>" R("n") "</m:sup>" E(R("ai")) "</m:nary>", "\\sum\\limits_{i=1}^n{ai}"},
        {"<m:nary><m:naryPr><m:chr m:val=\"\xE2\x88\x91\"/><m:limLoc m:val=\"subSup\"/><m:supHide m:val=\"1\"/>"
         "</m:naryPr><m:sub>" R("i") "</m:sub><m:sup/>" E(R("a")) "</m:nary>" R("+b"), "\\sum_ia+b"},
        {"<m:nary><m:naryPr>" CTRL "</m:naryPr><m:sub>" R("0") "</m:sub><m:sup>" R("1") "</m:sup>" E(R("x"))
         "</m:nary>" R("y"), "\\int_0^1xy"},
        {"<m:nary><m:naryPr><m:subHide m:val=\"1\"/><m:supHide m:val=\"1\"/></m:naryPr><m:sub/><m:sup/>" E(R("fdx"))
         "</m:nary>", "\\int fdx"},
        {"<m:nary><m:naryPr><m:chr m:val=\"\xE2\x8B\x83\"/><m:supHide m:val=\"1\"/></m:naryPr><m:sub>" R("i")
         "</m:sub><m:sup/>" E(R("Ai")) "</m:nary>", "\\bigcup\\limits_iAi"},
        {"<m:nary><m:naryPr><m:chr m:val=\"\xE2\x88\xAF\"/><m:supHide m:val=\"1\"/></m:naryPr><m:sub>" R("S")
         "</m:sub><m:sup/>" E(R("F")) "</m:nary>", "\xE2\x88\xAF_SF"},
        {"<m:nary><m:naryPr><m:chr m:val=\"\xE2\x88\x91\"/><m:limLoc m:val=\"subSup\"/></m:naryPr><m:sub>" R("i")
         "</m:sub><m:sup/><m:e/></m:nary>" R("x"), "\\sum_i{}x"},
        // Functions and limits.
        {"<m:func><m:funcPr>" CTRL "</m:funcPr><m:fName>" UP("sin") "</m:fName>" E(R("2x")) "</m:func>", "\\sin{2x}"},
        {"<m:func><m:fName><m:sSup><m:sSupPr>" CTRL "</m:sSupPr>" E(UP("cos")) "<m:sup>" R("2")
         "</m:sup></m:sSup></m:fName>" E(R("x")) "</m:func>", "\\cos^2x"},
        {"<m:func><m:fName><m:limLow><m:limLowPr>" CTRL "</m:limLowPr>" E(UP("lim")) "<m:lim>"
         R("n\xE2\x86\x92\xE2\x88\x9E") "</m:lim></m:limLow></m:fName>" E(R("a")) "</m:func>",
         "\\lim\\limits_{n\\rightarrow\\infty}a"},
        {"<m:func><m:fName>" UP("sgn") "</m:fName>" E(R("x")) "</m:func>", "\\operatorname{sgn}x"},
        {"<m:func><m:fName>" UP("lim sup") "</m:fName>" E(R("x")) "</m:func>", "\\limsup x"},
        {"<m:func><m:fName>" UP("ln") "</m:fName><m:e/></m:func>", "\\ln"},
        {"<m:limUpp>" E(R("=")) "<m:lim>" UP("def") "</m:lim></m:limUpp>", "\\overset{\\mathrm{def}}="},
        {"<m:limLow>" E("<m:groupChr><m:groupChrPr>" CTRL "</m:groupChrPr>" E(R("a+b")) "</m:groupChr>") "<m:lim>"
         R("n") "</m:lim></m:limLow>", "\\underbrace{a+b}_n"},
        // Accents, bars, groups.
        {"<m:acc><m:accPr>" CTRL "</m:accPr>" E(R("x")) "</m:acc>", "\\hat x"},
        {"<m:acc><m:accPr><m:chr m:val=\"\xCC\x85\"/></m:accPr>" E(R("AB")) "</m:acc>", "\\bar{AB}"},
        {"<m:acc><m:accPr><m:chr m:val=\"\xE2\x83\x97\"/></m:accPr>" E(R("v")) "</m:acc>", "\\vec v"},
        {"<m:acc><m:accPr><m:chr m:val=\"&#x303;\"/></m:accPr>" E(R("ab")) "</m:acc>", "\\widetilde{ab}"},
        {"<m:bar><m:barPr>" CTRL "</m:barPr>" E(R("x")) "</m:bar>", "\\underline x"},
        {"<m:bar><m:barPr><m:pos m:val=\"top\"/></m:barPr>" E(R("x")) "</m:bar>", "\\overline x"},
        {"<m:groupChr><m:groupChrPr><m:chr m:val=\"\xE2\x8F\x9E\"/><m:pos m:val=\"top\"/><m:vertJc m:val=\"bot\"/>"
         "</m:groupChrPr>" E(R("ab")) "</m:groupChr>", "\\overbrace{ab}"},
        {"<m:groupChr><m:groupChrPr><m:chr m:val=\"\xE2\x86\x92\"/><m:vertJc m:val=\"bot\"/></m:groupChrPr>"
         E(R("yes")) "</m:groupChr>", "\\xrightarrow{yes}"},
        // Delimiters.
        {"<m:d><m:dPr>" CTRL "</m:dPr>" E(R("x")) "</m:d>", "\\left(x\\right)"},
        {"<m:d>" E(R("x")) E(R("y")) "</m:d>", "\\left(x\\middle|y\\right)"},
        {"<m:d><m:dPr><m:begChr m:val=\"[\"/><m:endChr m:val=\"]\"/></m:dPr>" E("") "</m:d>", "\\left[\\right]"},
        {"<m:d><m:dPr><m:begChr m:val=\"{\"/><m:sepChr m:val=\",\"/><m:endChr m:val=\"}\"/></m:dPr>" E(R("a"))
         E(R("b")) "</m:d>", "\\left\\{a,b\\right\\}"},
        {"<m:d><m:dPr><m:begChr m:val=\"\x01\"/><m:endChr m:val=\"&#x5D;\"/></m:dPr>" E(R("x")) "</m:d>",
         "\\left.x\\right]"},
        {"<m:d><m:dPr><m:begChr m:val=\"\"/><m:endChr m:val=\"|\"/></m:dPr>" E(R("f")) "</m:d>", "\\left.f\\right|"},
        {"<m:d><m:dPr><m:begChr m:val=\"\xE2\x8C\x8A\"/><m:endChr m:val=\"\xE2\x8C\x8B\"/></m:dPr>" E(R("x"))
         "</m:d>", "\\left\\lfloor x\\right\\rfloor"},
        {"<m:d><m:dPr><m:begChr m:val=\"\xE2\x9F\xA6\"/><m:endChr m:val=\"\xE2\x9F\xA7\"/></m:dPr>" E(R("x"))
         "</m:d>", "\xE2\x9F\xA6x\xE2\x9F\xA7"},
        // Matrices and equations.
        {"<m:d><m:dPr>" CTRL "</m:dPr>" E("<m:m><m:mPr><m:mcs><m:mc><m:mcPr><m:count m:val=\"2\"/>"
         "<m:mcJc m:val=\"center\"/></m:mcPr></m:mc></m:mcs>" CTRL "</m:mPr><m:mr>" E(R("a")) E(R("b"))
         "</m:mr><m:mr>" E(R("c")) E(R("d")) "</m:mr></m:m>") "</m:d>", "\\begin{pmatrix}a&b\\\\c&d\\end{pmatrix}"},
        {"<m:m><m:mr>" E(R("a")) E(R("b")) "</m:mr></m:m>", "\\begin{matrix}a&b\\end{matrix}"},
        {"<m:m><m:mPr><m:mcs><m:mc><m:mcPr><m:count m:val=\"1\"/><m:mcJc m:val=\"left\"/></m:mcPr></m:mc><m:mc><m:mcPr>"
         "<m:mcJc m:val=\"right\"/></m:mcPr></m:mc></m:mcs></m:mPr><m:mr>" E(R("a")) E(R("b")) "</m:mr></m:m>",
         "\\begin{array}{lr}a&b\\end{array}"},
        {"<m:d><m:dPr><m:begChr m:val=\"{\"/><m:endChr m:val=\"\"/></m:dPr>" E("<m:eqArr><m:eqArrPr>" CTRL
         "</m:eqArrPr>" E(R("1,&amp;x&gt;0")) E(R("0,&amp;x=0")) "</m:eqArr>") "</m:d>",
         "\\begin{cases}1,&x>0\\\\0,&x=0\\end{cases}"},
        {"<m:eqArr><m:eqArrPr/>" E(R("a&amp;=b")) E(R("&amp;=c")) "</m:eqArr>", "\\begin{aligned}a&=b\\\\&=c\\end{aligned}"},
        {"<m:eqArr>" E(R("a")) E(R("b")) "</m:eqArr>", "\\begin{gathered}a\\\\b\\end{gathered}"},
        // Boxes, phantoms.
        {"<m:box><m:boxPr><m:opEmu m:val=\"1\"/>" CTRL "</m:boxPr>" E(R(":=")) "</m:box>", ":="},
        {"<m:borderBox><m:borderBoxPr>" CTRL "</m:borderBoxPr>" E(R("x")) "</m:borderBox>", "\\boxed{x}"},
        {"<m:borderBox><m:borderBoxPr><m:strikeTLBR m:val=\"1\"/></m:borderBoxPr>" E(R("x")) "</m:borderBox>",
         "\\boxed{\\bcancel{x}}"},
        {"<m:borderBox><m:borderBoxPr><m:hideTop m:val=\"1\"/><m:hideLeft m:val=\"1\"/><m:hideRight m:val=\"1\"/>"
         "</m:borderBoxPr>" E(R("x")) "</m:borderBox>", "\\underline{x}"},
        {"<m:phant><m:phantPr><m:show m:val=\"0\"/>" CTRL "</m:phantPr>" E(R("x")) "</m:phant>", "\\phantom x"},
        {"<m:phant><m:phantPr><m:zeroWid m:val=\"1\"/></m:phantPr>" E(R("x")) "</m:phant>", "x"},
        // Nothing to show.
        {"", ""},
        {"<m:r><m:t></m:t></m:r>", ""},
        {"<m:r><m:t>x</m:t>", ""},
    };
    for (const Case& test : cases) Expect(OmmlToTex(Math(test.markup)), test);

    const std::string paragraph = "<m:oMathPara><m:oMathParaPr><m:jc m:val=\"left\"/></m:oMathParaPr>";
    const Case displayed[] = {
        {"<m:nary><m:naryPr><m:chr m:val=\"\xE2\x88\x91\"/></m:naryPr><m:sub>" R("i") "</m:sub><m:sup/>" E(R("a"))
         "</m:nary>", "\\sum_ia"},
        {"<m:eqArr><m:eqArrPr><m:maxDist m:val=\"1\"/>" CTRL "</m:eqArrPr>" E(R("E=m#") "<m:d>" E(R("1")) "</m:d>")
         "</m:eqArr>", "E=m\\tag{1}"},
        {R("a") "</m:oMath><m:oMath>" R("b"), "\\begin{gathered}a\\\\b\\end{gathered}"},
    };
    for (const Case& test : displayed) Expect(OmmlToTex(paragraph + Math(test.markup) + "</m:oMathPara>"), test);
}

#undef W_RPR
#undef CTRL
#undef R
#undef UP
#undef E

RGUI_TEST("doc.formula.mathml_annotation") {
    const Case cases[] = {
        {"<math><semantics><mrow><mi>x</mi></mrow><annotation encoding=\"application/x-tex\">"
         " x^2 &lt; \\alpha </annotation></semantics></math>", "x^2 < \\alpha"},
        {"<math><semantics><mi>x</mi><annotation encoding=\"TeX\">a</annotation></semantics></math>", "a"},
        {"<math><semantics><mi>x</mi><annotation encoding=\"LaTeX\"><![CDATA[a&b]]></annotation></semantics></math>", "a&b"},
        {"<m:math xmlns:m=\"http://www.w3.org/1998/Math/MathML\"><m:semantics><m:mi>x</m:mi>"
         "<m:annotation encoding=\"application/x-tex\">b</m:annotation></m:semantics></m:math>", "b"},
        // Not TeX, empty, or of a part of the formula only: the markup counts.
        {"<math><semantics><msup><mi>x</mi><mn>2</mn></msup><annotation encoding=\"StarMath 5.0\">x^{2}</annotation>"
         "</semantics></math>", "x^2"},
        {"<math><semantics><mi>x</mi><annotation encoding=\"application/x-tex\"> </annotation></semantics></math>", "x"},
        {"<math><semantics><mi>x</mi><annotation encoding=\"application/x-tex\">a</annotation></semantics><mo>+</mo>"
         "<mn>1</mn></math>", "x+1"},
        {"<math><semantics><mi>x</mi><annotation encoding=\"application/x-tex\">a</annotation></semantics>", ""},
    };
    for (const Case& test : cases) Expect(MathmlToTex(test.markup), test);
}

#define M(content) "<math xmlns=\"http://www.w3.org/1998/Math/MathML\">" content "</math>"
#define BLOCK(content) "<math display=\"block\">" content "</math>"

RGUI_TEST("doc.formula.mathml_elements") {
    const Case cases[] = {
        // Tokens.
        {M("<mi>x</mi><mo>+</mo><mn>12</mn>"), "x+12"},
        {M("<mi mathvariant=\"normal\">d</mi><mi>x</mi>"), "\\mathrm{d}x"},
        {M("<mi>sin</mi><mo>&#x2061;</mo><mi>x</mi>"), "\\sin x"},
        {M("<mi>foo</mi><mo>&#x2061;</mo><mi>x</mi>"), "\\operatorname{foo}x"},
        {M("<msub><mi>log</mi><mn>2</mn></msub><mo>&#x2061;</mo><mi>x</mi>"), "\\log_2x"},
        {M("<mi>Pr</mi><mi>ab</mi>"), "\\Pr\\mathrm{ab}"},
        {M("<mi mathvariant=\"bold\">v</mi><mi mathvariant=\"double-struck\">R</mi><mi mathvariant=\"script\">L</mi>"
         "<mi mathvariant=\"fraktur\">g</mi>"), "\\mathbf{v}\\mathbb{R}\\mathcal{L}\\mathfrak{g}"},
        {M("<mi>\xE2\x84\x9D</mi><mi>\xF0\x9D\x92\x9C</mi><mi mathvariant=\"normal\">\xCE\x93</mi><mi>&#x3B1;</mi>"),
         "\\mathbb{R}\\mathcal{A}\\Gamma\\alpha"},
        {M("<mn>1,234.5</mn><mo>,</mo><mn>2</mn>"), "1{,}234.5,2"},
        {M("<mn>2</mn><mo>&#x2062;</mo><mi>x</mi><mo>&#x2212;</mo><mi>y</mi><mo>-</mo><mi>z</mi>"), "2x-y-z"},
        {M("<mi>f</mi><mo stretchy=\"false\">(</mo><mi>x</mi><mo stretchy=\"false\">)</mo>"), "f(x)"},
        {M("<mtext>if&#160;</mtext><mi>x</mi><mtext mathvariant=\"bold\">b</mtext><mtext>&#160;</mtext><mi>y</mi>"),
         "\\text{if }x\\textbf{b}~y"},
        {M("<mi>a</mi><mspace width=\"0.1667em\"/><mspace width=\"1em\"/><mspace width=\"thickmathspace\"/>"
         "<mspace width=\"-0.1667em\"/><mspace width=\"1.5em\"/><mi>b</mi>"), "a\\,\\quad\\;\\!\\hspace{1.5em}b"},
        {M("\n  <mrow>\n <mi> x </mi>\n  </mrow>\n"), "x"},
        // Fractions and roots.
        {M("<mfrac><mi>a</mi><mrow><mi>b</mi><mo>+</mo><mn>1</mn></mrow></mfrac>"), "\\frac a{b+1}"},
        {M("<mfrac linethickness=\"0\"><mi>a</mi><mi>b</mi></mfrac>"), "{a\\atop b}"},
        {M("<mrow><mo>(</mo><mfrac linethickness=\"0px\"><mi>n</mi><mi>k</mi></mfrac><mo>)</mo></mrow>"), "\\binom nk"},
        {M("<mfrac bevelled=\"true\"><mn>1</mn><mn>2</mn></mfrac>"), "{^1/{}_2}"},
        {M("<msqrt><mi>x</mi><mo>+</mo><mn>1</mn></msqrt><mroot><mi>x</mi><mn>3</mn></mroot>"), "\\sqrt{x+1}\\sqrt[3]x"},
        // Scripts.
        {M("<msup><mi>x</mi><mn>2</mn></msup><msub><mi>x</mi><mi>i</mi></msub><msubsup><mi>x</mi><mi>i</mi><mrow><mn>"
         "2</mn><mi>n</mi></mrow></msubsup>"), "x^2x_ix_i^{2n}"},
        {M("<msup><mrow><mo>(</mo><mfrac><mi>a</mi><mi>b</mi></mfrac><mo>)</mo></mrow><mn>2</mn></msup>"),
         "\\left(\\frac ab\\right)^2"},
        {M("<msup><mi>f</mi><mo>&#x2032;</mo></msup><msup><mi>f</mi><mo>&#x2033;</mo></msup>"), "f'f''"},
        {M("<mmultiscripts><mi>X</mi><mi>c</mi><mi>d</mi><mprescripts/><mi>a</mi><none/></mmultiscripts>"), "_aX_c^d"},
        // Limits, by what the operator and the style do.
        {M("<munderover><mo>&#x2211;</mo><mrow><mi>i</mi><mo>=</mo><mn>1</mn></mrow><mi>n</mi></munderover><mi>"
         "i</mi>"), "\\sum_{i=1}^ni"},
        {M("<munder><mo movablelimits=\"false\">&#x2211;</mo><mi>i</mi></munder>"), "\\sum\\limits_i"},
        {BLOCK("<munderover><mo>&#x2211;</mo><mi>i</mi><mi>n</mi></munderover><msubsup><mo>&#x222B;</mo><mn>0</mn><mn>"
         "1</mn></msubsup>"), "\\sum_i^n\\int_0^1"},
        {BLOCK("<msub><mo>&#x2211;</mo><mi>i</mi></msub><munder><mo>&#x222B;</mo><mi>C</mi></munder>"),
         "\\sum\\nolimits_i\\int\\limits_C"},
        {BLOCK("<munder><mo movablelimits=\"true\">lim</mo><mrow><mi>x</mi><mo>&#x2192;</mo><mn>0</mn></mrow></munder>"
         "<mi>f</mi>"), "\\lim_{x\\rightarrow0}f"},
        {BLOCK("<munder><mrow><mi>argmax</mi><mo>&#x2061;</mo></mrow><mi>x</mi></munder><mi>f</mi>"),
         "\\operatorname*{argmax}_xf"},
        {M("<mstyle displaystyle=\"true\" scriptlevel=\"0\"><munder><mo>&#x2211;</mo><mi>i</mi></munder></mstyle>"
         "<mstyle displaystyle=\"true\"><mi>x</mi></mstyle>"), "{\\displaystyle\\sum_i}x"},
        {M("<mstyle displaystyle=\"true\"><mfrac><mi>a</mi><mi>b</mi></mfrac></mstyle>"), "\\dfrac ab"},
        // Accents, lines, braces.
        {M("<mover accent=\"true\"><mi>x</mi><mo stretchy=\"false\">^</mo></mover><mover><mi>x</mi><mo>&#xAF;</mo>"
         "</mover><mover><mi>x</mi><mo>&#x2D9;</mo></mover>"), "\\hat x\\bar x\\dot x"},
        {M("<mover accent=\"true\"><mrow><mi>a</mi><mi>b</mi></mrow><mo stretchy=\"true\">~</mo></mover>"),
         "\\widetilde{ab}"},
        {M("<mover><mi>v</mi><mo stretchy=\"false\">&#x2192;</mo></mover><mover accent=\"true\"><mi>v</mi><mo>"
         "&#x20D7;</mo></mover><mover><mrow><mi>A</mi><mi>B</mi></mrow><mo>&#x2192;</mo></mover>"),
         "\\vec v\\vec v\\overrightarrow{AB}"},
        {M("<mover accent=\"true\"><mrow><mi>a</mi><mi>b</mi></mrow><mo stretchy=\"true\">&#x203E;</mo></mover><munder>"
         "<mi>x</mi><mo>&#x5F;</mo></munder>"), "\\overline{ab}\\underline x"},
        {M("<munder><munder><mrow><mi>a</mi><mo>+</mo><mi>b</mi></mrow><mo>&#x23DF;</mo></munder><mi>n</mi></munder>"
         "<mover><mover><mi>a</mi><mo>&#x23DE;</mo></mover><mi>m</mi></mover>"), "\\underbrace{a+b}_n\\overbrace a^m"},
        {M("<mover><mo>=</mo><mi>d</mi></mover><munder><mi>a</mi><mi>b</mi></munder><munderover><mo>&#x2192;</mo><mi>"
         "b</mi><mi>a</mi></munderover>"), "\\overset d=\\underset ba\\xrightarrow[b]a"},
        // Delimiters.
        {M("<mo>(</mo><mi>a</mi><mo>)</mo><mo>+</mo><mo>(</mo><mfrac><mi>b</mi><mi>c</mi></mfrac><mo>)</mo>"),
         "(a)+\\left(\\frac bc\\right)"},
        {M("<mrow><mo fence=\"true\">[</mo><mi>x</mi><mo fence=\"true\">)</mo></mrow>"), "\\left[x\\right)"},
        {M("<mrow><mo>|</mo><mfrac><mi>b</mi><mi>c</mi></mfrac><mo>|</mo></mrow>"), "\\left|\\frac bc\\right|"},
        {M("<mrow><mo fence=\"true\">&#x27E8;</mo><mi>a</mi><mo fence=\"true\">|</mo><mi>b</mi><mo fence=\"true\">"
         "&#x27E9;</mo></mrow>"), "\\left\\langle a\\middle|b\\right\\rangle"},
        {M("<msub><mrow><mo fence=\"true\"></mo><mi>f</mi><mo fence=\"true\">&#x2223;</mo></mrow><mn>0</mn></msub>"),
         "\\left.f\\right|_0"},
        {M("<mfenced open=\"{\" close=\"\" separators=\"; ,\"><mi>a</mi><mi>b</mi><mi>c</mi><mi>d</mi></mfenced>"
         "<mfenced><mi>x</mi></mfenced>"), "\\left\\{a;b,c,d\\right.\\left(x\\right)"},
        // Tables.
        {M("<mtable><mtr><mtd><mi>a</mi></mtd><mtd><mi>b</mi></mtd></mtr><mtr><mtd><mi>c</mi></mtd></mtr></mtable>"),
         "\\begin{matrix}a&b\\\\c\\end{matrix}"},
        {M("<mrow><mo>[</mo><mtable><mtr><mtd><mn>1</mn></mtd></mtr></mtable><mo>]</mo></mrow>"),
         "\\begin{bmatrix}1\\end{bmatrix}"},
        {M("<mtable columnalign=\"left center\" columnlines=\"solid\"><mtr><mtd><mi>a</mi></mtd><mtd><mi>b</mi></mtd>"
         "</mtr></mtable>"), "\\begin{array}{l|c}a&b\\end{array}"},
        // Boxes and what does not show.
        {M("<menclose notation=\"box\"><mi>x</mi></menclose><menclose notation=\"updiagonalstrike downdiagonalstrike\">"
         "<mi>x</mi></menclose><menclose notation=\"top\"><mi>x</mi></menclose>"),
         "\\boxed{x}\\xcancel{x}\\overline{x}"},
        {M("<mphantom><mi>x</mi></mphantom><mpadded width=\"0\"><mphantom><mi>x</mi></mphantom></mpadded>"
         "<mpadded width=\"+1em\"><mi>y</mi></mpadded>"), "\\phantom x\\vphantom xy"},
        {M("<maction actiontype=\"toggle\"><mi>a</mi><mi>b</mi></maction><merror><mtext>e</mtext></merror>"), "a\\text{e}"},
        // Content markup: its text.
        {M("<apply><plus/><ci>x</ci><cn>1</cn></apply>"), "x1"},
        {M(""), ""},
        {"", ""},
        {"<math><mi>x</mi>", ""},
        {"<math><mi>x</mn></math>", ""},
    };
    for (const Case& test : cases) Expect(MathmlToTex(test.markup), test);
}

// The quadratic formula, a sum, a case distinction and aligned equations in the markup of each writer.
RGUI_TEST("doc.formula.mathml_writers") {
    const Case cases[] = {
        // MathJax 3 (its MathML input jax and assistive markup).
        {"<math xmlns=\"http://www.w3.org/1998/Math/MathML\" display=\"block\"><mi>x</mi><mo>=</mo>"
         "<mrow data-mjx-texclass=\"ORD\"><mfrac><mrow><mo>&#x2212;</mo><mi>b</mi><mo>&#xB1;</mo><msqrt><msup><mi>"
         "b</mi><mn>2</mn></msup><mo>&#x2212;</mo><mn>4</mn><mi>a</mi><mi>c</mi></msqrt></mrow><mrow><mn>2</mn><mi>"
         "a</mi></mrow></mfrac></mrow><mo>.</mo></math>",
         "x=\\frac{-b\\pm\\sqrt{b^2-4ac}}{2a}."},
        {"<math display=\"block\"><mrow data-mjx-texclass=\"INNER\"><mo data-mjx-texclass=\"OPEN\">(</mo><munderover>"
         "<mo data-mjx-texclass=\"OP\">&#x2211;</mo><mrow data-mjx-texclass=\"ORD\"><mi>k</mi><mo>=</mo><mn>1</mn>"
         "</mrow><mi>n</mi></munderover><msub><mi>a</mi><mi>k</mi></msub><mo data-mjx-texclass=\"CLOSE\">)</mo></mrow>"
         "</math>",
         "\\left(\\sum_{k=1}^na_k\\right)"},
        {"<math display=\"block\">"
         "<mtable displaystyle=\"true\" columnalign=\"right left right left\" columnspacing=\"0em 2em 0em\">"
         "<mtr><mtd><mi>a</mi></mtd><mtd><mi></mi><mo>=</mo><mi>b</mi></mtd></mtr>"
         "<mtr><mtd></mtd><mtd><mi></mi><mo>=</mo><mi>c</mi></mtd></mtr></mtable></math>",
         "\\begin{aligned}a&=b\\\\&=c\\end{aligned}"},
        {"<math display=\"block\"><mtable displaystyle=\"true\"><mlabeledtr><mtd id=\"mjx-eqn:1\"><mtext>(1)</mtext>"
         "</mtd><mtd><mi>E</mi><mo>=</mo><mi>m</mi></mtd></mlabeledtr></mtable></math>",
         "E=m\\tag{1}"},
        // KaTeX without its annotation.
        {"<math><mrow><mrow><mo fence=\"true\">(</mo>"
         "<mtable rowspacing=\"0.16em\" columnalign=\"center center\" columnspacing=\"1em\"><mtr><mtd>"
         "<mstyle scriptlevel=\"0\" displaystyle=\"false\"><mi>a</mi></mstyle></mtd><mtd>"
         "<mstyle scriptlevel=\"0\" displaystyle=\"false\"><mi>b</mi></mstyle></mtd></mtr></mtable><mo fence=\"true\">"
         ")</mo></mrow></mrow></math>",
         "\\begin{pmatrix}a&b\\end{pmatrix}"},
        {"<math><mrow><mi>f</mi><mo stretchy=\"false\">(</mo><mi>x</mi><mo stretchy=\"false\">)</mo><mo>=</mo><mrow>"
         "<mo fence=\"true\">{</mo><mtable rowspacing=\"0.36em\" columnalign=\"left left\" columnspacing=\"1em\"><mtr>"
         "<mtd><mstyle scriptlevel=\"0\" displaystyle=\"false\"><mn>1</mn></mstyle></mtd><mtd>"
         "<mstyle scriptlevel=\"0\" displaystyle=\"false\"><mrow><mi>x</mi><mo>&gt;</mo><mn>0</mn></mrow></mstyle>"
         "</mtd></mtr><mtr><mtd><mstyle scriptlevel=\"0\" displaystyle=\"false\"><mn>0</mn></mstyle></mtd><mtd>"
         "<mstyle scriptlevel=\"0\" displaystyle=\"false\"><mtext>else</mtext></mstyle></mtd></mtr></mtable></mrow>"
         "</mrow></math>",
         "f(x)=\\begin{cases}1&x>0\\\\0&\\text{else}\\end{cases}"},
        {"<math display=\"block\"><mtable rowspacing=\"0.25em\" columnalign=\"right left\" columnspacing=\"0em\"><mtr>"
         "<mtd><mstyle scriptlevel=\"0\" displaystyle=\"true\"><mi>a</mi></mstyle></mtd><mtd>"
         "<mstyle scriptlevel=\"0\" displaystyle=\"true\"><mrow><mrow></mrow><mo>=</mo><mfrac><mn>1</mn><mn>2</mn>"
         "</mfrac></mrow></mstyle></mtd></mtr></mtable></math>",
         "\\begin{aligned}a&=\\frac12\\end{aligned}"},
        // Pandoc.
        {"<math display=\"inline\" xmlns=\"http://www.w3.org/1998/Math/MathML\"><semantics><mrow><msub><mi>x</mi><mi>"
         "i</mi></msub><mo>=</mo><mrow><mo stretchy=\"true\" form=\"prefix\">{</mo><mtable><mtr>"
         "<mtd columnalign=\"left\" style=\"text-align: left\"><mn>1</mn></mtd>"
         "<mtd columnalign=\"left\" style=\"text-align: left\"><mtext mathvariant=\"normal\">if </mtext><mi>i</mi>"
         "</mtd></mtr></mtable></mrow></mrow></semantics></math>",
         "x_i=\\begin{cases}1&\\text{if}i\\end{cases}"},
        // LibreOffice.
        {"<math xmlns=\"http://www.w3.org/1998/Math/MathML\" display=\"block\"><semantics><mrow><mrow><mi>E</mi>"
         "<mo stretchy=\"false\">=</mo><mi>m</mi></mrow><mrow><mo fence=\"true\" form=\"prefix\" stretchy=\"true\">"
         "(</mo><mrow><mfrac><mn>1</mn><mi>c</mi></mfrac></mrow><mo fence=\"true\" form=\"postfix\" stretchy=\"true\">"
         ")</mo></mrow></mrow><annotation encoding=\"StarMath 5.0\">E = m left ( 1 over c right )</annotation>"
         "</semantics></math>",
         "E=m\\left(\\frac1c\\right)"},
    };
    for (const Case& test : cases) Expect(MathmlToTex(test.markup), test);
}

#undef M
#undef BLOCK

std::string Repeat(std::string_view text, size_t count) {
    std::string out;
    out.reserve(text.size() * count);
    for (size_t i = 0; i < count; i++) out += text;
    return out;
}

// Milliseconds of one call; `result` gets what it returned.
double Milliseconds(std::string (*convert)(std::string_view), const std::string& markup, std::string& result) {
    const auto start = std::chrono::steady_clock::now();
    result = convert(markup);
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

RGUI_TEST("doc.formula.hostile") {
    constexpr double kMostMs = 400;   // far above what linear work takes, sanitizers included
    std::string result;

    // More levels than the XML reader follows: nothing. Fewer, but more than a formula has: the inner
    // ones flat.
    const std::string fraction = "<m:f><m:num>", closed = "</m:num><m:den><m:r><m:t>2</m:t></m:r></m:den></m:f>";
    CHECK(Milliseconds(OmmlToTex, Math(Repeat(fraction, 10000) + Repeat(closed, 10000)), result) < kMostMs);
    CHECK(result.empty());
    OmmlToTex(Math(Repeat(fraction, 200) + "<m:r><m:t>x</m:t></m:r>" + Repeat(closed, 200))).swap(result);
    CHECK(result.find("x222") != std::string::npos);
    CHECK_EQ(result.compare(0, 10, "\\frac{\\fra"), 0);
    MathmlToTex("<math>" + Repeat("<msup><mi>x</mi>", 200) + "<mi>y</mi>" + Repeat("</msup>", 200) + "</math>").swap(result);
    CHECK(result.find("xxxxy") != std::string::npos);
    CHECK(Milliseconds(MathmlToTex, "<math>" + Repeat("<mo>(</mo>", 5000) + "<mfrac><mn>1</mn><mn>2</mn></mfrac>" +
                                        Repeat("<mo>)</mo>", 5000) + "</math>", result) < kMostMs);
    CHECK(result.find("((12))") != std::string::npos);
    for (const char* wrapper : {"semantics", "mstyle displaystyle=\"true\"", "mfenced", "mtable><mtr><mtd", "msqrt"}) {
        const std::string open = "<" + std::string(wrapper) + ">";
        std::string close = "</" + std::string(wrapper).substr(0, std::string_view(wrapper).find(' ')) + ">";
        if (open == "<mtable><mtr><mtd>") close = "</mtd></mtr></mtable>";
        CHECK(Milliseconds(MathmlToTex, "<math>" + Repeat(open, 160) + "<mi>x</mi>" + Repeat(close, 160) + "</math>",
         result) < kMostMs);
    }

    // A megabyte of text, and more TeX than a formula has.
    const std::string megabyte(1 << 20, 'x');
    CHECK(Milliseconds(OmmlToTex, Math("<m:r><m:t>" + megabyte + "</m:t></m:r>"), result) < kMostMs);
    CHECK(result.empty());
    CHECK(Milliseconds(MathmlToTex, "<math><mtext>" + megabyte + "</mtext></math>", result) < kMostMs);
    CHECK(result.empty());
    CHECK(OmmlToTex(Math("<m:r><m:t>" + std::string(70000, 'x') + "</m:t></m:r>")).empty());
    CHECK_EQ(OmmlToTex(Math("<m:r><m:t>" + std::string(60000, 'x') + "</m:t></m:r>")).size(), size_t{60000});

    // Many small pieces, a chain of operators, a wide matrix, words with a hyphen, runs of bars.
    const std::string sum = "<m:nary><m:naryPr><m:chr m:val=\"\xE2\x88\x91\"/></m:naryPr><m:sub><m:r><m:t>i</m:t></m:r>"
     "</m:sub><m:sup/><m:e>";
    CHECK(Milliseconds(OmmlToTex, Math(Repeat(sum, 120) + Repeat("</m:e></m:nary>", 120)), result) < kMostMs);
    CHECK(Milliseconds(OmmlToTex, Math(Repeat(sum + "</m:e></m:nary>", 3000)), result) < kMostMs);
    CHECK_EQ(result.compare(0, 14, "\\sum\\limits_i{"), 0);
    CHECK(Milliseconds(OmmlToTex, Math("<m:m><m:mr>" + Repeat("<m:e/>", 30000) + "</m:mr></m:m>"), result) < kMostMs);
    CHECK(Milliseconds(OmmlToTex, Math("<m:r><m:rPr><m:sty m:val=\"p\"/></m:rPr><m:t>" + Repeat("ab-", 20000) +
     "</m:t></m:r>"), result) < kMostMs);
    CHECK(Milliseconds(OmmlToTex, Math("<m:r><m:t>" + Repeat("|", 20000) + "</m:t></m:r>"), result) < kMostMs);
    CHECK(Milliseconds(MathmlToTex, "<math>" + Repeat("<mi>x</mi><mo>|</mo>", 20000) + "</math>", result) < kMostMs);
    CHECK(Milliseconds(OmmlToTex, Math(Repeat("<m:x/>", 50000)), result) < kMostMs);

    // Bytes that are no UTF-8, characters that are no text.
    CHECK_EQ(OmmlToTex(Math("<m:r><m:t>a\xFF" "b&#x1;</m:t></m:r>")).compare(0, 5, "a\xEF\xBF\xBD" "b"), 0);
    CHECK_EQ(MathmlToTex("<math><mo></mo><mi></mi><msup/><mfrac/><mover/><mtable/><mmultiscripts/></math>"),
     std::string("\\frac{}{}\\begin{matrix}\\end{matrix}"));
}

// What the engine paints of a formula, each glyph and shape of it, is an outline for the views.
RGUI_TEST("doc.formula.outlines") {
    using namespace TinyPdf::Internal;
    struct Counter final : MathPainter {
        size_t glyphs = 0, rules = 0;
        void Glyph(int, unsigned, const MathGlyphLook&, double, double, double) override { glyphs++; }
        void Rule(double, double, double, double) override { rules++; }
        void Shape(std::string_view, double, double, double, bool) override { glyphs++; }
        void Text(std::string_view, double, double, double) override { glyphs = 1 << 20; }
    };
    rgui::text::FontIndex index;
    rgui::doc::FontLibrary fonts(index);
    rgui::doc::FormulaCache cache(fonts);
    std::vector<std::string> formulas(std::begin(kFormulas), std::end(kFormulas));
    formulas.push_back("\\left(\\left[\\left\\{\\left|\\frac{\\frac ab}{\\frac cd}\\right|\\right\\}\\right]\\right)\\sqrt[3]{\\frac ab}");
    formulas.push_back("\\overbrace{abc}\\underbrace{abc}\\widehat{abc}\\overrightarrow{abc}\\boxed{x}\\cancel{y}\\mathbf{x}\\mathbb{R}\\mathcal{A}");
    for (const std::string& tex : formulas) {
        // Letters the formula fonts lack come from a font of the system.
        if (std::any_of(tex.begin(), tex.end(), [](char c) { return static_cast<unsigned char>(c) >= 0x80; })) continue;
        const auto formula = cache.Get(tex, 12, true, false);
        const MathFormula laid = MathFormula::Layout(tex, 12, true, nullptr, 0.0, false, 0.0);
        Counter counter;
        if (laid.Empty() || laid.SourceFallback() || !laid.Paint(counter)) continue;
        CHECK(formula != nullptr);
        if (!formula) continue;
        CHECK_EQ(tex + std::to_string(formula->glyphs.size()), tex + std::to_string(counter.glyphs));
        CHECK_EQ(formula->rules.size(), counter.rules);
        for (const rgui::doc::FormulaGlyph& glyph : formula->glyphs) {
            rgui::gfx::Path path;
            if (glyph.glyph == ' ') continue;
            if (!glyph.source->GlyphPath(glyph.glyph, path) || path.Verbs().size() < 3) rgui::test::Fail(__FILE__, __LINE__, "no outline in " + tex);
        }
    }
}

// Formulas of a document come one after another, so one takes microseconds.
RGUI_TEST("doc.formula.speed") {
    std::vector<std::string> formulas;
    size_t bytes = 0;
    while (formulas.size() < 1000) {
        for (const char* tex : kFormulas) {
            if (formulas.size() == 1000) break;
            formulas.push_back(Omml(tex, true));
            bytes += formulas.back().size();
        }
    }
    double best = 1e9;
    size_t written = 0;
    for (int round = 0; round < 5; round++) {
        const auto start = std::chrono::steady_clock::now();
        for (const std::string& omml : formulas) written += OmmlToTex(omml).size();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        best = ms < best ? ms : best;
    }
    std::printf("doc.formula.speed: 1000 formulas, %zu bytes of Office Math in %.2f ms\n", bytes, best);
    CHECK(written > 0);
    CHECK(best < 100);   // about 2 ms in a release build; sanitizers take their share
}

} // namespace
