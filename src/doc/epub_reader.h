// SPDX-License-Identifier: Apache-2.0
// An EPUB as a Flow: a sheet a chapter in the spine's order, its XHTML as blocks in the styles its CSS
// gives. For the EPUB of a preview build, from the engine's parts, and for a file.
#pragma once

#include "doc/flow.h"
#include "doc/package.h"

#include <atomic>
#include <memory>
#include <string>

namespace rgui::doc {

// Keeps what a document's last read left, to share its chunks with the next one's where the markup of
// a chapter is the same at its start and end. One thread at a time.
class EpubReader {
public:
    EpubReader();
    ~EpubReader();
    EpubReader(const EpubReader&) = delete;
    EpubReader& operator=(const EpubReader&) = delete;

    // The chunks a chapter's markup is cut into are at least this long, but at the chapter's end.
    static constexpr size_t kChunkMarkup = 16 * 1024;

    // Reads `package`. Nullptr, with `error`, when it is no EPUB this reads (no container, package
    // document or spine) or `cancel` was set; a chapter that is not well formed ends where the error is.
    // `notes`: footnotes become the Flow's notes and references to them NoteMark objects, as the
    // Markdown of an opened file wants them; else they stay text at the end of their chapter, as a
    // reading system shows them.
    std::shared_ptr<const Flow> Read(Package& package, bool notes, std::string* error,
                                     const std::atomic<bool>* cancel = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace rgui::doc
