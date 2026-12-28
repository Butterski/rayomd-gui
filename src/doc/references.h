// SPDX-License-Identifier: Apache-2.0
// What the references of a Markdown document show ("@fig:rig" as "fig. 1"), told by the names of its last DOCX
// build: for a page that is edited, which has to know what a paragraph will show before the next build.
#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace TinyPdf::Internal {
struct DocxSource;
struct InlinePiece;
class ReferenceTrace;
}

namespace rgui::doc {

class ReferenceWriter {
public:
    // Those of a build; nullptr when the document names nothing.
    static std::shared_ptr<const ReferenceWriter> Of(const TinyPdf::Internal::DocxSource& source);

    // Inline Markdown with its references written out, as the engine reads it: "see [fig. 1](#fig:rig)". Of a heading what
    // it shows, in whose text the engine looks for them: "see fig. 1". `pieces`: from where in `text`, in order.
    std::string Write(std::string_view text, bool heading, std::vector<TinyPdf::Internal::InlinePiece>* pieces = nullptr) const;
    // What `markdown`, a heading's or another paragraph's, shows, and from where in it (the engine's TraceInlineRuns, which reads `notes`).
    std::string Trace(std::string_view markdown, bool heading, const std::unordered_map<std::string, int>& notes,
                      std::vector<TinyPdf::Internal::InlinePiece>& pieces) const;

    explicit ReferenceWriter(std::shared_ptr<const TinyPdf::Internal::ReferenceTrace> trace) : trace_(std::move(trace)) {}

private:
    std::shared_ptr<const TinyPdf::Internal::ReferenceTrace> trace_;
};

} // namespace rgui::doc
