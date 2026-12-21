// SPDX-License-Identifier: Apache-2.0
#include "doc/markdown.h"

namespace rgui::doc {

std::string InlineMarkdown(const std::vector<InlineSpan>&, InlinePlace, bool) { return {}; }
std::string InlineText(std::string_view) { return {}; }
MarkdownDocument ToMarkdown(const Flow&) { return {}; }

} // namespace rgui::doc
