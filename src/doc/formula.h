// SPDX-License-Identifier: Apache-2.0
// Formulas of EPUB and DOCX files as TeX: Office Math (m:oMath) and MathML, in the TeX subset the
// engine typesets (external/rayomd/docs/development/native_math.md).
#pragma once

#include <string>
#include <string_view>

namespace rgui::doc {

// The TeX of the `omml` markup of one m:oMath or m:oMathPara element (its start tag to its end tag).
// What it does not know is left out, its content kept. Empty when the markup is not well formed or
// has no content.
std::string OmmlToTex(std::string_view omml);

// The TeX of one MathML <math> element: its TeX annotation (application/x-tex) when it has one, else
// its presentation markup.
std::string MathmlToTex(std::string_view mathml);

} // namespace rgui::doc
