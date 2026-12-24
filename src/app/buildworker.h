// SPDX-License-Identifier: Apache-2.0
// The build worker: one thread runs every TinyPdf::BuildPdf, for the live preview and for
// exports, TinyPdf::BuildEpub or BuildDocx for EPUB and DOCX exports, and the EPUB and DOCX
// previews (FlowBuilder). Requests come from the
// UI thread; results go back to it through Platform::PostToUi. Besides the build, the worker does
// the request's other O(n) and I/O work the UI thread must not: the text's word and line counts,
// and reading and parsing the PDF theme file, the document's names for the editor's `@` completion
// and, when asked, its headings for the `[[` one. It watches the notes, pictures and PDF files a preview
// shows (ShownFiles) and the open document's own file (WatchDocument), and says when one changed on disk; and it builds the book
// of a note and the notes it links to for an export with linked notes.
#pragma once

#include "app/document.h"
#include "app/flowbuild.h"
#include "app/pdfpictures.h"
#include "app/shownfiles.h"
#include "app/sourcemap.h"
#include "common/file_io.h"
#include "pdf/reader.h"
#include "rayomd/tiny_pdf.h"
#include "ui/markdownnames.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace rgui {

class Platform;

struct PreviewReady {
    int generation = 0;
    ExportFormat format = ExportFormat::Pdf;
    // The PDF parsed for the preview renderer; nullptr when the build or the parse failed, and for
    // another format.
    std::shared_ptr<const pdf::PdfFile> pdf;
    // An EPUB's or DOCX's layout; nullptr when it could not be made, and for a PDF.
    std::shared_ptr<const doc::Layout> layout;
    std::shared_ptr<const doc::PageMap> map;   // a DOCX's places in the Markdown
    // Only laid out in another width (RequestLayout): the text's stats, headings, names and errors are not set.
    bool layoutOnly = false;
    // Keys of its pages computed on the worker (BuildWorker::SetPrefetch), for
    // PreviewPages::SetDocument.
    std::vector<pdf::PdfPageKey> pageKeys;
    uint32_t pages = 0;
    std::string warnings;   // BuildWarnings
    // Cancelled: the build was abandoned (BuildWorker::CancelPreview); nothing else is set.
    TinyPdf::BuildError buildError = TinyPdf::BuildError::None;
    // Empty on success; else BuildErrorText of buildError, or why the PDF could not be read.
    std::string error;
    double ms = 0;  // build and parse
    DocumentStats stats;     // of the text built
    std::string themeFile;   // the request's theme file
    std::string themeError;  // why it could not be used (ExportSettings::themeError)
    SourceMap sourceMap;     // of the text built; empty when the build failed
    // The text's ATX headings (ui::markdown::DocumentHeadings) when the request asked for them.
    std::vector<std::string> headings;
    // The names it gives to figures, tables, equations, listings and sections (ui::markdown::DocumentNames), and
    // those it refers to without giving them or gives twice (a few: the engine's).
    std::vector<ui::markdown::DocumentName> names;
    TinyPdf::ReferenceFaults faults;
    // The text built, handed back so that the window copies the next one into its storage (a
    // long document's text is MBs the system would otherwise map afresh for every build).
    std::string text;
};

struct ExportFinished {
    bool ok = false;
    // `Exported <file> (<pages> pages, <ms> ms)` (an EPUB: chapters; a DOCX: no count, as Word
    // decides its pages) and BuildWarnings, or `Export failed: <why>`.
    std::string message;
    std::string path;  // the output path (UTF-8) as requested
    uint32_t pages = 0;  // an EPUB's: its chapters; a DOCX's: 0
    double ms = 0;  // build and write
    std::string themeFile;   // the request's theme file
    std::string themeError;  // why it could not be used (ExportSettings::themeError)
    // An export with linked notes (RequestExport's linkDepth): the notes the book adds to the
    // document, and those its bounds left out (ReadLinkedBook's leftOut).
    size_t linkedNotes = 0;
    size_t leftOut = 0;
};

// The open document's file changed on disk (BuildWorker::WatchDocument): told once per change.
struct DocumentChange {
    enum class Kind : uint8_t {
        Changed,     // a regular file with another stamp: rewritten, or replaced (a rename over it)
        Gone,        // nothing there (deleted, or renamed away)
        NotRegular,  // a directory, FIFO, device or socket there now
    };
    uint64_t generation = 0;  // the WatchDocument call's
    Kind kind = Kind::Changed;
};

// What a build error means, as the status line says it after `Export failed: `.
const char* BuildErrorText(TinyPdf::BuildError error);
// `<n> ms`, with one decimal below 10 ms.
std::string FormatMs(double ms);
// `1 page`, `3 pages`.
std::string Count(size_t n, const char* word);
// What of the document `result`'s file does not show as asked, for the status line: `; 1 image failed: offer.pdf is
// encrypted; 2 characters missing`; empty for a file that has it all. `pictureFault`: why an image failed, when it is
// known; `saved`: the document has a place its relative images are found from.
std::string BuildWarnings(const TinyPdf::BuildResult& result, std::string_view pictureFault, bool saved);

class BuildWorker {
public:
    using PreviewCallback = std::function<void(PreviewReady)>;
    using ExportCallback = std::function<void(ExportFinished)>;
    // How often the files a preview shows are checked while the window has the focus.
    static constexpr int kFileCheckMs = 2000;
    // How often the open document's file is checked, focused or not (an agent or another editor
    // rewrites it while the user reads the preview, often with the focus in that other window):
    // a change shows within a second. A check is one stat (RayoMd::File::StampOf; 4.4 µs in
    // app.buildworker.document_watch on a container's bind mount) and one wake of the worker.
    static constexpr int kDocumentCheckMs = 1000;
    // TinyPdf::BuildPdf's signature; tests substitute their own (which should honour
    // PdfOptions::cancel as the engine does).
    using BuildFunction =
        std::function<TinyPdf::BuildResult(const std::string&, const TinyPdf::PdfOptions&, std::string&)>;

    // Starts the thread. The callbacks run on the UI thread, and never after the worker is
    // destroyed. `platform` must outlive the worker.
    // `fonts`, outliving it, are those of EPUB and DOCX previews.
    BuildWorker(Platform& platform, doc::FontLibrary& fonts, PreviewCallback onPreview, ExportCallback onExport,
                BuildFunction build = nullptr);
    // Drops the pending requests, cancels the build it runs (preview or export: through
    // PdfOptions::cancel, so a slow build, a URL image fetch among them, ends within the
    // engine's cancel granularity) and joins the thread.
    ~BuildWorker();
    BuildWorker(const BuildWorker&) = delete;
    BuildWorker& operator=(const BuildWorker&) = delete;

    // A preview of `utf8`; replaces a preview still pending, so only the newest is built. With
    // a `themeFile` (UTF-8), the worker reads and parses it into options.theme before the
    // build, again only when the file's size or modification time changed since it last did;
    // its error comes back in PreviewReady::themeError. Without one, options.theme is used as
    // given. With `headings`, PreviewReady::headings lists the text's headings. `format` is the
    // preview's; an EPUB's sheets are `sheetWidth` points wide. `ghost`: what `utf8` has that the document
    // has not, for a DOCX (PageEditor::GhostOf).
    void RequestPreview(std::string utf8, std::string sourcePath, TinyPdf::PdfOptions options, int generation,
                        std::string themeFile = {}, bool headings = false, ExportFormat format = ExportFormat::Pdf,
                        float sheetWidth = 0, doc::Ghost ghost = {});
    // The last EPUB preview laid out in another width, without a build; replaces a preview pending as
    // RequestPreview does.
    void RequestLayout(int generation, float sheetWidth);
    // An export to `outputPath` (UTF-8): written to a temporary file, then renamed over it
    // (WriteFileAtomically, WriteMode::Output).
    // Exports run in request order, each before any pending preview; a preview being built is
    // cancelled and built again after the exports. With `openAfter`, a finished export is
    // opened with Platform::OpenExternally before onExport runs. `themeFile` as for previews.
    // With `linkDepth` (1 to 6) and a `sourcePath`, the export is the book of the note and the
    // notes it links to, that many links deep (RayoMd::Book::ReadLinkedBook, then
    // TinyPdf::BuildBookPdf with the engine itself), the note's text `utf8`; the links are those
    // of the note as saved. With `format` Epub or Docx the export is an EPUB or a DOCX:
    // TinyPdf::BuildEpub or BuildDocx (BuildBookEpub, BuildBookDocx with linked notes), always the
    // engine's own, never the BuildFunction given.
    void RequestExport(std::string utf8, std::string sourcePath, TinyPdf::PdfOptions options,
                       std::string outputPath, bool openAfter, std::string themeFile = {}, int linkDepth = 0,
                       ExportFormat format = ExportFormat::Pdf);
    // Drops the pending preview and cancels the preview being built; the PreviewReady of each
    // comes with BuildError::Cancelled (unless the build finished first). Exports go on.
    void CancelPreview();

    // `onChanged` runs on the UI thread when a note, picture or PDF file the last preview shows changed on disk
    // (ShownFiles), once a change; set it before the first request.
    void SetOnFilesChanged(std::function<void()> onChanged);
    // Runs on the worker's thread as soon as a preview's PDF is parsed, before the rest of its
    // PreviewReady is made and handed over: the preview starts rendering the pages it wants
    // (PreviewPages::Prefetch). The page keys it returns go into PreviewReady::pageKeys. Set it
    // before the first request.
    using PrefetchFunction =
        std::function<std::vector<pdf::PdfPageKey>(const std::shared_ptr<const pdf::PdfFile>&, int generation)>;
    void SetPrefetch(PrefetchFunction prefetch);
    // The window's focus. Gaining it checks the files shown and the document's file at once;
    // while it lasts the files are checked every kFileCheckMs (a stat each), on the worker's
    // thread.
    void SetFocused(bool focused);
    // Checks the files shown now (on the worker's thread).
    void CheckFiles();

    // `onChanged` runs on the UI thread when the watched document's file changed on disk; set it
    // before the first WatchDocument.
    void SetOnDocumentChanged(std::function<void(DocumentChange)> onChanged);
    // Watches the file at `path` (UTF-8), whose stamp the document has now (Document::stamp): it is
    // stat'ed on focus-in and every kDocumentCheckMs, on the worker's thread, and each stamp that
    // differs from the last one seen is told once (DocumentChange, carrying `generation`). An
    // empty `path` stops the watch. Replaces the watch before it: a change it saw and not yet told
    // the UI thread carries the old generation.
    void WatchDocument(const std::string& path, const RayoMd::File::Stamp& stamp, uint64_t generation);

private:
    struct Job {
        std::string utf8;
        std::string sourcePath;
        TinyPdf::PdfOptions options;
        int generation = 0;
        std::string outputPath;
        bool openAfter = false;
        std::string themeFile;
        bool headings = false;
        int linkDepth = 0;
        ExportFormat format = ExportFormat::Pdf;
        float sheetWidth = 0;
        doc::Ghost ghost;
        bool layoutOnly = false;
    };
    // Shared with the tasks posted to the UI thread, which may run after the worker is gone.
    struct Callbacks {
        bool alive = true;  // UI thread only
        PreviewCallback onPreview;
        ExportCallback onExport;
        std::function<void()> onFilesChanged;
        std::function<void(DocumentChange)> onDocumentChanged;
    };
    // The open document's file (WatchDocument).
    struct WatchedDocument {
        RayoMd::File::Path path;   // native; empty: no watch
        RayoMd::File::Stamp stamp; // the last one seen
        uint64_t generation = 0;
    };
    // The theme file last read (worker thread only).
    struct ThemeCache {
        std::string file;
        bool known = false;
        uintmax_t size = 0;
        std::filesystem::file_time_type modified;
        TinyPdf::PdfTheme theme;
        std::string error;
    };

    void Run();
    void RunPreview(Job& job);
    // Its build into `ready`: a PDF parsed, or an EPUB or DOCX laid out.
    TinyPdf::BuildResult BuildPreviewPdf(Job& job, PreviewReady& ready, std::string& bytes);
    TinyPdf::BuildResult BuildPreviewFlow(Job& job, PreviewReady& ready);
    void RunExport(Job& job);
    // Why the image `source` (PdfOptions::failedImage) of `job` is not shown, when it is of a PDF file; else empty. `files`:
    // those its text shows. PreviewFault keeps the last preview's answer: it takes as long as the file is large.
    static std::string PictureFault(const std::string& source, const Job& job, const ShownFiles& files);
    std::string_view PreviewFault(const std::string& source, const Job& job);
    // Sets job.options.theme from job.themeFile (when it has one); the theme's error.
    std::string ApplyTheme(Job& job);
    // Stats the files shown; tells the UI thread when one changed.
    void CheckShownFiles();
    // Stats the open document's file; tells the UI thread when it changed.
    void CheckDocument();

    Platform& platform_;
    // The engine's own builds (no BuildFunction given): previews through a session, which lays out
    // only the top-level blocks an edit changed or moved and takes the rest from its last build,
    // the same bytes as TinyPdf::BuildPdf. Worker thread only. Exports call build_ (BuildPdf).
    // Declared before build_, which the constructor moves the function into.
    bool engineBuilds_ = false;
    BuildFunction build_;
    TinyPdf::BuildSession previewSession_;
    FlowBuilder flows_;           // worker thread only: EPUB and DOCX previews
    PrefetchFunction prefetch_;
    std::shared_ptr<Callbacks> callbacks_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<Job> preview_;  // guarded by mutex_
    std::deque<Job> exports_;     // guarded by mutex_
    bool stop_ = false;           // guarded by mutex_
    bool runningPreview_ = false; // guarded by mutex_: the job being built is a preview
    bool rerunPreview_ = false;   // guarded by mutex_: an export cancelled it; build it again
    // The cancel flag of the job being built (PdfOptions::cancel); reset when a job starts.
    std::atomic<bool> cancel_{false};
    bool focused_ = true;         // guarded by mutex_
    bool checkFiles_ = false;     // guarded by mutex_: CheckFiles asked
    bool checkDocument_ = false;  // guarded by mutex_: focus-in asked
    std::optional<WatchedDocument> nextDocument_;   // guarded by mutex_: WatchDocument's, not taken yet
    bool documentWatched_ = false;  // guarded by mutex_: the last WatchDocument had a path
    WatchedDocument document_;    // worker thread only
    // When the next periodic check is due (worker thread only).
    std::chrono::steady_clock::time_point filesDue_, documentDue_;
    ThemeCache themeCache_;
    ShownFiles files_;            // worker thread only: the last preview's
    // Worker thread only: PreviewFault's answer and what it depends on, and ShownFiles::Version when the file was looked for.
    struct FaultAsked {
        std::string source;
        RayoMd::File::Path file;
        RayoMd::File::Stamp stamp;
        ExportFormat format = ExportFormat::Pdf;
        TinyPdf::Internal::PdfPageRule rule = TinyPdf::Internal::PdfPageRule::Any;
        bool slides = false;
        bool saved = false;   // the document has a place: without one no file is missed
        bool operator!=(const FaultAsked& o) const {
            return source != o.source || file != o.file || stamp != o.stamp || format != o.format || rule != o.rule ||
                   slides != o.slides || saved != o.saved;
        }
    };
    FaultAsked faultAsked_;
    uint32_t faultVersion_ = 0;
    std::string fault_;
    // Worker thread only: the last preview's PDF (most often the one the window shows), whose
    // stream hashes (PdfFile::InheritHashes) and page tree (PdfFile::Parse) the next preview takes
    // over where unchanged.
    std::shared_ptr<const pdf::PdfFile> lastPreview_;
    // Worker thread only: where previews' source maps are built (PdfOptions::sourceMap), kept for
    // its storage.
    std::vector<TinyPdf::SourceBlock> sourceBlocks_;
    std::thread thread_;
};

} // namespace rgui
