// SPDX-License-Identifier: Apache-2.0
// What the build worker does for a preview of an EPUB or a DOCX: the engine makes the format's own parts
// of the document, uncompressed and with where they come from in the Markdown, the doc module reads
// them as any reader of the file would, and lays them out: pages for a DOCX, one sheet a chapter for an
// EPUB. Each step takes from its last run what an edit left alone. One thread.
#pragma once

#include "app/sourcemap.h"
#include "doc/docx_reader.h"
#include "doc/epub_reader.h"
#include "doc/fonts.h"
#include "doc/layout.h"
#include "doc/pagemap.h"
#include "rayomd/tiny_pdf.h"

#include <atomic>
#include <memory>
#include <string>

namespace rgui {

// What a preview shows and an export writes.
enum class ExportFormat : uint8_t { Pdf, Epub, Docx };

class FlowBuilder {
public:
    // `fonts` outlives everything it makes.
    explicit FlowBuilder(doc::FontLibrary& fonts);
    ~FlowBuilder();
    FlowBuilder(const FlowBuilder&) = delete;
    FlowBuilder& operator=(const FlowBuilder&) = delete;

    struct Result {
        TinyPdf::BuildResult build;
        // Nullptr when the build failed or was cancelled, or, with `error`, its parts could not be read.
        std::shared_ptr<const doc::Layout> layout;
        // A DOCX's places in the Markdown.
        std::shared_ptr<const doc::PageMap> map;
        std::string error;
        SourceMap sourceMap;
    };
    // `text` as an EPUB or a DOCX, an EPUB's sheets `sheetWidth` points wide; `ghost`: what `text` has that
    // the document has not. Stops when options.cancel is set.
    Result Build(const std::string& text, const TinyPdf::PdfOptions& options, ExportFormat format, float sheetWidth, doc::Ghost ghost = {});
    // The last EPUB laid out in another width; without one a Result without a layout.
    Result LayOut(float sheetWidth, const std::atomic<bool>* cancel);

private:
    struct Document;

    doc::FontLibrary& fonts_;
    std::unique_ptr<Document> docx_;
    std::unique_ptr<Document> epub_;
};

// Where the blocks of the Markdown, in the order of their markup, are on the pages.
SourceMap SourceMapOf(const doc::Layout& layout, const std::vector<doc::Source>& sources);

} // namespace rgui
