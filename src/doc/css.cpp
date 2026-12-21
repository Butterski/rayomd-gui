// SPDX-License-Identifier: Apache-2.0
#include "doc/css.h"

namespace rgui::doc {

struct StyleSheet::Impl {};
StyleSheet::StyleSheet() = default;
void StyleSheet::Add(std::string_view) {}
CssStyle StyleSheet::Resolve(const CssElement&, const CssStyle& parent, std::string_view, float, float) const { return parent; }

} // namespace rgui::doc
