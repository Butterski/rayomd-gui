// SPDX-License-Identifier: Apache-2.0
// A DOCX as a Flow: its body, headers, footers and notes as blocks in the styles its styles.xml gives,
// with its sections' pages. For the DOCX of a preview build, from the engine's parts, whose text says
// where it comes from in the Markdown (rayomd's BuildDocxEntriesWithSource), and for a file.
#pragma once

#include "doc/flow.h"
#include "doc/package.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace rgui::doc {

// Keeps what a document's last read left, to share its chunks with the next one's where the body's
// markup is the same. One thread at a time.
struct DocxState;

class DocxReader {
public:
    DocxReader();
    ~DocxReader();
    DocxReader(const DocxReader&) = delete;
    DocxReader& operator=(const DocxReader&) = delete;

    // The chunks the body's markup is cut into are at least this long, but at its end.
    static constexpr size_t kChunkMarkup = 16 * 1024;

    // Reads `package`. `sources` are the Markdown's blocks (their begin and end in word/document.xml),
    // `notes` the footnotes' definitions (in word/endnotes.xml or word/footnotes.xml); empty for a file.
    // Nullptr, with `error`, when it is no DOCX this reads (no document part, one that is not well
    // formed) or `cancel` was set.
    std::shared_ptr<const Flow> Read(Package& package, std::vector<Source> sources, const std::vector<Source>& notes,
                                     std::string* error, const std::atomic<bool>* cancel = nullptr);

private:
    std::unique_ptr<DocxState> impl_;
};

} // namespace rgui::doc
