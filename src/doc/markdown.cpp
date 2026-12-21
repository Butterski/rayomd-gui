// SPDX-License-Identifier: Apache-2.0
#include "doc/markdown.h"

#include "core/inline_markdown.h"

namespace rgui::doc {

std::string InlineMarkdown(const std::vector<InlineSpan>& spans, InlinePlace, bool) {
    std::string out;
    for (const InlineSpan& s : spans) {
        if (s.raw) { out += s.text; continue; }
        std::string open, close;
        if (!s.link.empty()) { open += "["; close = "](" + s.link + ")"; }
        if (s.bold) { open += "**"; close = "**" + close; }
        if (s.italic) { open += "*"; close = "*" + close; }
        if (s.strike) { open += "~~"; close = "~~" + close; }
        if (s.underline) { open += "<u>"; close = "</u>" + close; }
        if (s.code) { open += "`"; close = "`" + close; }
        out += open + s.text + close;
    }
    return out;
}
std::string InlineText(std::string_view markdown) {
    TinyPdf::Internal::InlineRuns runs;
    TinyPdf::Internal::KeepSymbolsScope keep(true);
    TinyPdf::Internal::ParseInlineRuns(markdown, runs);
    std::string out;
    for (const auto& run : runs.runs) {
        if (run.math != TinyPdf::Internal::InlineMath::None && run.math != TinyPdf::Internal::InlineMath::Sup && run.math != TinyPdf::Internal::InlineMath::Sub) out += "\xEF\xBF\xBC";
        else out += runs.Text(run);
    }
    return out;
}
MarkdownDocument ToMarkdown(const Flow&, std::string_view) { return {}; }

} // namespace rgui::doc
