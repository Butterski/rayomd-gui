// SPDX-License-Identifier: Apache-2.0
// The main window (plan Phase 8 step 6), built every frame with RectCut in logical pixels: the
// client-side header when the platform needs one, the footer (Omawrite's: icon buttons, status,
// counts), the options panel, and the editor | splitter | preview content area. It owns the
// document and everything done to it: opening, saving, exporting, the unsaved-changes prompt,
// the live preview, the shortcuts, and the `ui.` and `export.` settings except the window's
// size.
//
// The live preview is pulled, not debounced. A change of the text or of an export option marks
// the preview dirty. A build starts at the end of the frame that saw the change (after all of
// that frame's input), when no preview build is in flight; the text is copied then, once per
// build. When the build's result comes back and the preview is dirty again, the next build
// starts at once. So at most one preview build is in flight and none waits behind it, at most
// one starts per frame, an idle engine gets a keystroke within its frame, and the keystrokes
// typed during a build all go into the one after it. The word and line counts come back with
// the build's result (the worker counts them), and the worker reads the PDF theme file: the UI
// thread does no O(n) or file work per keystroke beyond the one copy of the text. As soon as the
// worker has parsed a build's PDF, the pages the preview showed last start rendering
// (PreviewPages::Prefetch, their keys computed on the worker), before the window has the build.
//
// The build in flight is cancelled (PdfOptions::cancel) when the document changes (open, new),
// when an export is requested (the worker builds it again after the export), when it runs over
// kPreviewBudgetMs (status `Preview stopped: the document takes too long to build`; no retry
// before the next change), and when the window goes. Cancelled results are dropped silently.
// Files open on the document loader's thread, the status saying `Opening <name>…` meanwhile.
// Images and PDF files dropped on a saved document, or picked in the insert list, are copied beside it
// on that thread too, and their link goes in at the caret when the copy is done; a PDF that holds its
// Markdown opens instead.
//
// Typing helpers: the editor continues lists and quotes itself; the popup list at the caret
// (EditorPopup: the insert list on Ctrl+I and the footer's button, the completions after ```,
// `> [!`, `[[` and `![[`) takes its keys before the editor's frame. With wiki links on, preview
// builds also collect the document's headings for `[[` (the worker, from the text it builds), and
// a wiki-link completion lists the note names of the vault or the document's folder, listed on
// the loader's thread and listed again when the completion opens kNotesMaxAgeMs after the last.
//
// The files a preview shows (pictures, PDF files, Obsidian's embedded notes): the worker stamps them; when
// one changes on disk (checked on focus-in and every BuildWorker::kFileCheckMs while focused, on the
// worker's thread) the preview is built again. An export with linked notes is the book of the note
// and the notes it links to (the worker); the preview stays the note.
//
// The document's own file (an agent or another editor rewrites it): the worker stamps it when it
// is opened, saved or reloaded (Document::stamp) and stats it on focus-in and every
// BuildWorker::kDocumentCheckMs, focused or not. A change of an unmodified document reloads it on
// the loader's thread and goes into the editor as one undo group (Undo brings back the text before
// it, as an edit), the caret kept on its text, the scroll kept; the preview is built again. An
// edited document is never replaced: the status says the file changed on disk, as it says that the
// file is gone or no longer a regular file, once per change. The app's own save is no change.
//
// Source sync (the preview's SourceMap): a press in the editor shows its line in the preview,
// marked for a moment; a double click on a page puts the editor's caret on the line it shows;
// with `ui.syncScroll` the pane the user moved last (the leader) scrolls the other to the same
// place. Only the leader drives: moves the window makes itself are no user scrolls.
#pragma once

#include "app/buildworker.h"
#include "app/document.h"
#include "app/documentloader.h"
#include "app/editorpopup.h"
#include "app/exportsettings.h"
#include "app/flowview.h"
#include "app/platform.h"
#include "app/previewpages.h"
#include "app/sourcemap.h"
#include "ui/emojipictures.h"
#include "ui/texteditor.h"
#include "ui/ui.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rgui {

namespace text {
class FontIndex;
}
namespace ui {
class SettingsFile;
}

// The preview zoom ladder (times the pane width less 32 px).
constexpr float kPreviewZoomLadder[] = {0.5f, 0.67f, 0.75f, 0.9f, 1.0f, 1.1f, 1.25f, 1.5f, 2.0f, 3.0f};
constexpr int kPreviewZoomCount = 10;
constexpr int kPreviewZoomDefault = 4;

// An EPUB's sheets: pixels a point at zoom 1 (CSS's), and their widest, some 75 characters of text.
constexpr float kSheetPixels = 4.0f / 3.0f;
constexpr float kSheetWidthPt = 552;

enum class StatusKind : uint8_t { Info, Warning, Error };

class MainWindow {
public:
    // A preview build running longer is cancelled.
    static constexpr int kPreviewBudgetMs = 10000;
    static constexpr int kStatusHoldMs = 4000;
    static constexpr float kHeaderHeight = 36;
    static constexpr float kFooterHeight = 32;
    static constexpr float kOptionsWidth = 300;
    static constexpr float kPreviewBarHeight = 40;
    static constexpr float kResizeEdge = 6;

    struct Hooks {
        std::function<void()> requestFrame;     // something changed between frames
        std::function<void()> settingsChanged;  // a stored setting changed
        std::function<void()> themeChanged;     // ThemeSetting() changed: wear it
        std::function<void()> quit;             // closing was confirmed
    };

    // `fontIndex` (outliving the window) serves the preview's standard PDF fonts. `build`
    // replaces TinyPdf::BuildPdf (tests).
    MainWindow(Platform& platform, const text::FontIndex* fontIndex, Hooks hooks,
               BuildWorker::BuildFunction build = nullptr);
    ~MainWindow();
    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    // The `ui.` (theme, editorZoom, previewZoom, splitRatio, optionsVisible, syncScroll, syntaxColors,
    // colorEmoji, lastDirectory) and `export.` settings.
    void LoadSettings(const ui::SettingsFile& file);
    void StoreSettings(ui::SettingsFile& file) const;

    // Builds the window for one frame.
    void Frame(ui::Context& ctx);

    // ---- Actions ----
    // Opens `path` without the unsaved prompt: on the loader's thread, then shows it and builds
    // its preview. When it cannot be opened the status says why and the document stays.
    void Open(const std::string& path);
    // Builds the preview of the current text: now, or when the build in flight ends.
    void PreviewNow();
    // The window's close button, Ctrl+Q, the platform's close request: through the unsaved
    // prompt, then Hooks::quit.
    void RequestClose();
    // A dropped file: .md .markdown .txt .docx .epub, and a .pdf that holds its Markdown, open through the
    // unsaved prompt; .png .jpg .jpeg .svg and any other .pdf on a saved document are copied into its
    // `images` folder (CopyImageBeside, on the loader's thread) and linked at the caret; an unsaved
    // document gets a status message.
    void DropFile(const std::string& path);
    // The status line; a preview's status gives way to the PDF theme's error and to the notice, and waits
    // kStatusHoldMs behind what the user's own action said.
    void SetStatus(std::string text, StatusKind kind, bool fromPreview = false);
    // A lasting warning (the interface font, an unreadable Omarchy theme) shown instead of a
    // preview's status; empty clears it.
    void SetNotice(std::string text);
    // Whether the Theme menu offers `Follow Omarchy` (else `Automatic`) first.
    void SetOmarchyAvailable(bool available);
    // `ui.syncScroll`: scrolling one pane scrolls the other to the same place. Turning it on
    // brings the preview to the editor.
    void SetSyncScroll(bool on);
    // `ui.colorEmoji`: emoji in the app's own text (the editor, EPUB and DOCX pages, labels) as pictures from
    // the system's emoji font. Without such a font they stay text, and the status says what to install.
    void SetColorEmoji(bool on);
    // `[[` completes the document's headings: on with the Obsidian dialect (`export.dialect`),
    // which the settings and the options panel set through it.
    void SetWikiLinks(bool on);

    // ---- State ----
    // `ui.theme`: `omarchy`, `auto` or a bundled slug.
    const std::string& ThemeSetting() const { return themeSetting_; }
    // The status line as shown, and its kind.
    std::string ShownStatus(StatusKind* kind = nullptr) const;
    std::string Title() const;
    // The preview shows pages of the newest build, no build is pending, no file is opening, and
    // every visible page shows its current image, every emoji its picture (snapshot mode's condition).
    bool PreviewSettled() const { return settled_ && (!emoji_ || emoji_->Settled()); }
    // A file is being opened.
    bool Loading() const { return loading_; }
    // Reloads started: the document's file changed on disk while it was unmodified.
    uint64_t Reloads() const { return reloads_; }
    // A preview build is in flight.
    bool PreviewBuilding() const { return previewInFlight_; }
    bool UnsavedPromptOpen() const { return prompt_.open; }
    bool PathPromptOpen() const { return pathPrompt_.open; }
    bool OptionsVisible() const { return optionsVisible_; }
    int PreviewZoomIndex() const { return previewZoom_; }
    // The preview's scroll offset in the last frame, logical px.
    float PreviewScroll() const { return previewOffset_; }
    // The screen x of the pages' left edge (the last frame's layout).
    float PageX() const { return pageX_; }
    // Where the window shows a place on a preview page, given in points from the page's corner.
    ui::RectF OnScreen(int page, float x, float y) const;
    // The preview's content y (logical px, the last frame's layout) of a page position (page
    // index + the fraction of the page above the point); 0 without pages.
    float PreviewYOfPage(double page) const;
    // The page position at the preview's content y: the last page whose top is at or above it,
    // the gap after a page counting as its bottom; 0 without pages.
    double PageOfPreviewY(float y) const;
    bool SyncScroll() const { return syncScroll_; }
    // Whether emoji are pictures now: SetColorEmoji, and a font for them.
    bool ColorEmoji() const { return emoji_ != nullptr; }
    // The shown preview's source map (empty before the first preview and for fake builds).
    const SourceMap& Sources() const { return sourceMap_; }
    int RequestedGeneration() const { return requestedGeneration_; }
    int ShownGeneration() const { return shownGeneration_; }
    // Build and parse time of the preview shown, ms (0 before the first).
    double ShownBuildMs() const { return shownBuildMs_; }
    // When the last opened file's text arrived, when the shown preview's build was requested and
    // when its result came back (snapshot mode's account of startup; default before each).
    struct Trace {
        std::chrono::steady_clock::time_point opened, buildRequested, shown;
    };
    const Trace& StartupTrace() const { return trace_; }
    const DocumentStats& Stats() const { return stats_; }

    Document& Doc() { return doc_; }
    ui::TextEditor& Editor() { return editor_; }
    EditorPopup& Popup() { return popup_; }
    ExportSettings& Export() { return export_; }
    PreviewPages& Preview() { return *preview_; }
    FlowView& Flow() { return *flow_; }
    // The format of the preview shown: that of the options once its first build has come.
    ExportFormat ShownFormat() const { return shownFormat_; }
    // Previews, and exports, `format` (ExportSettings::Format) from now on.
    void SetFormat(int format);

private:
    enum class Action : uint8_t { Close, OpenDialog, OpenPath, New };
    struct UnsavedPrompt {
        bool open = false;
        Action action = Action::Close;
        std::string path;
    };
    struct PathPrompt {
        bool open = false;
        bool focus = false;
        std::string title;
        std::string text;
        bool mayBeEmpty = false;
        std::function<void(std::string)> onChosen;
    };
    struct Anchor {
        int page = 0;
        float fraction = 0;
        double line = -1;   // the editor's line shown there, which goes before the page where pages reflow
    };
    // Shared with platform callbacks, which may come after the window is gone.
    struct Link {
        bool alive = true;
        MainWindow* owner = nullptr;
    };
    // The pane the user moved last: the other follows it.
    enum class ScrollLeader : uint8_t { Editor, Preview };
    struct PreviewReveal {
        double page;   // the page position to show
        float viewY;   // at this y of the preview pane
    };
    struct EditorReveal {
        double line;   // the fractional line to show and put the caret on
        float viewY;   // at this y of the editor pane
    };

    // Emoji in colour, or not, from this frame on, as the switch and the system's fonts say.
    void TakeEmoji(ui::Context& ctx);
    void SayEmojiMissing();

    // Frame parts.
    void ResizeEdges(ui::Context& ctx);
    void Header(ui::Context& ctx, ui::RectF rect);
    void Footer(ui::Context& ctx, ui::RectF rect);
    void Options(ui::Context& ctx, ui::RectF rect);
    void OptionsContent(ui::Context& ctx, ui::RectF column, float& height);
    void PreviewBar(ui::Context& ctx, ui::RectF rect);
    // The DOCX page's styles and blocks, in what `row` has room for.
    void PageTools(ui::Context& ctx, ui::RectF row);
    void AskLink();
    void PreviewPane(ui::Context& ctx, ui::RectF rect);
    // Asks preview_ for the PDF's `visible` pages and their neighbours; whether those visible show their
    // current images.
    bool RequestPages(ui::Context& ctx, ui::RectF rect, const std::vector<int>& visible, float pageX, float offset, int widthPx);
    // The pages of the preview shown, whatever its format.
    int PageCount() const;
    double PageWidthPt(int page) const;
    double PageHeightPt(int page) const;
    // Draws strips_, the strips of the page at `page` (`device` on the device), those in `view`.
    void DrawStrips(ui::Context& ctx, ui::RectF page, const gfx::RectI& device, const gfx::RectI& view);
    void Prompts(ui::Context& ctx);
    void Shortcuts(ui::Context& ctx);

    // Actions.
    void Guarded(Action action, std::string path = {});
    void Proceed(Action action, const std::string& path);
    void NewDocument();
    void ShowOpenDialog();
    // An image or PDF file for the document, as a drop brings it; the insert list asks which.
    void PlacePicture(const std::string& path);
    void AskPicture();
    // Saves to the document's path, else asks; `then` runs after a successful save.
    void Save(bool ask, std::function<void()> then = {});
    bool SaveTo(const std::string& path);
    // Exports in the format the options name (ExportSettings::format): to the file this document's
    // last export in that format went to, else (and with `ask`) to the one the user picks.
    void Export(bool ask);
    void StartExport(const std::string& path, ExportFormat format);
    void ChooseThemeFile();
    void ChooseVaultFolder();
    // Where `[[` finds note names: the vault, else the document's folder; empty for neither.
    std::string NotesFolder() const;
    // A wiki-link completion opened: list the note names again unless they are fresh.
    void RefreshNoteNames();
    // Asks for a path with the system dialog (or the fallback prompt when it is unavailable).
    void AskPath(FileDialog kind, std::string suggested, std::function<void(std::string)> onChosen);
    void OptionsChanged();
    // The text or an option changed: build the preview again (see the policy above).
    void MarkPreviewDirty();
    // Starts the preview build when it is dirty and none is in flight (nor a file opening).
    void MaybeStartPreview();
    // The document is about to change: the preview build in flight is no longer wanted.
    void DropPreviewBuild();
    // Has the worker watch the document's file as it is now (doc_.stamp), under a new generation:
    // a change told for an older one is dropped.
    void WatchDocument();
    // Copies the editor's text into doc_.text when it changed.
    void SyncText();
    void Remember(const std::string& path);
    void Dirty() { dirty_ = true; }

    std::string SuggestedFolder() const;
    std::string SuggestedSavePath() const;
    std::string SuggestedExportPath() const;

    void OnPreview(PreviewReady ready);
    void OnExport(ExportFinished finished);
    void OnLoaded(DocumentLoaded loaded);
    void OnNotesListed(NotesListed listed);
    void OnImageCopied(ImageCopied copied);
    void OnMediaCopied(MediaCopied copied);
    void OnDocumentChanged(DocumentChange change);
    // A reload's result (reloadId_): into the editor when the document is still unmodified.
    void OnReloaded(DocumentLoaded loaded);

    // The page at the top of the preview and how far into it the view is, by the last frame, with its
    // line for `byLine`.
    std::optional<Anchor> ViewAnchor(bool byLine) const;
    // The scroll sync's mapping, on the last frame's layout: the preview's offset that shows the
    // editor's top line where line 0 shows at the preview's top, and the editor's scroll for a
    // preview offset. The last screenful of either brings the other to its end.
    float PreviewOffsetForEditor() const;
    float EditorScrollForPreview(float offset) const;
    // A new document: no map, the editor leads, nothing pending.
    void ResetSourceSync();
    // Forgets what builds told of the document before: headings, names, faults.
    void ResetNames();
    // The name the caret is at among the unknown ones; empty for none.
    std::string TypedName() const;
    // Marks the faults in the editor and shows the preview's status with them, but for the name being typed.
    // Not `fresh`, after a move of the caret, it only takes the place of a preview's status.
    void ShowFaults(bool fresh);

    Platform& platform_;
    Hooks hooks_;
    std::shared_ptr<Link> link_;

    Document doc_;
    ui::TextEditor editor_;
    EditorPopup popup_;
    uint64_t syncedRevision_ = 0;
    ExportSettings export_;
    DocumentStats stats_;

    // Settings.
    std::string themeSetting_ = "omarchy";
    int previewZoom_ = kPreviewZoomDefault;
    float splitRatio_ = 0.5f;
    bool optionsVisible_ = false;
    bool syncScroll_ = true;
    bool colorEmoji_ = false;       // in the app's own text; the export has its own (ExportSettings::colorEmoji)
    std::string lastDirectory_;
    bool omarchy_ = false;
    std::vector<std::string> themeItems_;

    // Status.
    std::string status_;
    StatusKind statusKind_ = StatusKind::Info;
    bool statusFromPreview_ = false;
    double statusHeldUntil_ = 0;    // the clock of Platform::NowMs
    std::string laterStatus_;       // a preview's, shown from then on
    std::string notice_;
    // The last preview's status without its faults, the names it found given to nothing or twice, and the one of
    // them the caret is at, which is still being typed.
    std::string previewStatus_;
    TinyPdf::ReferenceFaults faults_;
    std::string typedName_;

    // Prompts and exports.
    UnsavedPrompt prompt_;
    PathPrompt pathPrompt_;
    // Document path and format extension -> the file its export goes to, this session.
    std::map<std::string, std::string> exportTargets_;

    // Preview.
    std::unique_ptr<text::FontIndex> ownIndex_;   // when the window was given none
    std::unique_ptr<doc::FontLibrary> fonts_;     // of EPUB and DOCX pages: outlives the worker and the view
    std::unique_ptr<BuildWorker> worker_;
    std::unique_ptr<PreviewPages> preview_;       // a PDF's pages
    std::unique_ptr<FlowView> flow_;              // an EPUB's or DOCX's
    ExportFormat shownFormat_ = ExportFormat::Pdf;
    bool pageFocused_ = false;                    // the DOCX page has the keyboard
    bool focusPage_ = false;                      // give it to it
    doc::Ghost ghost_;                            // in the text of the last build started
    uint64_t requestedRevision_ = 0;              // the editor's when it was started
    float sheetWidth_ = kSheetWidthPt;            // an EPUB's, for the pane as it is
    bool sheetChanged_ = false;                   // since the last build or layout started
    std::unique_ptr<DocumentLoader> loader_;
    bool previewDirty_ = false;     // changed since the last build started
    bool previewInFlight_ = false;  // a build was started and its result has not come back
    // The storage the next preview's copy of the text goes into: the text of a build that came
    // back (PreviewReady::text).
    std::string spareText_;
    int discardThrough_ = 0;        // results of these generations and older are dropped
    uint64_t budgetTimer_ = 0;      // the build in flight's kPreviewBudgetMs
    bool inFrame_ = false;
    bool loading_ = false;
    uint64_t loadId_ = 0;           // the open whose result is wanted
    uint64_t reloadId_ = 0;         // the reload whose result is wanted
    // A converted document's save, waiting for its pictures.
    struct MediaSave {
        uint64_t id = 0;
        std::shared_ptr<const MediaFolder> media;
        std::string path;
        std::function<void()> then;
    };
    MediaSave savingMedia_;
    uint64_t reloads_ = 0;
    uint64_t watchGeneration_ = 0;  // the worker's WatchDocument generation
    int requestedGeneration_ = 0;
    int shownGeneration_ = 0;
    double shownBuildMs_ = 0;
    Trace trace_;
    std::chrono::steady_clock::time_point requestedAt_;   // when requestedGeneration_ was asked for
    std::optional<Anchor> anchor_;
    bool windowFocused_ = true;       // the last frame's ui::Context::WindowFocused
    // The note names for `[[`: whose folder, when listed, and whether a listing is on its way.
    static constexpr int kNotesMaxAgeMs = 5000;
    std::string notesFolder_;
    std::optional<std::chrono::steady_clock::time_point> notesListedAt_;
    bool notesPending_ = false;
    std::vector<float> pageTops_;     // the last frame's layout, logical px from the content top
    std::vector<float> pageHeights_;
    float pageWidth_ = 0;
    float pageX_ = 0;                 // the pages' left edge on screen
    float previewTop_ = 0;            // and the pane's top
    float previewOffset_ = 0;
    float previewZoomWheel_ = 0;
    std::vector<PreviewPages::Want> wanted_;   // the last frame's, kept for its allocation
    std::vector<PreviewPages::Strip> strips_;  // a page's strips while it is drawn
    bool settled_ = false;

    // Source sync.
    SourceMap sourceMap_;                         // the shown preview's
    ScrollLeader leader_ = ScrollLeader::Editor;
    uint64_t revisionSeen_ = 0;                   // editor_.Revision() at the end of the last frame
    float lastEditorScroll_ = -1;                 // editor_.ScrollY() at the end of the last frame
    float lastPreviewOffset_ = -1;                // the preview's offset in the last frame
    bool syncPreviewNow_ = false;                 // PreviewPane sets the preview from the editor
    std::optional<float> editorScrollNext_;       // the next frame sets the editor's scroll (at once)
    std::optional<PreviewReveal> previewReveal_;  // this frame's PreviewPane shows it
    std::optional<EditorReveal> editorReveal_;    // the next frame shows it
    double flashPage_ = -1;                       // the jump marker: where, and until when (ms)
    double flashUntil_ = 0;
    float previewContent_ = 0;                    // the last PreviewPane's content height and view
    float previewView_ = 0;

    std::unique_ptr<ui::EmojiPictures> emoji_;    // while colorEmoji_ is on and there is a font for them
    bool emojiMissing_ = false;                   // the system has none; asked once a process

    bool focusEditor_ = true;
    bool dirty_ = false;
};

} // namespace rgui
