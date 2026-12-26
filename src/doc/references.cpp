// SPDX-License-Identifier: Apache-2.0
#include "doc/references.h"

#include "core/docx.h"
#include "core/inline_trace.h"
// Engines before it do not tell the names of a build.
#if __has_include("core/reference_trace.h")
#include "core/reference_trace.h"
#define RGUI_REFERENCES 1
#else
#define RGUI_REFERENCES 0
#endif

namespace rgui::doc {

#if RGUI_REFERENCES
std::shared_ptr<const ReferenceWriter> ReferenceWriter::Of(const TinyPdf::Internal::DocxSource& source) {
    return source.references ? std::make_shared<const ReferenceWriter>(source.references) : nullptr;
}

std::string ReferenceWriter::Write(std::string_view text, bool heading, std::vector<TinyPdf::Internal::InlinePiece>* pieces) const {
    return trace_->Write(text, pieces, heading);
}

std::string ReferenceWriter::Trace(std::string_view markdown, bool heading, std::vector<TinyPdf::Internal::InlinePiece>& pieces) const {
    TinyPdf::Internal::InlineRuns runs;
    std::vector<TinyPdf::Internal::InlinePiece> shown, written;
    pieces.clear();
    if (heading) {
        TinyPdf::Internal::TraceInlineRuns(markdown, runs, shown);
        std::string text = trace_->Write(runs.text, &written, true);
        TinyPdf::Internal::ComposePieces(written, 0, shown, pieces);
        return text;
    }
    TinyPdf::Internal::TraceInlineRuns(trace_->Write(markdown, &written), runs, shown);
    TinyPdf::Internal::ComposePieces(shown, 0, written, pieces);
    return std::move(runs.text);
}
#else
std::shared_ptr<const ReferenceWriter> ReferenceWriter::Of(const TinyPdf::Internal::DocxSource&) { return nullptr; }

std::string ReferenceWriter::Write(std::string_view text, bool, std::vector<TinyPdf::Internal::InlinePiece>*) const { return std::string(text); }
std::string ReferenceWriter::Trace(std::string_view, bool, std::vector<TinyPdf::Internal::InlinePiece>&) const { return {}; }
#endif

} // namespace rgui::doc
