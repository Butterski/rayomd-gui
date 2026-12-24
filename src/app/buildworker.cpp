// SPDX-License-Identifier: Apache-2.0
#include "app/buildworker.h"

#include "app/exportsettings.h"
#include "app/platform.h"
#include "app/safefile.h"
#include "common/file_io.h"
#include "core/book.h"
#include "core/deck.h"
#include "core/image_source.h"
#include "pdf/reader.h"
#include "ui/markdownedit.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <system_error>
#include <utility>
#include <vector>

namespace rgui {
namespace {

namespace fs = std::filesystem;

double MsSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// `3 pages, `, an EPUB's `3 chapters, `; nothing for a DOCX, whose pages Word decides.
std::string Pages(uint32_t pages, ExportFormat format) {
    if (format == ExportFormat::Docx) return {};
    return Count(pages, format == ExportFormat::Epub ? "chapter" : "page") + ", ";
}

// What a failed export says after `Export failed: `: an EPUB's or a DOCX's source limit is the
// engine's 128 MiB of Markdown, not the embedded source's, and only they can pass 1 GiB.
const char* ExportErrorText(TinyPdf::BuildError error, ExportFormat format) {
    if (format != ExportFormat::Pdf && error == TinyPdf::BuildError::SourceTooLarge) {
        return "the document is larger than 128 MiB";
    }
    if (format == ExportFormat::Docx && error == TinyPdf::BuildError::OutputTooLarge) {
        return "the DOCX would pass 1 GiB";
    }
    return BuildErrorText(error);
}

// An export with linked notes (rare, kept off the hot path's code): the book of the note at
// `sourcePath` and the notes it links to, `depth` links deep, its first chapter the editor's
// `utf8`. Sets `finished`'s counts; `error` when the note cannot be read. The book is the
// format's: BuildBookPdf, BuildBookEpub or BuildBookDocx.
[[gnu::cold, gnu::noinline]] TinyPdf::BuildResult BuildLinkedBook(const std::string& utf8,
                                                                  const std::string& sourcePath,
                                                                  const TinyPdf::PdfOptions& options, int depth,
                                                                  ExportFormat format, ExportFinished& finished,
                                                                  std::string& bytes, std::string& error) {
    TinyPdf::Book book;
    size_t leftOut = 0;
    if (!RayoMd::Book::ReadLinkedBook(RayoMd::File::PathFromUtf8(sourcePath), options, depth, book, leftOut, error) ||
        book.chapters.empty()) {
        if (error.empty()) error = "the note cannot be read";
        return {};
    }
    book.chapters[0].markdown = utf8;
    finished.linkedNotes = book.chapters.size() - 1;
    finished.leftOut = leftOut;
    switch (format) {
    case ExportFormat::Epub: return TinyPdf::BuildBookEpub(book, options, bytes);
    case ExportFormat::Docx: return TinyPdf::BuildBookDocx(book, options, bytes);
    case ExportFormat::Pdf: break;
    }
    return TinyPdf::BuildBookPdf(book, options, bytes);
}

} // namespace

const char* BuildErrorText(TinyPdf::BuildError error) {
    switch (error) {
    case TinyPdf::BuildError::None: return "";
    case TinyPdf::BuildError::FontUnavailable: return "no font is available";
    case TinyPdf::BuildError::SourceTooLarge: return "the document is larger than the embedded-source limit (10 MiB)";
    case TinyPdf::BuildError::InvalidSourceUtf8: return "the document is not valid UTF-8";
    case TinyPdf::BuildError::ReversiblePdfTooLarge: return "the PDF would pass the reversible-profile limit (256 MiB)";
    case TinyPdf::BuildError::ThemeFontUnavailable: return "the PDF theme's font cannot be read";
    case TinyPdf::BuildError::PdfaFontUnavailable:
        return "PDF/A and PDF/UA need a TrueType or OpenType font; none was found";
    case TinyPdf::BuildError::Cancelled: return "the build was cancelled";
    case TinyPdf::BuildError::OutputTooLarge: return "the EPUB would pass 1 GiB";
    }
    return "the engine reported an unknown error";
}

std::string FormatMs(double ms) {
    char text[32];
    if (ms < 0) ms = 0;
    if (ms < 9.95) {
        std::snprintf(text, sizeof text, "%.1f ms", ms);
    } else {
        std::snprintf(text, sizeof text, "%.0f ms", ms);
    }
    return text;
}

std::string Count(size_t n, const char* word) {
    return std::to_string(n) + " " + word + (n == 1 ? "" : "s");
}

std::string BuildWarnings(const TinyPdf::BuildResult& result, std::string_view pictureFault, bool saved) {
    std::string warnings;   // what weighs most first: a narrow window cuts the end off
    if (result.failedImages > 0) {
        warnings += "; " + Count(result.failedImages, "image") + " failed";
        if (!pictureFault.empty()) warnings.append(": ").append(pictureFault);
        if (!saved) warnings += "; save the document to show its relative images";
    }
    if (result.missingCharacters > 0) warnings += "; " + Count(result.missingCharacters, "character") + " missing";
    if (result.photosLeft > 0) warnings += "; " + Count(result.photosLeft, "photo") + " left as the file is";
    if (result.lacksEmojiFont) warnings += "; no color emoji font (install Noto Color Emoji)";
    return warnings;
}

BuildWorker::BuildWorker(Platform& platform, doc::FontLibrary& fonts, PreviewCallback onPreview, ExportCallback onExport,
                         BuildFunction build)
    : platform_(platform),
      engineBuilds_(!build),
      build_(build ? std::move(build) : BuildFunction(&TinyPdf::BuildPdf)),
      flows_(fonts),
      callbacks_(std::make_shared<Callbacks>()) {
    callbacks_->onPreview = std::move(onPreview);
    callbacks_->onExport = std::move(onExport);
    thread_ = std::thread([this] { Run(); });
}

BuildWorker::~BuildWorker() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
        preview_.reset();
        exports_.clear();
        cancel_.store(true);
    }
    wake_.notify_all();
    thread_.join();
    callbacks_->alive = false;
}

void BuildWorker::RequestPreview(std::string utf8, std::string sourcePath, TinyPdf::PdfOptions options,
                                 int generation, std::string themeFile, bool headings, ExportFormat format,
                                 float sheetWidth, doc::Ghost ghost) {
    Job job;
    job.utf8 = std::move(utf8);
    job.sourcePath = std::move(sourcePath);
    job.options = std::move(options);
    job.generation = generation;
    job.themeFile = std::move(themeFile);
    job.headings = headings;
    job.format = format;
    job.sheetWidth = sheetWidth;
    job.ghost = ghost;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        preview_ = std::move(job);
    }
    wake_.notify_one();
}

void BuildWorker::RequestLayout(int generation, float sheetWidth) {
    Job job;
    job.generation = generation;
    job.format = ExportFormat::Epub;
    job.sheetWidth = sheetWidth;
    job.layoutOnly = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        preview_ = std::move(job);
    }
    wake_.notify_one();
}

void BuildWorker::RequestExport(std::string utf8, std::string sourcePath, TinyPdf::PdfOptions options,
                                std::string outputPath, bool openAfter, std::string themeFile, int linkDepth,
                                ExportFormat format) {
    Job job;
    job.utf8 = std::move(utf8);
    job.sourcePath = std::move(sourcePath);
    job.options = std::move(options);
    job.outputPath = std::move(outputPath);
    job.openAfter = openAfter;
    job.themeFile = std::move(themeFile);
    job.linkDepth = linkDepth;
    job.format = format;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        exports_.push_back(std::move(job));
        // The export goes first: the preview being built stops and is built again after it.
        if (runningPreview_ && !rerunPreview_) {
            rerunPreview_ = true;
            cancel_.store(true);
        }
    }
    wake_.notify_one();
}

void BuildWorker::CancelPreview() {
    PreviewReady dropped;
    dropped.buildError = TinyPdf::BuildError::Cancelled;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        rerunPreview_ = false;
        if (runningPreview_) cancel_.store(true);
        if (!preview_) return;
        dropped.generation = preview_->generation;
        preview_.reset();
    }
    // A preview dropped before it started is answered too: every request gets one PreviewReady
    // (or is replaced by a newer one).
    platform_.PostToUi([callbacks = callbacks_, dropped = std::move(dropped)]() mutable {
        if (callbacks->alive && callbacks->onPreview) callbacks->onPreview(std::move(dropped));
    });
}

void BuildWorker::SetOnFilesChanged(std::function<void()> onChanged) {
    callbacks_->onFilesChanged = std::move(onChanged);
}

void BuildWorker::SetOnDocumentChanged(std::function<void(DocumentChange)> onChanged) {
    callbacks_->onDocumentChanged = std::move(onChanged);
}

void BuildWorker::WatchDocument(const std::string& path, const RayoMd::File::Stamp& stamp, uint64_t generation) {
    WatchedDocument watched;
    if (!path.empty()) watched.path = RayoMd::File::PathFromUtf8(path);
    watched.stamp = stamp;
    watched.generation = generation;
    bool wake = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // A watch already running takes the new one at its next look (within kDocumentCheckMs);
        // only a worker asleep without one is woken, not the worker once more per open and save.
        wake = !documentWatched_ && !path.empty();
        documentWatched_ = !path.empty();
        nextDocument_ = std::move(watched);
    }
    if (wake) wake_.notify_one();
}

void BuildWorker::SetPrefetch(PrefetchFunction prefetch) {
    prefetch_ = std::move(prefetch);
}

void BuildWorker::SetFocused(bool focused) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (focused == focused_) return;
        focused_ = focused;
        checkFiles_ = checkFiles_ || focused;
        checkDocument_ = checkDocument_ || focused;
    }
    wake_.notify_one();
}

void BuildWorker::CheckFiles() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        checkFiles_ = true;
    }
    wake_.notify_one();
}

void BuildWorker::CheckShownFiles() {
    if (!files_.Changed()) return;
    platform_.PostToUi([callbacks = callbacks_] {
        if (callbacks->alive && callbacks->onFilesChanged) callbacks->onFilesChanged();
    });
}

void BuildWorker::CheckDocument() {
    if (document_.path.empty()) return;
    const RayoMd::File::Stamp now = RayoMd::File::StampOf(document_.path);
    if (now == document_.stamp) return;
    document_.stamp = now;
    DocumentChange change;
    change.generation = document_.generation;
    if (now == RayoMd::File::Stamp()) {
        change.kind = DocumentChange::Kind::Gone;
    } else {
        // A second stat, once per change only.
        std::error_code error;
        change.kind = fs::is_regular_file(fs::path(document_.path), error) ? DocumentChange::Kind::Changed
                                                                           : DocumentChange::Kind::NotRegular;
    }
    platform_.PostToUi([callbacks = callbacks_, change] {
        if (callbacks->alive && callbacks->onDocumentChanged) callbacks->onDocumentChanged(change);
    });
}

void BuildWorker::Run() {
    for (;;) {
        Job job;
        bool isExport = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            for (;;) {
                if (stop_ || !exports_.empty() || preview_.has_value()) break;
                if (nextDocument_) {
                    // The look stays due when it was: a stamp just taken costs one stat more.
                    document_ = std::move(*nextDocument_);
                    nextDocument_.reset();
                }
                // Files the preview shows, in a focused window: a look every kFileCheckMs. The open
                // document's file: a look every kDocumentCheckMs, focused or not. Otherwise the
                // worker sleeps until asked.
                const bool watchFiles = focused_ && !files_.Empty();
                const bool watchDocument = !document_.path.empty();
                const auto now = std::chrono::steady_clock::now();
                if (watchFiles && now >= filesDue_) checkFiles_ = true;
                if (watchDocument && now >= documentDue_) checkDocument_ = true;
                if (checkFiles_) {
                    checkFiles_ = false;
                    filesDue_ = now + std::chrono::milliseconds(kFileCheckMs);
                    lock.unlock();
                    CheckShownFiles();
                    lock.lock();
                    continue;
                }
                if (checkDocument_) {
                    checkDocument_ = false;
                    documentDue_ = now + std::chrono::milliseconds(kDocumentCheckMs);
                    lock.unlock();
                    CheckDocument();
                    lock.lock();
                    continue;
                }
                if (watchFiles && watchDocument) {
                    wake_.wait_until(lock, std::min(filesDue_, documentDue_));
                } else if (watchFiles) {
                    wake_.wait_until(lock, filesDue_);
                } else if (watchDocument) {
                    wake_.wait_until(lock, documentDue_);
                } else {
                    wake_.wait(lock);
                }
            }
            if (stop_) return;
            if (!exports_.empty()) {
                job = std::move(exports_.front());
                exports_.pop_front();
                isExport = true;
            } else {
                job = std::move(*preview_);
                preview_.reset();
            }
            runningPreview_ = !isExport;
            rerunPreview_ = false;
            cancel_.store(false);
        }
        job.options.cancel = &cancel_;
        if (isExport) {
            RunExport(job);
        } else {
            RunPreview(job);
        }
        std::lock_guard<std::mutex> lock(mutex_);
        runningPreview_ = false;
    }
}

std::string BuildWorker::ApplyTheme(Job& job) {
    if (job.themeFile.empty()) return {};
    ThemeCache& cache = themeCache_;
    const fs::path path = fs::u8path(job.themeFile);
    std::error_code sizeError, timeError;
    const uintmax_t size = fs::file_size(path, sizeError);
    const fs::file_time_type modified = fs::last_write_time(path, timeError);
    const bool stamped = !sizeError && !timeError;
    if (!(cache.known && stamped && cache.file == job.themeFile && cache.size == size && cache.modified == modified)) {
        ExportSettings settings;
        settings.themeFile = job.themeFile;
        settings.ReloadTheme();
        cache.file = job.themeFile;
        cache.known = stamped;  // a file that cannot be stat'ed is read again next time
        cache.size = size;
        cache.modified = modified;
        cache.theme = std::move(settings.theme);
        cache.error = std::move(settings.themeError);
    }
    job.options.theme = cache.theme;
    return cache.error;
}

TinyPdf::BuildResult BuildWorker::BuildPreviewPdf(Job& job, PreviewReady& ready, std::string& bytes) {
    // Where each top-level block is laid out, for the source sync; fake builds leave it empty.
    sourceBlocks_.clear();
    job.options.sourceMap = &sourceBlocks_;
    const TinyPdf::BuildResult result =
        engineBuilds_ ? previewSession_.Build(job.utf8, job.options, bytes) : build_(job.utf8, job.options, bytes);
    job.options.sourceMap = nullptr;
    ready.pages = result.pages;
    return result;
}

TinyPdf::BuildResult BuildWorker::BuildPreviewFlow(Job& job, PreviewReady& ready) {
    FlowBuilder::Result result = job.layoutOnly ? flows_.LayOut(job.sheetWidth, job.options.cancel)
                                                : flows_.Build(job.utf8, job.options, job.format, job.sheetWidth, job.ghost);
    if (job.ghost.at != doc::kNoSource) job.utf8.erase(job.ghost.at, job.ghost.bytes);   // the rest reads the document
    if (result.layout) {
        ready.pages = static_cast<uint32_t>(result.layout->pages.size());
        ready.sourceMap = std::move(result.sourceMap);
    } else if (result.build.Ok()) {
        ready.error = "the preview cannot be read (" + result.error + ")";
    }
    ready.layout = std::move(result.layout);
    ready.map = std::move(result.map);
    return result.build;
}

std::string BuildWorker::PictureFault(const std::string& source, const Job& job, const ShownFiles& files) {
    const std::string name(PdfNameIn(source));
    if (name.empty() || TinyPdf::Internal::IsHttpUrl(name)) return {};
    if (job.format != ExportFormat::Pdf) return "only a PDF shows pages of PDF files";
    const RayoMd::File::Path path = files.PathOf(name, job.options);
    if (!path.empty()) {
        return PdfPictureFault(source, path, PdfPictureRule(job.options),
                               TinyPdf::Internal::BuildsDeck(job.utf8, job.options), job.options.cancel);
    }
    // A book's may be beside another of its notes; without a place the warning says what to do.
    if (job.linkDepth > 0 || job.sourcePath.empty()) return {};
    return name.substr(name.find_last_of("/\\") + 1) + " is not in the document's folder";
}

std::string_view BuildWorker::PreviewFault(const std::string& source, const Job& job) {
    const std::string name(PdfNameIn(source));
    if (name.empty()) return {};
    // Where the file is, asked again only when the text names others or one changed; while it is the same file, unchanged, the
    // answer holds.
    FaultAsked asked{source, faultAsked_.file, faultAsked_.stamp, job.format, PdfPictureRule(job.options),
                     TinyPdf::Internal::BuildsDeck(job.utf8, job.options), !job.sourcePath.empty()};
    if (source != faultAsked_.source || files_.Version() != faultVersion_) {
        faultVersion_ = files_.Version();
        asked.file = files_.PathOf(name, job.options);
        asked.stamp = RayoMd::File::StampOf(asked.file);
    }
    if (asked != faultAsked_) {
        fault_ = PictureFault(source, job, files_);
        if (cancel_.load()) {   // cut short: what it says is no answer
            faultAsked_ = {};
            return {};
        }
    }
    faultAsked_ = std::move(asked);
    return fault_;
}

void BuildWorker::RunPreview(Job& job) {
    const auto start = std::chrono::steady_clock::now();
    job.options.sourcePath = job.sourcePath;
    PreviewReady ready;
    ready.format = job.format;
    ready.layoutOnly = job.layoutOnly;
    ready.themeFile = job.themeFile;
    std::string bytes;
    if (!job.layoutOnly) {
        ready.themeError = ApplyTheme(job);
        // The files it shows, stamped before the build reads them: a later write shows as a change.
        files_.Update(job.utf8, job.options);
        // Into the storage of an earlier preview's PDF that is gone, when one is kept.
        if (job.format == ExportFormat::Pdf) bytes = pdf::RecycledBytes();
        job.options.referenceFaults = &ready.faults;
    }
    std::string failedImage;
    job.options.failedImage = &failedImage;
    const TinyPdf::BuildResult result =
        job.format == ExportFormat::Pdf ? BuildPreviewPdf(job, ready, bytes) : BuildPreviewFlow(job, ready);
    job.options.failedImage = nullptr;
    job.options.referenceFaults = nullptr;
    ready.generation = job.generation;
    bool abandoned = result.error == TinyPdf::BuildError::Cancelled;
    if (!abandoned && cancel_.load()) {
        // Built before the cancel came: an export's goes on (the PDF is current), a dropped
        // preview's is not parsed.
        std::lock_guard<std::mutex> lock(mutex_);
        abandoned = stop_ || !rerunPreview_;
    }
    if (abandoned) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stop_) return;
            // Cancelled for an export: built again after it, unless a newer preview came.
            if (result.error == TinyPdf::BuildError::Cancelled && rerunPreview_) {
                if (!preview_) preview_ = std::move(job);
                return;
            }
        }
        PreviewReady cancelled;
        cancelled.generation = job.generation;
        cancelled.buildError = TinyPdf::BuildError::Cancelled;
        platform_.PostToUi([callbacks = callbacks_, cancelled = std::move(cancelled)]() mutable {
            if (callbacks->alive && callbacks->onPreview) callbacks->onPreview(std::move(cancelled));
        });
        return;
    }
    ready.buildError = result.error;
    if (!result.Ok()) {
        ready.error = BuildErrorText(result.error);
    } else if (job.format == ExportFormat::Pdf) {
        std::string parseError;
        // The pages the edit did not change are copied from the last preview's parse.
        ready.pdf = pdf::PdfFile::Parse(std::move(bytes), &parseError, lastPreview_.get());
        if (!ready.pdf) {
            ready.error = "the preview PDF cannot be read (" + parseError + ")";
        } else {
            // The pages in view start rendering now; the rest of the result follows. Streams the
            // last preview hashed (its fonts and images) need not be hashed again for their keys.
            if (lastPreview_) ready.pdf->InheritHashes(*lastPreview_);
            lastPreview_ = ready.pdf;
            if (prefetch_) ready.pageKeys = prefetch_(ready.pdf, job.generation);
            std::vector<double> heights(static_cast<size_t>(ready.pdf->PageCount()));
            for (size_t i = 0; i < heights.size(); i++) {
                const pdf::PdfRect box = ready.pdf->PageMediaBox(static_cast<int>(i));
                heights[i] = box.y1 - box.y0;
            }
            ready.sourceMap = SourceMap::FromEngine(sourceBlocks_, job.utf8, heights);
        }
    }
    if (!job.layoutOnly) {
        if (result.Ok()) ready.warnings = BuildWarnings(result, PreviewFault(failedImage, job), !job.sourcePath.empty());
        ready.stats = Document::ComputeStats(job.utf8);
        if (job.headings) ready.headings = ui::markdown::DocumentHeadings(job.utf8);
        ready.names = ui::markdown::DocumentNames(job.utf8);
    }
    ready.ms = MsSince(start);
    ready.text = std::move(job.utf8);
    platform_.PostToUi([callbacks = callbacks_, ready = std::move(ready)]() mutable {
        if (callbacks->alive && callbacks->onPreview) callbacks->onPreview(std::move(ready));
    });
}

void BuildWorker::RunExport(Job& job) {
    const auto start = std::chrono::steady_clock::now();
    job.options.sourcePath = job.sourcePath;
    ExportFinished finished;
    finished.themeFile = job.themeFile;
    finished.themeError = ApplyTheme(job);
    std::string bytes;
    TinyPdf::BuildResult result;
    std::string bookError, failedImage;
    job.options.failedImage = &failedImage;
    if (job.linkDepth > 0 && !job.sourcePath.empty()) {
        result = BuildLinkedBook(job.utf8, job.sourcePath, job.options, job.linkDepth, job.format, finished, bytes,
                                 bookError);
    } else if (job.format == ExportFormat::Epub) {
        result = TinyPdf::BuildEpub(job.utf8, job.options, bytes);
    } else if (job.format == ExportFormat::Docx) {
        result = TinyPdf::BuildDocx(job.utf8, job.options, bytes);
    } else {
        result = build_(job.utf8, job.options, bytes);
    }
    finished.path = job.outputPath;
    finished.pages = result.pages;
    const fs::path output = fs::u8path(job.outputPath);
    if (!bookError.empty()) {
        finished.message = "Export failed: " + bookError;
    } else if (!result.Ok()) {
        finished.message = std::string("Export failed: ") + ExportErrorText(result.error, job.format);
    } else {
        if (!WriteFileAtomically(output, bytes, WriteMode::Output, nullptr)) {
            finished.message = "Export failed: cannot write " + job.outputPath;
        } else {
            finished.ok = true;
        }
    }
    finished.ms = MsSince(start);
    if (finished.ok) {
        finished.message = "Exported " + output.filename().u8string() + " (" + Pages(result.pages, job.format) +
                           FormatMs(finished.ms) + ")";
        if (job.linkDepth > 0 && !job.sourcePath.empty()) {
            finished.message += finished.linkedNotes == 0 ? std::string(" with no linked notes")
                                                          : " with " + Count(finished.linkedNotes, "linked note");
            if (finished.leftOut > 0) finished.message += "; " + std::to_string(finished.leftOut) + " left out";
        } else if (job.linkDepth > 0) {
            finished.message += "; save the document to add its linked notes";
        }
        ShownFiles files;
        if (!failedImage.empty()) files.Update(job.utf8, job.options);
        finished.message += BuildWarnings(result, PictureFault(failedImage, job, files), !job.sourcePath.empty());
    }
    const bool open = finished.ok && job.openAfter;
    Platform* platform = &platform_;
    platform_.PostToUi([callbacks = callbacks_, platform, open, finished = std::move(finished)]() mutable {
        if (!callbacks->alive) return;
        if (open) platform->OpenExternally(finished.path);
        if (callbacks->onExport) callbacks->onExport(std::move(finished));
    });
}

} // namespace rgui
