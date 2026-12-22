// SPDX-License-Identifier: Apache-2.0
// The open document: its Markdown (LF line ends only), where it lives, and how it is saved.
#pragma once

#include "app/convertfile.h"
#include "common/file_io.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>

namespace rgui {

struct DocumentStats {
    size_t lines = 1;  // 1 + the number of '\n'
    size_t words = 0;  // runs of bytes other than space, tab, '\n' and '\r'
};

class Document {
public:
    static constexpr size_t kMaxTextBytes = 128u * 1024u * 1024u;
    static constexpr const char* kUntitledName = "untitled.md";

    std::string text;         // UTF-8, '\n' line ends only
    std::string filePath;     // UTF-8; empty for a new document, one recovered from a PDF or a converted one
    std::string displayName = kUntitledName;  // the file name the title shows
    bool modified = false;    // edited since it was opened or saved
    bool crlf = false;        // the file had CRLF line ends; Save writes them back
    // The file's stamp (RayoMd::File::StampOf: size, times, identity) when it was opened (taken
    // before the read, so a write during it shows as a change) or saved (after the rename); all
    // zero without a file. The build worker compares it with the file on disk (WatchDocument).
    RayoMd::File::Stamp stamp;
    // Until it is saved, of a document from a PDF, EPUB or DOCX: that file's path.
    std::string origin;
    // Until it is saved, the pictures of one from an EPUB or DOCX (nullptr without any).
    std::shared_ptr<const MediaFolder> media;

    // An empty, unnamed document.
    void New();

    // Opens `path` (UTF-8). A `.pdf` (any case) is a reversible RayoMD PDF: its embedded source
    // becomes the text, with no file path (saving asks for one) and the name `<pdf base>.md`.
    // An `.epub` or `.docx` is converted to Markdown (ConvertFile), again without a file path, its
    // pictures in a new folder of `mediaCache` (empty: left out).
    // Any other file is UTF-8 text, at most kMaxTextBytes; CRLF line ends are read as LF and
    // remembered. Only regular files are read (ReadRegularFile: a FIFO or device is refused at
    // once). Either way `status` is what to tell the user (empty after a plain open); on
    // failure the document is kept as it was and false is returned.
    bool Open(const std::string& path, std::string& status, const std::filesystem::path& mediaCache = {});

    // Writes the text to `path` (UTF-8), with CRLF line ends when `crlf`, through a temporary
    // file renamed over it (WriteFileAtomically, WriteMode::Document: flushed, permissions kept,
    // written through a symlink). On success the document lives at `path`, is unmodified and has
    // the stamp of the file written; `status` is `Saved <name>`, else `Cannot save <name>` and the
    // document is unchanged.
    bool Save(const std::string& path, std::string& status);

    // What relative paths in the text start from, as a file's path: filePath, or a name in the folder of
    // the converted document's pictures; empty for neither.
    std::string SourcePath() const;

    DocumentStats Stats() const { return ComputeStats(text); }
    static DocumentStats ComputeStats(const std::string& text);
};

} // namespace rgui
