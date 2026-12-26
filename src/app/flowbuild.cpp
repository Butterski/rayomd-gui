// SPDX-License-Identifier: Apache-2.0
#include "app/flowbuild.h"

#include "core/docx.h"
#include "core/epub.h"
#include "doc/package.h"
#include "doc/references.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace rgui {
namespace {

// The parts as the doc module takes them: a picture the process keeps stays shared, the rest moves.
doc::Package PackageOf(std::vector<TinyPdf::Internal::PackageEntry>& entries) {
    doc::Package package;
    for (TinyPdf::Internal::PackageEntry& entry : entries) {
        package.Add(entry.name, entry.held ? entry.held : std::make_shared<const std::string>(std::move(entry.data)));
    }
    return package;
}

std::vector<doc::Source> SourcesOf(const std::vector<TinyPdf::Internal::DocxBlock>& blocks) {
    std::vector<doc::Source> sources;
    sources.reserve(blocks.size());
    for (const TinyPdf::Internal::DocxBlock& block : blocks) sources.push_back({0, block.source, block.sourceEnd, block.begin, block.end});
    return sources;
}

// An EPUB's: lines become bytes of `text`, entries sheets.
std::vector<doc::Source> SourcesOf(const std::vector<TinyPdf::Internal::EpubBlock>& blocks,
                                   const std::vector<TinyPdf::Internal::PackageEntry>& entries, std::string_view text, const doc::Flow& flow) {
    std::vector<doc::Source> sources;
    sources.reserve(blocks.size());
    uint32_t line = 0, sheet = 0;
    size_t at = 0;
    const auto offsetOf = [&](uint32_t target) {
        for (; line < target && at < text.size(); line++) {
            const size_t end = text.find('\n', at);
            at = end == std::string_view::npos ? text.size() : end + 1;
        }
        return at;
    };
    for (const TinyPdf::Internal::EpubBlock& block : blocks) {
        const std::string& part = entries[block.entry].name;
        for (size_t tried = 0; tried < flow.sheetParts.size() && flow.sheetParts[sheet] != part; tried++) {
            sheet = static_cast<uint32_t>((sheet + 1) % flow.sheetParts.size());
        }
        if (sheet >= flow.sheetParts.size() || flow.sheetParts[sheet] != part || block.line < line) continue;
        const size_t begin = offsetOf(block.line);
        sources.push_back({sheet, begin, offsetOf(block.line + block.lines), block.begin, block.end});
    }
    return sources;
}

} // namespace

// A format's reader and layouter, whose chunks and layouts the next build shares, and the engine's session of
// a DOCX's builds, which gives it the blocks an edit left as they were.
struct FlowBuilder::Document {
    explicit Document(doc::FontLibrary& fonts) : layouter(fonts) {}
    TinyPdf::Internal::DocxSession session;
    doc::DocxReader docx;
    doc::EpubReader epub;
    doc::Layouter layouter;
    std::shared_ptr<const doc::Flow> flow;
    std::vector<doc::Source> sources;   // of an EPUB
};

FlowBuilder::FlowBuilder(doc::FontLibrary& fonts) : fonts_(fonts) {}
FlowBuilder::~FlowBuilder() = default;

FlowBuilder::Result FlowBuilder::Build(const std::string& text, const TinyPdf::PdfOptions& options, ExportFormat format, float sheetWidth,
                                       doc::Ghost ghost) {
    Result result;
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    std::shared_ptr<const doc::Flow> flow;
    std::shared_ptr<const doc::ReferenceWriter> references;
    std::unique_ptr<Document>& document = format == ExportFormat::Docx ? docx_ : epub_;
    if (!document) document.reset(new Document(fonts_));
    if (format == ExportFormat::Docx) {
        TinyPdf::Internal::DocxSource source;
        result.build = TinyPdf::Internal::BuildDocxEntriesWithSource(text, options, entries, source, &document->session);
        if (!result.build.Ok()) return result;
        references = doc::ReferenceWriter::Of(source);
        doc::Package package = PackageOf(entries);
        flow = document->docx.Read(package, SourcesOf(source.body), SourcesOf(source.notes), &result.error, options.cancel);
    } else {
        std::vector<TinyPdf::Internal::EpubBlock> blocks;
        result.build = TinyPdf::Internal::BuildEpubEntriesWithSource(text, options, entries, blocks);
        if (!result.build.Ok()) return result;
        doc::Package package = PackageOf(entries);
        flow = document->epub.Read(package, false, &result.error, options.cancel);
        document->sources = flow ? SourcesOf(blocks, entries, text, *flow) : std::vector<doc::Source>();
    }
    if (flow) {
        document->flow = flow;
        doc::LayoutParams params;
        params.sheetWidth = sheetWidth;
        result.layout = document->layouter.LayOut(flow, params, options.cancel);
    }
    if (result.layout && format == ExportFormat::Docx) result.map = std::make_shared<const doc::PageMap>(result.layout, ghost, std::move(references));
    if (result.layout) {
        std::vector<doc::Source> sources = format == ExportFormat::Docx ? flow->sources : document->sources;
        if (ghost.at != doc::kNoSource) {
            const auto without = [&](size_t& at) { at = at <= ghost.at ? at : std::max(ghost.at, at - ghost.bytes); };
            for (doc::Source& source : sources) {
                without(source.source);
                without(source.sourceEnd);
            }
        }
        result.sourceMap = SourceMapOf(*result.layout, sources);
    } else if (options.cancel && options.cancel->load(std::memory_order_relaxed)) result.build.error = TinyPdf::BuildError::Cancelled;
    return result;
}

FlowBuilder::Result FlowBuilder::LayOut(float sheetWidth, const std::atomic<bool>* cancel) {
    Result result;
    if (!epub_ || !epub_->flow) return result;
    doc::LayoutParams params;
    params.sheetWidth = sheetWidth;
    result.layout = epub_->layouter.LayOut(epub_->flow, params, cancel);
    if (result.layout) result.sourceMap = SourceMapOf(*result.layout, epub_->sources);
    else result.build.error = TinyPdf::BuildError::Cancelled;
    return result;
}

SourceMap SourceMapOf(const doc::Layout& layout, const std::vector<doc::Source>& sources) {
    std::vector<SourceSpan> spans;
    spans.reserve(sources.size());
    size_t at = 0, last = sources.size();
    for (size_t p = 0; p < layout.pages.size() && at < sources.size(); p++) {
        const doc::Page& page = layout.pages[p];
        const uint32_t sheet = layout.flow->paged ? 0 : page.section;
        const double height = page.height > 0 ? page.height : 842;
        for (uint32_t i = page.placedBegin; i < page.footBegin && at < sources.size(); i++) {
            const doc::Placed& placed = layout.placed[i];
            const doc::ChunkLayout& part = *layout.parts[placed.part];
            const doc::Item& item = part.items[placed.item];
            if (placed.repeated || placed.part >= layout.chunks || item.lineBegin == item.lineEnd) continue;
            const doc::Chunk& chunk = *part.chunk;
            const size_t markup = layout.flow->chunkMarkup[placed.part] + chunk.paragraphs[part.lines[item.lineBegin].paragraph].markup;
            while (at < sources.size() && (sources[at].sheet < sheet || (sources[at].sheet == sheet && sources[at].end <= markup))) at++;
            if (at == sources.size() || sources[at].sheet != sheet || sources[at].begin > markup) continue;   // made by the engine
            float top = placed.y + placed.top, bottom = placed.y + placed.bottom;
            if (item.kind == doc::Item::Kind::Paragraph && placed.lineBegin < placed.lineEnd) {
                const doc::Line& end = part.lines[placed.lineEnd - 1];
                top = placed.y + part.lines[placed.lineBegin].y;
                bottom = placed.y + end.y + end.height;
            }
            const double from = static_cast<double>(p) + std::clamp(top / height, 0.0, 1.0);
            const double to = static_cast<double>(p) + std::clamp(bottom / height, 0.0, 1.0);
            if (last != at) spans.push_back({sources[at].source, sources[at].sourceEnd, from, to});
            else spans.back().stop = std::max(spans.back().stop, to);
            last = at;
        }
    }
    return SourceMap::FromSpans(std::move(spans), static_cast<double>(layout.pages.size()));
}

} // namespace rgui
