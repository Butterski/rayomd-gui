// SPDX-License-Identifier: Apache-2.0
// The document loader: one thread opens files for the UI thread (Document::Open: reading up to
// 128 MiB of text and its CRLF pass, or a reversible PDF's recovery, up to 256 MiB through
// PdfSource::Inspect) and counts the words and lines, so the window keeps drawing while a file
// opens; an EPUB or DOCX is converted to Markdown on it. It also copies the images and PDF files dropped on a
// saved document into the `images` folder beside it (CopyImageBeside), the pictures of a converted document
// when it is saved (CopyMedia), and lists the note names under a folder for `[[` completion
// (ListNoteNames).
// Results go back through Platform::PostToUi.
#pragma once

#include "app/document.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace rgui {

class Platform;

struct DocumentLoaded {
    uint64_t id = 0;       // the Load call's
    std::string path;      // as requested (UTF-8)
    bool ok = false;
    // On success the opened document (Document::Open's result); else unused.
    Document document;
    // Document::Open's status: what to tell the user (empty after a plain open).
    std::string status;
    DocumentStats stats;
};

struct ImageCopied {
    uint64_t id = 0;            // the CopyImage call's
    std::string path;           // the file, as requested (UTF-8)
    std::string documentPath;   // as requested (UTF-8)
    bool ok = false;
    // A PDF that holds its Markdown: nothing was copied, it opens as a document.
    bool holdsMarkdown = false;
    // On success the image's Markdown, `![name](images/name.png)`.
    std::string markdown;
    // `Copied <file> into images/` (`... as <name>` when renamed), or why it was not.
    std::string status;
};

struct MediaCopied {
    uint64_t id = 0;                              // the CopyMediaOf call's
    bool ok = false;
    std::vector<RenamedMedia> renamed;            // on success, the links to change
    std::string error;
};

struct NotesListed {
    std::string folder;               // as requested (UTF-8)
    std::vector<std::string> names;   // ListNoteNames of it
};

// The largest image CopyImageBeside copies: the engine shows no larger one.
constexpr size_t kMaxDroppedImageBytes = size_t(32) << 20;

// What dropping an image on a document without a place says.
inline constexpr const char kSaveFirst[] = "Save the document first: its images go into the images folder beside it";

// Copies the image at `source` into the `images` folder beside `document` (made when missing):
// read with ReadRegularFile (at most kMaxDroppedImageBytes), written with WriteMode::NewFile under
// its name made safe for a Markdown link (ASCII letters, digits, `.`, `-`, `_` and well-formed
// UTF-8 kept, any other byte `-`, the extension in lower case), as `name-2.png`, `name-3.png` and on
// when the name is taken; an existing file is never replaced. An image that is already in that
// folder under that name is linked as it is. Of a PDF file the pages are linked, `images/name.pdf#pages=1-`, when they
// are few (kMaxPagesLinked), else the first; `slides`: always the first, as a slide shows one page an image. One that
// holds its Markdown (PdfSource) is not copied, and one whose first page cannot be shown neither. Fills `copied` (not its
// id, path or documentPath). Without a `document` only a PDF that holds its Markdown is of use.
void CopyImageBeside(const std::filesystem::path& source, const std::filesystem::path& document, ImageCopied& copied,
                     bool slides = false);

class DocumentLoader {
public:
    using Callback = std::function<void(DocumentLoaded)>;
    using ImageCallback = std::function<void(ImageCopied)>;
    using NotesCallback = std::function<void(NotesListed)>;
    using MediaCallback = std::function<void(MediaCopied)>;
    // Copies waiting at most; more are refused.
    static constexpr size_t kMaxPendingCopies = 32;

    // Starts the thread. `onLoaded`, `onImage`, `onNotes` and `onMedia` run on the UI thread, never
    // after the loader is destroyed. `platform` must outlive the loader.
    DocumentLoader(Platform& platform, Callback onLoaded, ImageCallback onImage = nullptr,
                   NotesCallback onNotes = nullptr, MediaCallback onMedia = nullptr);
    // Drops a pending request and joins the thread (after the file it reads, if any).
    ~DocumentLoader();
    DocumentLoader(const DocumentLoader&) = delete;
    DocumentLoader& operator=(const DocumentLoader&) = delete;

    // Opens `path` (UTF-8) on the thread, the pictures of an EPUB or DOCX into a folder of `mediaCache`;
    // replaces a request not yet started. Returns the id its DocumentLoaded carries.
    uint64_t Load(std::string path, std::filesystem::path mediaCache = {});
    // Copies `source` beside `documentPath` (both UTF-8) on the thread, after the copies asked for
    // before it; the open waits for them. Returns the id its ImageCopied carries, or 0 when
    // kMaxPendingCopies are waiting already. `slides`: the document is a deck.
    uint64_t CopyImage(std::string source, std::string documentPath, bool slides = false);
    // Copies the pictures of a converted document beside `documentPath` (UTF-8), in turn with the images.
    // Returns the id its MediaCopied carries.
    uint64_t CopyMediaOf(std::shared_ptr<const MediaFolder> media, std::string documentPath);
    // Lists the note names under `folder` (UTF-8) on the thread, after the copies and the open
    // asked for; replaces a listing not yet started.
    void ListNotes(std::string folder);

private:
    struct Request {
        uint64_t id = 0;
        std::string path;
        std::string documentPath;   // a copy's
        bool slides = false;        // a copy's
        std::shared_ptr<const MediaFolder> media;   // copied whole, in place of `path`
        std::filesystem::path mediaCache;           // an open's
    };
    // Shared with the tasks posted to the UI thread, which may run after the loader is gone.
    struct Callbacks {
        bool alive = true;  // UI thread only
        Callback onLoaded;
        ImageCallback onImage;
        NotesCallback onNotes;
        MediaCallback onMedia;
    };

    void Run();

    Platform& platform_;
    std::shared_ptr<Callbacks> callbacks_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<Request> pending_;  // guarded by mutex_
    std::deque<Request> copies_;      // guarded by mutex_
    std::optional<std::string> notes_;   // guarded by mutex_: the folder to list
    bool stop_ = false;               // guarded by mutex_
    uint64_t nextId_ = 0;             // UI thread only
    std::thread thread_;
};

} // namespace rgui
