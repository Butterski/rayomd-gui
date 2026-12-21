// SPDX-License-Identifier: Apache-2.0
// Office Math and MathML as TeX: the first byte's lowest bit picks the reader (0 Office Math, 1
// MathML), the rest is the markup. What comes out goes through the engine's math parser, as a preview
// passes it on, and through its Office Math writer and back.
#include "harness.h"

#include "common/text_utils.h"
#include "core/math_parser.h"
#include "core/omml.h"
#include "doc/formula.h"

#include <string>
#include <string_view>

namespace rgui::fuzz {
namespace {

constexpr size_t kMostTex = 64 * 1024;

// `typed`: the author's TeX, which MathML can carry, with the line feeds they typed.
void CheckTex(const std::string& tex, bool typed = false) {
    if (tex.size() > kMostTex) Fail("a formula's TeX is over its limit");
    for (size_t at = 0; at < tex.size();) {
        const unsigned char lead = static_cast<unsigned char>(tex[at]);
        if (lead < 0x80) {
            if (!typed && (lead < 0x20 || lead == 0x7F)) Fail("a formula's TeX has a control character");
            at++;
            continue;
        }
        uint32_t cp = 0;
        size_t length = 0;
        if (!RayoMd::Text::DecodeUtf8(tex, at, cp, length)) Fail("a formula's TeX is not UTF-8");
        at += length;
    }
}

} // namespace

int FuzzFormula(const uint8_t* data, size_t size) {
    if (size == 0) return 0;
    const std::string_view markup(reinterpret_cast<const char*>(data) + 1, size - 1);
    const bool mathml = (data[0] & 1) != 0;
    const std::string tex = mathml ? doc::MathmlToTex(markup) : doc::OmmlToTex(markup);
    CheckTex(tex, mathml && markup.find("annotation") != std::string_view::npos);

    namespace Engine = TinyPdf::Internal;
    Engine::MathParseResult parsed;
    for (const bool display : {false, true}) {
        Engine::ParseMath(tex, display, true, parsed);
        if (parsed.nodes.size() > static_cast<size_t>(Engine::kMathMaxNodes) + 1) Fail("the math parser is over its limit");
        std::string omml;
        if (Engine::AppendOmml(omml, tex, display, parsed)) CheckTex(doc::OmmlToTex(omml));
    }
    return 0;
}

} // namespace rgui::fuzz
