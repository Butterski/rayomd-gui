// SPDX-License-Identifier: Apache-2.0
#include "doc/references.h"

#include "core/docx.h"
#include "core/inline_markdown.h"
#include "core/inline_trace.h"
#include "core/reference_trace.h"

namespace rgui::doc {

std::shared_ptr<const ReferenceWriter> ReferenceWriter::Of(const TinyPdf::Internal::DocxSource& source) {
    return source.references ? std::make_shared<const ReferenceWriter>(source.references) : nullptr;
}

std::string ReferenceWriter::Write(std::string_view text, bool heading, std::vector<TinyPdf::Internal::InlinePiece>* pieces) const {
    // Emoji stay what they are, as on the page: "[x]" for one would make a link with what stands in parentheses behind it.
    const TinyPdf::Internal::KeepSymbolsScope symbols(true);
    return trace_->Write(text, pieces, heading);
}

std::string ReferenceWriter::Trace(std::string_view markdown, bool heading, const std::unordered_map<std::string, int>& notes,
                                   std::vector<TinyPdf::Internal::InlinePiece>& pieces) const {
    const TinyPdf::Internal::KeepSymbolsScope symbols(true);
    TinyPdf::Internal::InlineRuns runs;
    std::vector<TinyPdf::Internal::InlinePiece> shown, written;
    pieces.clear();
    if (heading) {
        TinyPdf::Internal::TraceInlineRuns(markdown, runs, shown, &notes);
        // A formula is there with its dollar signs, behind which a reference may begin.
        size_t gone = 0;
        for (TinyPdf::Internal::InlinePiece& piece : shown) {
            piece.at -= static_cast<uint32_t>(gone);
            if (piece.copied || markdown[piece.from] != '$' || piece.length == 0) continue;
            runs.text.replace(piece.at, piece.length, "$");
            gone += piece.length - 1;
            piece.length = 1;
        }
        std::string text = trace_->Write(runs.text, &written, true);
        TinyPdf::Internal::ComposePieces(written, 0, shown, pieces);
        return text;
    }
    TinyPdf::Internal::TraceInlineRuns(trace_->Write(markdown, &written), runs, shown, &notes);
    TinyPdf::Internal::ComposePieces(shown, 0, written, pieces);
    return std::move(runs.text);
}

} // namespace rgui::doc
