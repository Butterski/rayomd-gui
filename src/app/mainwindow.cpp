// SPDX-License-Identifier: Apache-2.0
#include "app/mainwindow.h"

#include "app/themeselect.h"
#include "core/deck.h"
#include "pdf/reader.h"
#include "text/fontindex.h"
#include "ui/settingsfile.h"
#include "ui/widgets.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <string_view>
#include <utility>

namespace rgui {

namespace {

namespace fs = std::filesystem;
using ui::RectF;

constexpr float kPageMargin = 16;   // above the first page, below the last and between pages
constexpr float kFooterMargin = 12; // Omawrite's footer: 12 px from the edges, 12 px apart
constexpr float kIconHit = 28;
constexpr float kOptionsLabelWidth = 96;
constexpr double kFlashMs = 1200;   // how long the jump marker shows

constexpr const char* kEmbedTooltip =
    "Embeds the complete Markdown source, including comments, front matter and anything not visible on "
    "the pages; anyone with the PDF can read it.";
constexpr const char* kPageNumbersTooltip =
    "The page number at the foot of every page. A PDF theme with footer-center = {page} / {pages} "
    "shows \"3 / 12\" instead.";
constexpr const char* kPhotosTooltip = "JPEG photos of the exported file; the preview shows them as they are.";
constexpr const char* kEmojiTooltip = "Needs a color emoji font, such as Noto Color Emoji.";
constexpr const char* kEmbedFontsTooltip =
    "Puts the theme's font files into the EPUB whole, or its TrueType faces into the DOCX, which "
    "many font licences forbid.";

const ui::Rgba kWhite{255, 255, 255, 255};

std::vector<std::string> Names(const char* const* names, int count) {
    return std::vector<std::string>(names, names + count);
}

const char* DialogTitle(FileDialog kind) {
    switch (kind) {
    case FileDialog::OpenDocument: return "Open a document";
    case FileDialog::SaveMarkdown: return "Save Markdown";
    case FileDialog::ExportPdf: return "Export PDF";
    case FileDialog::ExportEpub: return "Export EPUB";
    case FileDialog::ExportDocx: return "Export DOCX";
    case FileDialog::ChooseTheme: return "Choose PDF theme file";
    case FileDialog::ChooseVault: return "Choose vault folder";
    case FileDialog::InsertPicture: return "Insert an image or PDF file";
    }
    return "";
}

// The index of the ladder value nearest `value`.
template <size_t N>
int Nearest(const float (&ladder)[N], double value, int fallback) {
    if (!(value > 0)) return fallback;
    int best = fallback;
    double bestDistance = 1e300;
    for (size_t i = 0; i < N; i++) {
        const double d = ladder[i] > value ? ladder[i] - value : value - ladder[i];
        if (d < bestDistance) {
            bestDistance = d;
            best = static_cast<int>(i);
        }
    }
    return best;
}

std::string LowerExtension(const std::string& path) {
    std::string ext = fs::u8path(path).extension().u8string();
    for (char& c : ext) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return ext;
}

// Whether a document takes the file as a picture, by its extension; a PDF file is one when it holds no Markdown.
bool IsPictureName(const std::string& path) {
    const std::string extension = LowerExtension(path);
    return extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".svg" || extension == ".pdf";
}

// `path` when it ends in `extension` (".pdf", ".epub" or ".docx", any case), else with it appended.
std::string WithExtension(std::string path, const char* extension) {
    if (LowerExtension(path) != extension) path += extension;
    return path;
}

// The worker's export format of ExportSettings::format.
ExportFormat WorkerFormat(int format) {
    if (format == ExportSettings::kEpub) return ExportFormat::Epub;
    if (format == ExportSettings::kDocx) return ExportFormat::Docx;
    return ExportFormat::Pdf;
}

const char* FormatExtension(ExportFormat format) {
    switch (format) {
    case ExportFormat::Epub: return ".epub";
    case ExportFormat::Docx: return ".docx";
    case ExportFormat::Pdf: break;
    }
    return ".pdf";
}

FileDialog ExportDialog(ExportFormat format) {
    switch (format) {
    case ExportFormat::Epub: return FileDialog::ExportEpub;
    case ExportFormat::Docx: return FileDialog::ExportDocx;
    case ExportFormat::Pdf: break;
    }
    return FileDialog::ExportPdf;
}

const char* ExportTooltip(ExportFormat format) {
    switch (format) {
    case ExportFormat::Epub: return "Export EPUB (Ctrl+E)";
    case ExportFormat::Docx: return "Export DOCX (Ctrl+E)";
    case ExportFormat::Pdf: break;
    }
    return "Export PDF (Ctrl+E)";
}

// `value` within [lo, hi]; NaN gives lo.
double Within(double value, double lo, double hi) {
    if (!(value > lo)) return lo;
    if (!(value < hi)) return hi;
    return value;
}

// The bytes `a` and `b` begin with alike, and (at most `limit`) end with alike: a reload replaces
// only what lies between. A block compare first, so a large unchanged document goes at memcmp's
// speed.
size_t CommonPrefix(std::string_view a, std::string_view b) {
    const size_t n = std::min(a.size(), b.size());
    constexpr size_t kBlock = 64;
    size_t i = 0;
    while (i + kBlock <= n && std::memcmp(a.data() + i, b.data() + i, kBlock) == 0) i += kBlock;
    while (i < n && a[i] == b[i]) i++;
    return i;
}

size_t CommonSuffix(std::string_view a, std::string_view b, size_t limit) {
    const size_t n = std::min(limit, std::min(a.size(), b.size()));
    constexpr size_t kBlock = 64;
    size_t i = 0;
    while (i + kBlock <= n &&
           std::memcmp(a.data() + a.size() - i - kBlock, b.data() + b.size() - i - kBlock, kBlock) == 0) {
        i += kBlock;
    }
    while (i < n && a[a.size() - 1 - i] == b[b.size() - 1 - i]) i++;
    return i;
}

bool Continuation(char c) {
    return (static_cast<unsigned char>(c) & 0xC0) == 0x80;
}

} // namespace

MainWindow::MainWindow(Platform& platform, const text::FontIndex* fontIndex, Hooks hooks,
                       BuildWorker::BuildFunction build)
    : platform_(platform), hooks_(std::move(hooks)), link_(std::make_shared<Link>()) {
    link_->owner = this;
    editor_.SetOnChanged([this] {
        doc_.modified = true;
        MarkPreviewDirty();
    });
    export_.imageCacheDirectory = platform_.ImageCacheDir().u8string();
    if (!fontIndex) {
        ownIndex_ = std::make_unique<text::FontIndex>();
        ownIndex_->Start();
    }
    fonts_ = std::make_unique<doc::FontLibrary>(fontIndex ? *fontIndex : *ownIndex_);
    worker_ = std::make_unique<BuildWorker>(
        platform_, *fonts_, [this](PreviewReady ready) { OnPreview(std::move(ready)); },
        [this](ExportFinished finished) { OnExport(std::move(finished)); }, std::move(build));
    // A note, picture or PDF file the preview shows changed on disk: build it again.
    worker_->SetOnFilesChanged([this] { MarkPreviewDirty(); });
    worker_->SetOnDocumentChanged([this](DocumentChange change) { OnDocumentChanged(change); });
    preview_ = std::make_unique<PreviewPages>(platform_, fontIndex, [this] {
        if (hooks_.requestFrame) hooks_.requestFrame();
    });
    flow_ = std::make_unique<FlowView>(platform_, *fonts_, editor_, [this] {
        if (hooks_.requestFrame) hooks_.requestFrame();
    });
    // A parsed preview starts rendering the pages in view on the worker's thread (the worker
    // stops before the preview goes).
    worker_->SetPrefetch([preview = preview_.get()](const std::shared_ptr<const pdf::PdfFile>& pdf, int generation) {
        return preview->Prefetch(pdf, generation);
    });
    loader_ = std::make_unique<DocumentLoader>(
        platform_, [this](DocumentLoaded loaded) { OnLoaded(std::move(loaded)); },
        [this](ImageCopied copied) { OnImageCopied(std::move(copied)); },
        [this](NotesListed listed) { OnNotesListed(std::move(listed)); },
        [this](MediaCopied copied) { OnMediaCopied(std::move(copied)); });
    SetOmarchyAvailable(platform_.OmarchyThemeDir().has_value());
}

MainWindow::~MainWindow() {
    link_->alive = false;
    if (budgetTimer_ != 0) platform_.CancelTimer(budgetTimer_);
    // The workers stop before the window they call back goes; the build in flight is cancelled.
    // The build worker goes before the preview it prefetches into.
    loader_.reset();
    worker_.reset();
    preview_.reset();
    flow_.reset();
}

// ---- Settings ----

void MainWindow::LoadSettings(const ui::SettingsFile& file) {
    themeSetting_ = file.GetString("ui.theme", kThemeOmarchy);
    if (themeSetting_.empty()) themeSetting_ = kThemeOmarchy;
    editor_.SetZoomIndex(Nearest(ui::kEditorZoomLadder, file.GetDouble("ui.editorZoom", 1.0), ui::kEditorZoomDefault));
    previewZoom_ = Nearest(kPreviewZoomLadder, file.GetDouble("ui.previewZoom", 1.0), kPreviewZoomDefault);
    double ratio = file.GetDouble("ui.splitRatio", 0.5);
    if (!(ratio >= 0.2 && ratio <= 0.8)) ratio = ratio > 0.8 ? 0.8 : (ratio < 0.2 ? 0.2 : 0.5);   // NaN: 0.5
    splitRatio_ = static_cast<float>(ratio);
    optionsVisible_ = file.GetBool("ui.optionsVisible", false);
    syncScroll_ = file.GetBool("ui.syncScroll", true);
    editor_.SetSyntaxColors(file.GetBool("ui.syntaxColors", true));
    colorEmoji_ = file.GetBool("ui.colorEmoji", false);
    // Before the first text is wrapped and the first pages are laid out.
    editor_.SetEmoji(colorEmoji_);
    fonts_->SetEmoji(colorEmoji_);
    lastDirectory_ = file.GetString("ui.lastDirectory");
    export_.Load(file);
    popup_.SetWikiLinks(export_.dialect == ExportSettings::kObsidian);
    editor_.SetWikiLinks(export_.dialect == ExportSettings::kObsidian);
    flow_->Page().SetObsidian(export_.dialect == ExportSettings::kObsidian);
    export_.imageCacheDirectory = platform_.ImageCacheDir().u8string();
}

void MainWindow::StoreSettings(ui::SettingsFile& file) const {
    file.SetString("ui.theme", themeSetting_);
    file.SetDouble("ui.editorZoom", ui::kEditorZoomLadder[editor_.ZoomIndex()]);
    file.SetDouble("ui.previewZoom", kPreviewZoomLadder[previewZoom_]);
    file.SetDouble("ui.splitRatio", splitRatio_);
    file.SetBool("ui.optionsVisible", optionsVisible_);
    file.SetBool("ui.syncScroll", syncScroll_);
    file.SetBool("ui.syntaxColors", editor_.SyntaxColors());
    file.SetBool("ui.colorEmoji", colorEmoji_);
    if (lastDirectory_.empty() || !file.SetString("ui.lastDirectory", lastDirectory_)) file.Erase("ui.lastDirectory");
    export_.Store(file);
}

void MainWindow::SetOmarchyAvailable(bool available) {
    omarchy_ = available;
    themeItems_ = ThemeMenuItems(available);
}

void MainWindow::SetWikiLinks(bool on) {
    editor_.SetWikiLinks(on);
    flow_->Page().SetObsidian(on);
    if (on == popup_.WikiLinks()) return;
    popup_.SetWikiLinks(on);
    if (!on) {
        popup_.SetHeadings({});
        popup_.SetNotes({});
        notesFolder_.clear();
    }
    // The next build collects the headings.
    MarkPreviewDirty();
}

void MainWindow::SetSyncScroll(bool on) {
    syncScroll_ = on;
    if (on) {
        leader_ = ScrollLeader::Editor;
        syncPreviewNow_ = true;
    }
    hooks_.settingsChanged();
    Dirty();
}

void MainWindow::SetColorEmoji(bool on) {
    colorEmoji_ = on;
    if (on && emojiMissing_) SayEmojiMissing();
    hooks_.settingsChanged();
    Dirty();
}

// ---- Status ----

void MainWindow::SetStatus(std::string text, StatusKind kind, bool fromPreview) {
    Dirty();
    const double now = platform_.NowMs();
    if (fromPreview && kind == StatusKind::Info && !status_.empty() && now < statusHeldUntil_) {
        laterStatus_ = std::move(text);
        return;
    }
    laterStatus_.clear();
    // What is only on its way ("Opening ...") says nothing once it is done.
    const bool passing = text.size() >= 3 && text.compare(text.size() - 3, 3, "\xE2\x80\xA6") == 0;
    statusHeldUntil_ = fromPreview || passing ? 0 : now + kStatusHoldMs;
    status_ = std::move(text);
    statusKind_ = kind;
    statusFromPreview_ = fromPreview;
}

void MainWindow::SetNotice(std::string text) {
    notice_ = std::move(text);
    Dirty();
}

std::string MainWindow::ShownStatus(StatusKind* kind) const {
    StatusKind shownKind = statusKind_;
    std::string shown = status_;
    if (statusFromPreview_ || status_.empty()) {
        if (!export_.themeError.empty()) {
            shown = "Theme file: " + export_.themeError;
            shownKind = StatusKind::Warning;
        } else if (!notice_.empty()) {
            shown = notice_;
            shownKind = StatusKind::Warning;
        }
    }
    if (kind) *kind = shownKind;
    return shown;
}

std::string MainWindow::Title() const {
    return (doc_.modified ? "* " : "") + doc_.displayName + " - RayoMD";
}

// ---- The frame ----

void MainWindow::TakeEmoji(ui::Context& ctx) {
    const bool on = RAYOMD_EMOJI && colorEmoji_ && !emojiMissing_;
    if (on != (emoji_ != nullptr)) {
        emoji_.reset();
        if (on) {
            emoji_ = std::make_unique<ui::EmojiPictures>(
                [this](std::function<void()> task) { platform_.PostToUi(std::move(task)); },
                [this] {
                    if (hooks_.requestFrame) hooks_.requestFrame();
                },
                [this] {
                    emojiMissing_ = true;
                    SayEmojiMissing();
                    if (hooks_.requestFrame) hooks_.requestFrame();
                });
        }
    }
    editor_.SetEmoji(on);
    if (on != fonts_->Emoji()) {
        fonts_->SetEmoji(on);
        if (export_.format != ExportSettings::kPdf) MarkPreviewDirty();
    }
    ctx.SetEmoji(emoji_.get());
    if (emoji_) emoji_->BeginFrame();
}

void MainWindow::SayEmojiMissing() {
    SetStatus("No color emoji font (install Noto Color Emoji)", StatusKind::Warning);
}

void MainWindow::Frame(ui::Context& ctx) {
    dirty_ = false;
    inFrame_ = true;
    TakeEmoji(ctx);
    RectF win = ctx.WindowRect();
    // Back in the window: the files the preview shows may have changed meanwhile.
    if (ctx.WindowFocused() != windowFocused_) {
        windowFocused_ = ctx.WindowFocused();
        worker_->SetFocused(windowFocused_);
    }
    const bool csd = platform_.NeedsClientDecorations();
    if (csd && !platform_.IsMaximized()) ResizeEdges(ctx);
    if (csd) Header(ctx, ui::CutTop(win, kHeaderHeight));
    Footer(ctx, ui::CutBottom(win, kFooterHeight));
    if (optionsVisible_) Options(ctx, ui::CutRight(win, kOptionsWidth));

    // Editor | splitter | preview. The panes keep clear of the splitter's 6 px grip, whose sides
    // take their colours.
    const ui::DerivedColors& colors = ctx.GetTokens().colors;
    bool splitMoved = false;
    const float split = ui::Splitter(ctx, "##split", win, splitRatio_, &splitMoved);
    if (splitMoved) hooks_.settingsChanged();
    const RectF editorRect{win.x, win.y, std::max(0.0f, split - 3 - win.x), win.h};
    RectF previewRect{split + 4, win.y, std::max(0.0f, win.Right() - split - 4), win.h};
    const RectF barRect = ui::CutTop(previewRect, kPreviewBarHeight);
    ctx.FillRect({split - 3, win.y, 3, win.h}, colors.windowBackground);
    ctx.FillRect({split + 1, win.y, 3, win.h}, colors.previewBackground);

    // A double click on the preview last frame: the caret goes to its line, shown where the
    // click was unless the synced view shows it already.
    if (editorReveal_) {
        const ui::TextBuffer& buffer = editor_.Buffer();
        if (buffer.LineCount() > 0) {
            const size_t line =
                static_cast<size_t>(Within(editorReveal_->line, 0, static_cast<double>(buffer.LineCount() - 1)));
            // Before Select, which moves the view it holds (Frame takes it back).
            const float shown = editor_.ScrollY();
            editor_.Select(buffer.LineStart(line), buffer.LineStart(line));
            const float rowTop = editor_.ScrollYOfLine(static_cast<double>(line));
            const float view = editor_.ViewHeight();
            if (!(syncScroll_ && rowTop >= shown + 0.1f * view && rowTop + editor_.LineHeight() <= shown + 0.9f * view)) {
                editor_.ScrollTo(rowTop - (editorReveal_->viewY + kPreviewBarHeight - ui::kEditorPadTop), true, ctx.NowMs());
            }
        }
        editorReveal_.reset();
        editorScrollNext_.reset();
    } else if (editorScrollNext_) {
        editor_.ScrollTo(*editorScrollNext_, false, ctx.NowMs());
        editorScrollNext_.reset();
    }
    if (focusEditor_) {
        ctx.SetFocus(ctx.MakeId("##texteditor"));
        focusEditor_ = false;
    }
    // The popup list at the caret takes its keys first; the editor keeps the focus.
    const bool editorKeys = ctx.IsFocused(editor_.WidgetId()) && !prompt_.open && !pathPrompt_.open;
    popup_.BeforeEditor(ctx, editor_, editorKeys);
    const int zoomBefore = editor_.ZoomIndex();
    editor_.Frame(ctx, editorRect);
    if (editor_.ZoomIndex() != zoomBefore) hooks_.settingsChanged();
    popup_.AfterEditor(ctx, editor_, editorRect, editorKeys);
    if (popup_.TakeWikiLinkOpened()) RefreshNoteNames();
    if (popup_.TakePictureAsked()) AskPicture();
    if (!faults_.unknown.empty() && TypedName() != typedName_) ShowFaults(false);
    // Typing, a press, the wheel or keys in the editor: it leads. A press shows its line in the
    // preview, at the caret's height (the panes start at the same y).
    if ((editor_.Revision() != revisionSeen_ && !pageFocused_) || editor_.UserScrolled() || editor_.PressedThisFrame()) {
        leader_ = ScrollLeader::Editor;
    }
    if (editor_.PressedThisFrame() && !sourceMap_.Empty()) {
        const ui::TextBuffer& buffer = editor_.Buffer();
        previewReveal_ = PreviewReveal{sourceMap_.PageOfLine(buffer, static_cast<double>(buffer.LineOf(editor_.Caret()))),
                                       editor_.CaretRect().y - kPreviewBarHeight};
    }
    if (syncScroll_ && leader_ == ScrollLeader::Editor && editor_.ScrollY() != lastEditorScroll_ && !sourceMap_.Empty()) {
        syncPreviewNow_ = true;
    }
    PreviewBar(ctx, barRect);
    PreviewPane(ctx, previewRect);

    Prompts(ctx);
    Shortcuts(ctx);
    ctx.SetTitle(Title());
    inFrame_ = false;
    lastEditorScroll_ = editor_.ScrollY();
    revisionSeen_ = editor_.Revision();
    // The caret came to an empty place on the page, or left one.
    if (export_.format == ExportSettings::kDocx && (pageFocused_ || ghost_.at != doc::kNoSource) && !previewInFlight_ && !previewDirty_ &&
        (pageFocused_ ? flow_->Page().GhostOf().at : doc::kNoSource) != ghost_.at) {
        previewDirty_ = true;
    }
    if (emoji_) emoji_->EndFrame();
    // This frame's edits are all in: build them.
    MaybeStartPreview();
    if (dirty_) ctx.RequestAnimation();
}

void MainWindow::ResizeEdges(ui::Context& ctx) {
    const float w = ctx.Width(), h = ctx.Height(), e = kResizeEdge, c = 2 * kResizeEdge;
    struct Zone {
        const char* id;
        RectF rect;
        Edge edge;
        Cursor cursor;
    };
    // Corners first: they take a press before the sides they overlap.
    const Zone zones[] = {
        {"##resize-tl", {0, 0, c, c}, Edge::TopLeft, Cursor::ResizeNWSE},
        {"##resize-tr", {w - c, 0, c, c}, Edge::TopRight, Cursor::ResizeNESW},
        {"##resize-bl", {0, h - c, c, c}, Edge::BottomLeft, Cursor::ResizeNESW},
        {"##resize-br", {w - c, h - c, c, c}, Edge::BottomRight, Cursor::ResizeNWSE},
        {"##resize-t", {0, 0, w, e}, Edge::Top, Cursor::ResizeV},
        {"##resize-b", {0, h - e, w, e}, Edge::Bottom, Cursor::ResizeV},
        {"##resize-l", {0, 0, e, h}, Edge::Left, Cursor::ResizeH},
        {"##resize-r", {w - e, 0, e, h}, Edge::Right, Cursor::ResizeH},
    };
    // Above the window's widgets, so they take no pointer in the edges.
    ctx.PushLayer(ui::kLayerPopup);
    for (const Zone& zone : zones) {
        const ui::Interaction in = ctx.Interact(ctx.MakeId(zone.id), zone.rect);
        if (in.hovered || in.held) ctx.SetCursor(zone.cursor);
        if (in.pressed) {
            platform_.StartResize(zone.edge);
            ctx.ClearActive();   // the compositor has the pointer now; no release may follow
        }
        ctx.Block(zone.rect);
    }
    ctx.PopLayer();
}

void MainWindow::Header(ui::Context& ctx, RectF rect) {
    const ui::Tokens& t = ctx.GetTokens();
    ctx.FillRect({rect.x, rect.Bottom() - 1, rect.w, 1}, t.colors.hairline);
    RectF row = rect;
    ui::CutRight(row, 4);
    auto button = [&](const char* id, ui::Icon icon) {
        const RectF strip = ui::CutRight(row, kIconHit);
        ui::CutRight(row, 4);
        return ui::IconButton(ctx, id, icon, {strip.x, rect.y + (rect.h - kIconHit) / 2, kIconHit, kIconHit}, {},
                              ui::IconStyle::Text);
    };
    if (button("##close", ui::Icon::Close)) RequestClose();
    if (button("##maximize", ui::Icon::Maximize)) platform_.ToggleMaximize();
    if (button("##minimize", ui::Icon::Minimize)) platform_.Minimize();
    // The rest drags the window; a double click maximizes.
    const ui::Interaction in = ctx.Interact(ctx.MakeId("##header"), row);
    if (in.pressed) {
        if (in.clickCount == 2) platform_.ToggleMaximize();
        else platform_.StartMove();
        ctx.ClearActive();
    }
    const float side = rect.Right() - row.Right();
    ctx.DrawTextInRect(Title(), {rect.x + side, rect.y, std::max(0.0f, rect.w - 2 * side), rect.h},
                       ctx.FontSize(t.font.body), t.colors.text, ui::Align::Center);
}

void MainWindow::Footer(ui::Context& ctx, RectF rect) {
    const ui::Tokens& t = ctx.GetTokens();
    ctx.FillRect({rect.x, rect.y, rect.w, 1}, t.colors.hairline);
    // 16 px icons 12 px apart from 12 px in: hit areas of 28 side by side.
    float x = rect.x + kFooterMargin - (kIconHit - 16) / 2;
    const float y = rect.y + (rect.h - kIconHit) / 2;
    auto next = [&] {
        const RectF r{x, y, kIconHit, kIconHit};
        x += kIconHit;
        return r;
    };
    if (ui::IconButton(ctx, "##open", ui::Icon::Open, next(), "Open (Ctrl+O)")) Guarded(Action::OpenDialog);
    if (ui::IconButton(ctx, "##save", ui::Icon::Save, next(), "Save (Ctrl+S)")) Save(false);
    const char* exportTip = ExportTooltip(WorkerFormat(export_.format));
    if (ui::IconButton(ctx, "##export", ui::Icon::Export, next(), exportTip, ui::IconStyle::Accent)) Export(false);
    if (ui::IconButton(ctx, "##insert", ui::Icon::Insert, next(), "Insert (Ctrl+I)")) {
        popup_.OpenInsert();
        focusEditor_ = true;
        Dirty();
    }
    if (ui::IconButton(ctx, "##options", ui::Icon::Options, next(), "Options (Ctrl+,)")) {
        optionsVisible_ = !optionsVisible_;
        hooks_.settingsChanged();
        Dirty();
    }
    const float statusX = x - (kIconHit - 16) / 2 + kFooterMargin;

    const float small = ctx.FontSize(t.font.bodySmall);
    const std::string counts = std::to_string(stats_.words) + " words \xC2\xB7 " + std::to_string(stats_.lines) + " lines";
    const float countsWidth = ctx.TextWidth(counts, small);
    const float countsX = rect.Right() - kFooterMargin - countsWidth;
    ctx.DrawTextInRect(counts, {countsX, rect.y, countsWidth, rect.h}, small, t.colors.mutedText);

    if (!laterStatus_.empty()) {
        if (ctx.NowMs() >= statusHeldUntil_) SetStatus(std::move(laterStatus_), StatusKind::Info, true);
        else ctx.WakeAt(statusHeldUntil_);
    }
    StatusKind kind = StatusKind::Info;
    const std::string status = ShownStatus(&kind);
    if (!status.empty()) {
        const ui::Rgba color = kind == StatusKind::Error     ? t.colors.error
                               : kind == StatusKind::Warning ? t.colors.warning
                                                             : t.colors.mutedText;
        const RectF room{statusX, rect.y, std::max(0.0f, countsX - kFooterMargin - statusX), rect.h};
        ctx.DrawTextInRect(status, room, small, color);
        // What a narrow window cuts off, under the pointer.
        const ui::Id id = ctx.MakeId("##status");
        if (ctx.Interact(id, room).hovered && ctx.TextWidth(status, small) > room.w) ui::Tooltip(ctx, id, room, status);
    }
}

void MainWindow::Options(ui::Context& ctx, RectF rect) {
    const ui::Tokens& t = ctx.GetTokens();
    ctx.FillRect({rect.x, rect.y, 1, rect.h}, t.colors.hairline);
    const RectF viewport{rect.x + 1, rect.y, std::max(0.0f, rect.w - 1), rect.h};
    const float pad = static_cast<float>(t.spacing.panelPadding);
    const float offset = ui::BeginScrollArea(ctx, "##options", viewport);
    float height = 0;
    OptionsContent(ctx, {viewport.x + pad, viewport.y + pad - offset, std::max(0.0f, viewport.w - 2 * pad), 1e6f},
                   height);
    ui::EndScrollArea(ctx, height + 2 * pad);
}

void MainWindow::OptionsContent(ui::Context& ctx, RectF column, float& height) {
    const ui::Tokens& t = ctx.GetTokens();
    const float top = column.y;
    const float rowH = static_cast<float>(t.spacing.controlHeight);
    const float gap = static_cast<float>(t.spacing.rowGap);
    const float numberWidth = static_cast<float>(t.spacing.numberFieldWidth);
    bool changed = false;
    auto row = [&] {
        const RectF r = ui::CutTop(column, rowH);
        ui::CutTop(column, gap);
        return r;
    };
    auto labeled = [&](std::string_view label) {
        RectF r = row();
        ui::Label(ctx, label, ui::CutLeft(r, kOptionsLabelWidth));
        return r;
    };
    auto number = [&](RectF r) { return RectF{r.x, r.y, std::min(numberWidth, r.w), r.h}; };
    auto check = [&](const char* label, bool& value) { changed |= ui::Checkbox(ctx, label, value, row()); };

    static const std::vector<std::string> styles = Names(ExportSettings::kStyleNames, ExportSettings::kStyleCount);
    static const std::vector<std::string> margins = Names(ExportSettings::kMarginNames, ExportSettings::kMarginCount);
    static const std::vector<std::string> sizes = Names(ExportSettings::kPageSizeNames, ExportSettings::kPageSizeCount);
    static const std::vector<std::string> breaks = Names(ExportSettings::kPageBreakNames, ExportSettings::kPageBreakCount);
    static const std::vector<std::string> dialects = Names(ExportSettings::kDialectNames, ExportSettings::kDialectCount);
    static const std::vector<std::string> footnotes =
        Names(ExportSettings::kFootnotesNames, ExportSettings::kFootnotesCount);
    static const std::vector<std::string> embeds = Names(ExportSettings::kEmbedsNames, ExportSettings::kEmbedsCount);
    static const std::vector<std::string> linked =
        Names(ExportSettings::kLinkedNotesNames, ExportSettings::kLinkedNotesCount);
    static const std::vector<std::string> accessible = Names(ExportSettings::kPdfUaNames, ExportSettings::kPdfUaCount);
    static const std::vector<std::string> photos = Names(ExportSettings::kPhotosNames, ExportSettings::kPhotosCount);
    bool exportOnly = false;  // an option the preview does not use changed
    const bool obsidian = export_.dialect == ExportSettings::kObsidian;
    // Only what the format has: an EPUB has no pages, and what makes a PDF a PDF is a PDF's.
    const bool pdf = export_.format == ExportSettings::kPdf;
    const bool paged = export_.format != ExportSettings::kEpub;

    // Document.
    ui::SectionHeader(ctx, "Document", column, true);
    if (ui::Dropdown(ctx, "##dialect", export_.dialect, dialects, labeled("Markdown"))) {
        SetWikiLinks(export_.dialect == ExportSettings::kObsidian);
        changed = true;
    }
    ctx.BeginDisabled(!obsidian);
    changed |= ui::Dropdown(ctx, "##embeds", export_.embeds, embeds, labeled("Embeds"));
    check("Hide #tags", export_.hideTags);
    ctx.EndDisabled();
    // The vault: where embedded and linked notes are found (Obsidian's embeds, and linked notes
    // in either dialect).
    ctx.BeginDisabled(!obsidian && export_.linkedNotes == ExportSettings::kLinkedOff);
    {
        std::string name =
            export_.vaultFolder.empty() ? std::string() : fs::u8path(export_.vaultFolder).filename().u8string();
        if (name.empty()) name = export_.vaultFolder;
        ui::TextField(ctx, "##vaultFolder", name, labeled("Vault"), "Document's folder", true);
        RectF r = row();
        ui::CutLeft(r, kOptionsLabelWidth);
        const char* choose = "Choose\xE2\x80\xA6##vault";
        if (ui::Button(ctx, choose, ui::CutLeft(r, ui::ButtonWidth(ctx, choose)))) ChooseVaultFolder();
        ui::CutLeft(r, static_cast<float>(t.spacing.sm));
        if (!export_.vaultFolder.empty() &&
            ui::IconButton(ctx, "##clearVault", ui::Icon::Close, ui::CutLeft(r, kIconHit),
                           "Use the document's folder")) {
            export_.vaultFolder.clear();
            changed = true;
        }
    }
    ctx.EndDisabled();
    if (paged) {
        changed |= ui::Dropdown(ctx, "##style", export_.style, styles, labeled("Style"));
        changed |= ui::Dropdown(ctx, "##margin", export_.margin, margins, labeled("Margins"));
        if (export_.margin == ExportSettings::kCustomMargin) {
            changed |= ui::NumberField(ctx, "##marginInches", export_.customMarginInches, ExportSettings::kMinMarginInches,
                                       ExportSettings::kMaxMarginInches, 0.05, 2, " in", number(labeled("")));
        }
        changed |= ui::Dropdown(ctx, "##pageSize", export_.pageSize, sizes, labeled("Page size"));
        const bool custom = export_.pageSize == ExportSettings::kCustomPage;
        // One long page has no landscape.
        ctx.BeginDisabled(custom && export_.autoHeight);
        check("Landscape", export_.landscape);
        ctx.EndDisabled();
        if (custom) {
            changed |= ui::NumberField(ctx, "##pageWidth", export_.customWidthMm, ExportSettings::kMinPageMm,
                                       ExportSettings::kMaxPageMm, 1, 1, " mm", number(labeled("Width")));
            ctx.BeginDisabled(export_.autoHeight);
            changed |= ui::NumberField(ctx, "##pageHeight", export_.customHeightMm, ExportSettings::kMinPageMm,
                                       ExportSettings::kMaxPageMm, 1, 1, " mm", number(labeled("Height")));
            ctx.EndDisabled();
            check("Auto height", export_.autoHeight);
        }
        changed |= ui::Dropdown(ctx, "##footnotes", export_.footnotes, footnotes, labeled("Footnotes"));
    }
    {
        std::string name = export_.themeFile.empty() ? std::string() : fs::u8path(export_.themeFile).filename().u8string();
        ui::TextField(ctx, "##themeFile", name, labeled("Theme file"), "None", true);
        RectF r = row();
        ui::CutLeft(r, kOptionsLabelWidth);
        const char* choose = "Choose\xE2\x80\xA6##theme";
        if (ui::Button(ctx, choose, ui::CutLeft(r, ui::ButtonWidth(ctx, choose)))) ChooseThemeFile();
        ui::CutLeft(r, static_cast<float>(t.spacing.sm));
        if (!export_.themeFile.empty() &&
            ui::IconButton(ctx, "##clearTheme", ui::Icon::Close, ui::CutLeft(r, kIconHit), "Clear the theme file")) {
            export_.themeFile.clear();
            export_.themeError.clear();
            export_.theme = TinyPdf::PdfTheme();
            changed = true;
        }
        if (!export_.themeError.empty()) {
            const float size = ctx.FontSize(t.font.bodySmall);
            const float lineH = ctx.SnapToDevice(1.4f * size);
            for (std::string_view line : ui::WrapText(ctx, export_.themeError, size, column.w)) {
                ctx.DrawTextInRect(line, ui::CutTop(column, lineH), size, t.colors.error);
            }
            ui::CutTop(column, gap);
        }
    }

    // Contents.
    ui::SectionHeader(ctx, "Contents", column);
    check("Table of contents", export_.toc);
    ctx.BeginDisabled(!export_.toc);
    double depth = export_.tocDepth;
    if (ui::NumberField(ctx, "##tocDepth", depth, ExportSettings::kMinTocDepth, ExportSettings::kMaxTocDepth, 1, 0, "",
                        number(labeled("Depth")))) {
        export_.tocDepth = static_cast<int>(depth);
        changed = true;
    }
    ctx.EndDisabled();
    check("Number headings", export_.numberHeadings);
    ctx.BeginDisabled(!export_.numberHeadings);
    double numberDepth = export_.numberDepth;
    if (ui::NumberField(ctx, "##numberDepth", numberDepth, ExportSettings::kMinNumberDepth,
                        ExportSettings::kMaxNumberDepth, 1, 0, "", number(labeled("Depth")))) {
        export_.numberDepth = static_cast<int>(numberDepth);
        changed = true;
    }
    ctx.EndDisabled();
    changed |= ui::Dropdown(ctx, "##pageBreakBefore", export_.pageBreakBefore, breaks, labeled("Page breaks"));
    if (paged) {
        const RectF r = row();
        changed |= ui::Checkbox(ctx, "Page numbers", export_.pageNumbers, r);
        ui::Tooltip(ctx, ctx.MakeId("Page numbers"), r, kPageNumbersTooltip);
    }
    check("Highlight code", export_.highlightCode);
    check("Mermaid diagrams", export_.diagrams);
    if (pdf && RAYOMD_EMOJI) {
        const RectF r = row();
        changed |= ui::Checkbox(ctx, "Color emoji", export_.colorEmoji, r);
        ui::Tooltip(ctx, ctx.MakeId("Color emoji"), r, kEmojiTooltip);
    }

    // Output.
    ui::SectionHeader(ctx, "Output", column);
    {
        const RectF r = labeled("Photos");
        exportOnly |= ui::Dropdown(ctx, "##photos", export_.photos, photos, r);
        ui::Tooltip(ctx, ctx.MakeId("##photos"), r, kPhotosTooltip);
    }
    if (pdf) {
        changed |= ui::Dropdown(ctx, "##pdfua", export_.pdfua, accessible, labeled("PDF/UA"));
        // What PDF/UA-2 is written in, PDF 2.0, has no PDF/A-3.
        check(export_.pdfua == ExportSettings::kUa2 ? "PDF/A-4" : "PDF/A-3b", export_.pdfa);
        check("Compress", export_.compress);
        check("Fast images", export_.fastImages);
        const RectF r = row();
        changed |= ui::Checkbox(ctx, "Embed Markdown source", export_.embedSource, r);
        ui::Tooltip(ctx, ctx.MakeId("Embed Markdown source"), r, kEmbedTooltip);
    } else if (!export_.themeFile.empty()) {
        const RectF r = row();
        exportOnly |= ui::Checkbox(ctx, "Embed theme fonts", export_.embedFonts, r);
        ui::Tooltip(ctx, ctx.MakeId("Embed theme fonts"), r, kEmbedFontsTooltip);
    }
    check("Black text for printing", export_.blackText);
#ifdef _WIN32
    check("URL images", export_.urlImages);
#endif
    check("Open after export", export_.openAfterExport);
    // The export only: the preview stays the note itself.
    exportOnly |= ui::Dropdown(ctx, "##linkedNotes", export_.linkedNotes, linked, labeled("Linked notes"));
    ctx.BeginDisabled(export_.linkedNotes == ExportSettings::kLinkedOff);
    exportOnly |= ui::Checkbox(ctx, "Backlinks", export_.backlinks, row());
    ctx.EndDisabled();

    // Interface.
    ui::SectionHeader(ctx, "Interface", column);
    int theme = ThemeMenuIndex(themeSetting_);
    if (ui::Dropdown(ctx, "##theme", theme, themeItems_, labeled("Theme"))) {
        themeSetting_ = ThemeSettingOf(theme, omarchy_);
        hooks_.settingsChanged();
        if (hooks_.themeChanged) hooks_.themeChanged();
        Dirty();
    }
    bool sync = syncScroll_;
    if (ui::Checkbox(ctx, "Sync scrolling", sync, row())) SetSyncScroll(sync);
    bool syntax = editor_.SyntaxColors();
    if (ui::Checkbox(ctx, "Syntax colors", syntax, row())) {
        editor_.SetSyntaxColors(syntax);
        hooks_.settingsChanged();
        Dirty();
    }
    if (RAYOMD_EMOJI) {
        const char* const label = "Color emoji##interface";
        const RectF r = row();
        bool emoji = colorEmoji_;
        if (ui::Checkbox(ctx, label, emoji, r)) SetColorEmoji(emoji);
        ui::Tooltip(ctx, ctx.MakeId(label), r, kEmojiTooltip);
    }

    height = column.y - top;
    if (changed) {
        OptionsChanged();
    } else if (exportOnly) {
        hooks_.settingsChanged();
        Dirty();
    }
}

int MainWindow::PageCount() const {
    return shownFormat_ == ExportFormat::Pdf ? preview_->PageCount() : flow_->PageCount();
}

double MainWindow::PageWidthPt(int page) const {
    return shownFormat_ == ExportFormat::Pdf ? preview_->PageWidthPt(page) : flow_->PageWidthPt(page);
}

double MainWindow::PageHeightPt(int page) const {
    return shownFormat_ == ExportFormat::Pdf ? preview_->PageHeightPt(page) : flow_->PageHeightPt(page);
}

void MainWindow::SetFormat(int format) {
    if (format == export_.format) return;
    export_.format = format;
    hooks_.settingsChanged();
    MarkPreviewDirty();
    Dirty();
}

void MainWindow::PreviewBar(ui::Context& ctx, RectF rect) {
    const ui::Tokens& t = ctx.GetTokens();
    ctx.FillRect(rect, t.colors.previewBackground);
    ctx.FillRect({rect.x, rect.Bottom() - 1, rect.w, 1}, t.colors.hairline);
    const float height = static_cast<float>(t.spacing.controlHeight);
    RectF row{rect.x + kPageMargin, rect.y + (rect.h - 1 - height) / 2, std::max(0.0f, rect.w - 2 * kPageMargin), height};
    row.x = ctx.SnapToDevice(row.x);
    row.y = ctx.SnapToDevice(row.y);
    const float part = std::max(48.0f, ctx.TextWidth("DOCX", ctx.FontSize(t.font.body)) + 2 * static_cast<float>(t.spacing.controlPaddingX));
    int format = export_.format;
    if (ui::Segmented(ctx, "##format", format, ExportSettings::kFormatNames, ExportSettings::kFormatCount,
                      ui::CutLeft(row, ctx.SnapToDevice(part * ExportSettings::kFormatCount)))) {
        SetFormat(format);
    }
    if (export_.format == ExportSettings::kDocx && shownFormat_ == ExportFormat::Docx) {
        ui::CutLeft(row, static_cast<float>(t.spacing.xxl));
        PageTools(ctx, row);
    }
}

void MainWindow::PageTools(ui::Context& ctx, RectF row) {
    PageEditor& page = flow_->Page();
    const PageEditor::State state = page.StateAt();
    if (pageFocused_ && ctx.Pointer().pressed[0] && ctx.Hovered(row)) ctx.KeepFocus();
    ctx.BeginDisabled(!state.editable);
    static const std::vector<std::string> blocks = {"Text", "Heading 1", "Heading 2", "Heading 3", "Heading 4", "Heading 5", "Heading 6", "Quote", "Code"};
    constexpr float kBlocksWidth = 112, kGroupGap = 8;
    using Style = PageEditor::Style;
    using Block = PageEditor::Block;
    if (row.w >= kBlocksWidth) {
        int block = state.block <= Block::Code ? static_cast<int>(state.block) : 0;
        if (ui::Dropdown(ctx, "##block", block, blocks, ui::CutLeft(row, kBlocksWidth))) {
            page.Set(static_cast<Block>(block));
            focusPage_ = true;
            Dirty();
        }
        ui::CutLeft(row, kGroupGap);
    }
    const auto tool = [&](const char* id, ui::Icon icon, const char* tip, bool on) {
        if (row.w < kIconHit) return false;
        if (!ui::IconToggle(ctx, id, icon, ui::CutLeft(row, kIconHit), tip, on)) return false;
        focusPage_ = true;
        Dirty();
        return true;
    };
    ctx.BeginDisabled(!state.styled);
    if (tool("##bold", ui::Icon::Bold, "Bold (Ctrl+B)", state.styles[0])) page.Toggle(Style::Bold);
    if (tool("##italic", ui::Icon::Italic, "Italic (Ctrl+I)", state.styles[1])) page.Toggle(Style::Italic);
    if (tool("##underline", ui::Icon::Underline, "Underline (Ctrl+U)", state.styles[2])) page.Toggle(Style::Underline);
    if (tool("##strike", ui::Icon::Strike, "Strikethrough", state.styles[3])) page.Toggle(Style::Strike);
    if (tool("##code", ui::Icon::Code, "Code", state.styles[4])) page.Toggle(Style::Code);
    if (tool("##link", ui::Icon::Link, "Link (Ctrl+K)", state.link)) AskLink();
    ctx.EndDisabled();
    ui::CutLeft(row, kGroupGap);
    if (tool("##bullets", ui::Icon::Bullets, "Bulleted list (Ctrl+Shift+8)", state.block == Block::Bullets)) page.Set(Block::Bullets);
    if (tool("##numbers", ui::Icon::Numbers, "Numbered list (Ctrl+Shift+7)", state.block == Block::Numbers)) page.Set(Block::Numbers);
    if (tool("##tasks", ui::Icon::Tasks, "Task list (Ctrl+Shift+9)", state.block == Block::Tasks)) page.Set(Block::Tasks);
    ctx.EndDisabled();
}

void MainWindow::AskLink() {
    if (pathPrompt_.open || prompt_.open) return;
    pathPrompt_.open = true;
    pathPrompt_.focus = true;
    pathPrompt_.title = "Link address";
    pathPrompt_.text = flow_->Page().LinkTarget();
    pathPrompt_.mayBeEmpty = true;
    pathPrompt_.onChosen = [this](std::string target) {
        flow_->Page().SetLink(target);
        focusPage_ = true;
    };
    Dirty();
}

ui::RectF MainWindow::OnScreen(int page, float x, float y) const {
    if (page < 0 || static_cast<size_t>(page) >= pageTops_.size()) return {};
    const float scale = pageWidth_ / static_cast<float>(PageWidthPt(page));
    return {pageX_ + x * scale, previewTop_ - previewOffset_ + pageTops_[static_cast<size_t>(page)] + y * scale, scale, scale};
}

// The rows of a page's image `widthPx` across that are in view, from its device rectangle: for a page out of
// view, an empty range at its edge nearest the view.
static PreviewPages::Want WantOf(int page, const gfx::RectI& d, const gfx::RectI& view, int widthPx) {
    const int64_t height = std::max(0, d.Height()), width = std::max(1, d.Width());
    const auto row = [&](int at) {
        return static_cast<int>(std::min<int64_t>(std::max<int64_t>(at - d.y0, 0), height) * widthPx / width);
    };
    return PreviewPages::Want{page, row(view.y0), row(view.y1)};
}

void MainWindow::PreviewPane(ui::Context& ctx, RectF rect) {
    const ui::Tokens& t = ctx.GetTokens();
    ctx.FillRect(rect, t.colors.previewBackground);

    // Ctrl+wheel zooms, keeping the page at the top of the view where it is.
    float pixels = 0;
    previewZoomWheel_ += ctx.ConsumeWheel(rect, pixels, true) + pixels / ui::SmoothScroll::kNotchStep;
    int zoom = previewZoom_;
    while (previewZoomWheel_ <= -1) {
        zoom++;
        previewZoomWheel_ += 1;
    }
    while (previewZoomWheel_ >= 1) {
        zoom--;
        previewZoomWheel_ -= 1;
    }
    zoom = std::min(std::max(zoom, 0), kPreviewZoomCount - 1);
    if (zoom != previewZoom_) {
        if (!anchor_) anchor_ = ViewAnchor(false);
        previewZoom_ = zoom;
        hooks_.settingsChanged();
    }

    // The layout: pages centred, (pane width - 32) x zoom wide, 16 px around and between them. An EPUB's
    // sheets reflow: the zoom is their text's size, and they are as wide as the pane lets them.
    const int count = PageCount();
    const bool flow = shownFormat_ != ExportFormat::Pdf;
    float pageW = std::max(16.0f, ctx.SnapToDevice((rect.w - 2 * kPageMargin) * kPreviewZoomLadder[previewZoom_]));
    const float sheetScale = kSheetPixels * kPreviewZoomLadder[previewZoom_];
    const float sheet = std::max(120.0f, std::min(kSheetWidthPt, (rect.w - 2 * kPageMargin) / sheetScale));
    if (sheet > sheetWidth_ + 0.25f || sheet < sheetWidth_ - 0.25f) {
        sheetWidth_ = sheet;
        sheetChanged_ = true;
    }
    if (shownFormat_ == ExportFormat::Epub && count > 0) pageW = ctx.SnapToDevice(static_cast<float>(PageWidthPt(0)) * sheetScale);
    pageTops_.resize(static_cast<size_t>(count));
    pageHeights_.resize(static_cast<size_t>(count));
    float y = kPageMargin;
    for (int i = 0; i < count; i++) {
        const double ratio = PageHeightPt(i) / PageWidthPt(i);
        const float h = std::max(1.0f, ctx.SnapToDevice(static_cast<float>(pageW * ratio)));
        pageTops_[static_cast<size_t>(i)] = y;
        pageHeights_[static_cast<size_t>(i)] = h;
        y += h + kPageMargin;
    }
    const float content = count > 0 ? y : 0;
    pageWidth_ = pageW;
    previewContent_ = content;
    previewView_ = rect.h;

    if (anchor_ && count > 0) {
        const int page = std::min(anchor_->page, count - 1);
        const size_t i = static_cast<size_t>(page);
        float target = page == anchor_->page ? pageTops_[i] + anchor_->fraction * pageHeights_[i] : content;
        if (anchor_->line >= 0 && !sourceMap_.Empty()) target = PreviewYOfPage(sourceMap_.PageOfLine(editor_.Buffer(), anchor_->line));
        ui::SmoothScroll& scroll = ui::ScrollAreaScroll(ctx, "##preview");
        scroll.SetMax(content - rect.h);
        scroll.JumpTo(target);
    }
    anchor_.reset();

    // The source sync's moves, made before the scroll area reads the position, so that neither
    // counts as the user's (targetBefore): the editor's view at once, then a revealed line eased
    // into the view unless the synced view shows it.
    ui::SmoothScroll& scroll = ui::ScrollAreaScroll(ctx, "##preview");
    scroll.SetMax(content - rect.h);
    if (syncPreviewNow_) {
        if (!sourceMap_.Empty() && count > 0) scroll.JumpTo(PreviewOffsetForEditor());
        syncPreviewNow_ = false;
    }
    if (previewReveal_) {
        if (previewReveal_->page >= 0 && count > 0) {
            const float target = PreviewYOfPage(previewReveal_->page);
            const float shown = scroll.Target();
            if (!(syncScroll_ && target >= shown + 0.1f * rect.h && target <= shown + 0.9f * rect.h)) {
                scroll.EaseTo(target - previewReveal_->viewY, ctx.NowMs());
            }
            flashPage_ = previewReveal_->page;
            flashUntil_ = ctx.NowMs() + kFlashMs;
            ctx.WakeAt(flashUntil_);
        }
        previewReveal_.reset();
    }
    // The keys for the page, and its caret kept in view.
    if (focusPage_ && flow) {
        ctx.SetFocus(ctx.MakeId("##flowpage"));
        focusPage_ = false;
    }
    if (flow && count > 0) {
        const float pointPx = pageW / static_cast<float>(PageWidthPt(0));
        const uint64_t revision = editor_.Revision(), moves = flow_->Page().Moves();
        const bool follow = flow_->Keys(ctx, rect, rect.h / pointPx);
        if (editor_.Revision() != revision || flow_->Page().Moves() != moves) leader_ = ScrollLeader::Preview;
        int page = 0;
        float top = 0, height = 0;
        if (follow && flow_->CaretPlace(page, top, height)) {
            const float y0 = pageTops_[static_cast<size_t>(page)] + top * pointPx, y1 = y0 + height * pointPx;
            const float margin = std::min(48.0f, rect.h / 4), shown = scroll.Target();
            if (y0 - margin < shown) scroll.JumpTo(y0 - margin);
            else if (y1 + margin > shown + rect.h) scroll.JumpTo(y1 + margin - rect.h);
            Dirty();
        }
    }
    pageFocused_ = flow && flow_->Focused(ctx);
    const float targetBefore = scroll.Target();

    const float offset = ui::BeginScrollArea(ctx, "##preview", rect, content);
    previewOffset_ = offset;
    const float pageX = ctx.SnapToDevice(rect.x + (rect.w - pageW) / 2);
    pageX_ = pageX;
    previewTop_ = rect.y;
    // The page of the jump marker, while it shows.
    const int flashIndex =
        ctx.NowMs() < flashUntil_ && count > 0 ? static_cast<int>(Within(flashPage_, 0, count - 1)) : -1;
    const int widthPx = std::max(1, static_cast<int>(pageW * ctx.Scale() + 0.5));
    const gfx::RectI view = ctx.ToDevice(rect);
    std::vector<int> visible;
    wanted_.clear();
    if (flow) flow_->BeginFrame();
    for (int i = 0; i < count; i++) {
        const size_t k = static_cast<size_t>(i);
        const float top = rect.y - offset + pageTops_[k];
        if (top + pageHeights_[k] <= rect.y) continue;
        if (top >= rect.Bottom()) break;
        visible.push_back(i);
        const RectF page{pageX, top, pageW, pageHeights_[k]};
        ctx.StrokeRect({page.x - 1, page.y - 1, page.w + 2, page.h + 2}, 1, t.colors.hairline);
        ctx.FillRect(page, kWhite);
        if (flow) {
            ctx.PushClip(page);
            flow_->DrawPage(ctx, i, page);
            ctx.PopClip();
        } else {
            if (const gfx::Image* image = preview_->Image(i)) ctx.DrawImage(*image, page);
            const gfx::RectI device = ctx.ToDevice(page);
            preview_->Strips(i, strips_);
            if (!strips_.empty()) DrawStrips(ctx, page, device, view);
            wanted_.push_back(WantOf(i, device, view, widthPx));
        }
        if (i == flashIndex) {
            // A bar in the page's left margin beside the line, 16 points high (at least 12 px).
            const float at = static_cast<float>(Within(flashPage_ - i, 0, 1)) * pageHeights_[k];
            const float pointPx = static_cast<float>(pageW / PageWidthPt(i));
            ctx.FillRect({pageX + 6, top + at - 2, 4, std::max(12.0f, 16 * pointPx)}, t.colors.accent);
        }
    }
    ui::EndScrollArea(ctx, content);
    // The wheel or the thumb moved it: the preview leads.
    if (scroll.Target() != targetBefore) leader_ = ScrollLeader::Preview;
    // A double click on a page puts the editor's caret on the line shown there (the next frame).
    // After the scroll area, so that its thumb keeps its presses. A DOCX's page takes the pointer itself, an
    // EPUB's its links.
    std::vector<FlowView::PageRect> shownPages;
    if (flow) {
        for (const int i : visible) {
            const size_t k = static_cast<size_t>(i);
            shownPages.push_back({i, {pageX, rect.y - offset + pageTops_[k], pageW, pageHeights_[k]}});
        }
        const FlowView::Pointed pointed = flow_->Pointer(ctx, rect, shownPages);
        if (pointed.scroll != 0) scroll.AddPixels(pointed.scroll);
        if (pointed.page) {
            scroll.EaseTo(PreviewYOfPage(*pointed.page) - kPageMargin, ctx.NowMs());
            Dirty();
        }
        if (pointed.reveal) {
            editor_.Select(pointed.reveal->first, pointed.reveal->second);
            focusEditor_ = true;
            Dirty();
        }
    }
    const bool doubled = shownFormat_ != ExportFormat::Docx && ctx.Pointer().pressed[0] && ctx.Pointer().clickCount == 2 && ctx.Hovered(rect);
    if (!flow) ctx.Interact(ctx.MakeId("##pages"), rect);
    if (doubled && !sourceMap_.Empty()) {
        const ui::PointerInput& pointer = ctx.Pointer();
        for (const int i : visible) {
            const size_t k = static_cast<size_t>(i);
            const float top = rect.y - offset + pageTops_[k];
            if (!RectF{pageX, top, pageW, pageHeights_[k]}.Contains(pointer.pressX, pointer.pressY)) continue;
            const double page = i + (pointer.pressY - top) / pageHeights_[k];
            editorReveal_ = EditorReveal{sourceMap_.LineOfPage(editor_.Buffer(), page), pointer.pressY - rect.y};
            leader_ = ScrollLeader::Preview;
            focusEditor_ = true;
            Dirty();
            break;
        }
    }

    // The newest build is on screen, and nothing asked for is on its way.
    const bool newest = count > 0 && !visible.empty() && !previewDirty_ && !previewInFlight_ && !loading_ &&
                        shownGeneration_ == requestedGeneration_ && shownFormat_ == WorkerFormat(export_.format);
    settled_ = flow ? newest && flow_->Settled() && !(shownFormat_ == ExportFormat::Epub && sheetChanged_)
                    : RequestPages(ctx, rect, visible, pageX, offset, widthPx) && newest;
    // The preview leads: the editor follows in the next frame.
    if (syncScroll_ && leader_ == ScrollLeader::Preview && !sourceMap_.Empty() && offset != lastPreviewOffset_) {
        editorScrollNext_ = EditorScrollForPreview(offset);
        Dirty();
    }
    lastPreviewOffset_ = offset;
}

bool MainWindow::RequestPages(ui::Context& ctx, RectF rect, const std::vector<int>& visible, float pageX, float offset, int widthPx) {
    const gfx::RectI view = ctx.ToDevice(rect);
    // The visible pages, the one nearest the middle of the view first, then their neighbours.
    const float middle = offset + rect.h / 2;
    std::stable_sort(wanted_.begin(), wanted_.end(), [&](const PreviewPages::Want& a, const PreviewPages::Want& b) {
        const auto distance = [&](int i) {
            const size_t k = static_cast<size_t>(i);
            const float center = pageTops_[k] + pageHeights_[k] / 2;
            return center > middle ? center - middle : middle - center;
        };
        return distance(a.page) < distance(b.page);
    });
    const size_t shown = wanted_.size();
    if (!visible.empty()) {
        const auto neighbour = [&](int i) {
            const size_t k = static_cast<size_t>(i);
            wanted_.push_back(WantOf(i, ctx.ToDevice({pageX, rect.y - offset + pageTops_[k], pageWidth_, pageHeights_[k]}), view, widthPx));
        };
        for (int d = 1; d <= 2; d++) {
            if (visible.front() - d >= 0) neighbour(visible.front() - d);
            if (visible.back() + d < PageCount()) neighbour(visible.back() + d);
        }
    }
    // Images the cache had are drawn in the next frame: this one is not settled.
    const bool assigned = preview_->Request(wanted_, widthPx);
    if (assigned) Dirty();

    bool current = !assigned && preview_->Generation() == shownGeneration_;
    for (size_t v = 0; v < shown; v++) {
        const PreviewPages::Want& w = wanted_[v];
        current = current && preview_->Current(w.page, widthPx, w.top, w.bottom);
    }
    return current;
}

void MainWindow::DrawStrips(ui::Context& ctx, RectF page, const gfx::RectI& device, const gfx::RectI& view) {
    // A strip's rows at its width map to device rows by the page's device width: at the width
    // drawn now one to one, so strips meet on whole pixels with no seam.
    const double scale = ctx.Scale();
    bool clipped = false;
    for (const PreviewPages::Strip& strip : strips_) {
        const int64_t across = device.Width();
        const int y0 = device.y0 + static_cast<int>(int64_t(strip.top) * across / strip.widthPx);
        const int y1 = device.y0 + static_cast<int>(int64_t(strip.top + strip.image->height) * across / strip.widthPx);
        if (y1 <= std::max(view.y0, device.y0) || y0 >= std::min(view.y1, device.y1)) continue;
        // The last strip of a taller page of an earlier build stops at the page's bottom.
        if (y1 > device.y1 && !clipped) {
            ctx.PushClip(page);
            clipped = true;
        }
        ctx.DrawImage(*strip.image, {page.x, static_cast<float>(y0 / scale), page.w, static_cast<float>((y1 - y0) / scale)});
    }
    if (clipped) ctx.PopClip();
}

void MainWindow::Prompts(ui::Context& ctx) {
    if (prompt_.open) {
        const char* when = prompt_.action == Action::Close ? "closing"
                           : prompt_.action == Action::New ? "starting a new document"
                                                           : "opening another file";
        const std::string body = "Save changes to " + doc_.displayName + " before " + when + "?";
        const ui::ModalButton buttons[] = {
            {"Save", true, Key::S, true, false},
            {"Discard", false, Key::D, false, false},
            {"Cancel", false, Key::C, false, true},
        };
        const int chosen = ui::MessageModal(ctx, "##unsaved", "Unsaved changes", body, buttons, 3);
        if (chosen >= 0) {
            const Action action = prompt_.action;
            const std::string path = prompt_.path;
            prompt_ = {};
            Dirty();
            if (chosen == 0) {
                Save(false, [this, action, path] { Proceed(action, path); });
            } else if (chosen == 1) {
                Proceed(action, path);
            }
        }
    }
    if (pathPrompt_.open) {
        const RectF body = ui::BeginModal(ctx, "##pathPrompt", pathPrompt_.title, ui::TextFieldHeight(ctx));
        if (pathPrompt_.focus) {
            ctx.SetFocus(ctx.MakeId("##path"));
            pathPrompt_.focus = false;
        }
        ui::TextField(ctx, "##path", pathPrompt_.text, body);
        const ui::ModalButton buttons[] = {
            {"OK", true, Key::None, true, false},
            {"Cancel", false, Key::None, false, true},
        };
        const int chosen = ui::EndModal(ctx, buttons, 2);
        if (chosen == 1 || (chosen == 0 && (!pathPrompt_.text.empty() || pathPrompt_.mayBeEmpty))) {
            std::function<void(std::string)> onChosen = std::move(pathPrompt_.onChosen);
            std::string path = std::move(pathPrompt_.text);
            const bool link = pathPrompt_.mayBeEmpty;
            pathPrompt_ = {};
            (link ? focusPage_ : focusEditor_) = true;
            Dirty();
            if (chosen == 0 && onChosen) onChosen(std::move(path));
        }
    }
}

void MainWindow::Shortcuts(ui::Context& ctx) {
    constexpr uint8_t ctrl = kModCtrl;
    constexpr uint8_t ctrlShift = kModCtrl | kModShift;
    if (pageFocused_ && ctx.ConsumeKey(Key::K, ctrl)) AskLink();
    // Exact modifiers: Ctrl+Alt (AltGr) never matches.
    if (ctx.ConsumeKey(Key::O, ctrl)) Guarded(Action::OpenDialog);
    if (ctx.ConsumeKey(Key::N, ctrl)) Guarded(Action::New);
    if (ctx.ConsumeKey(Key::S, ctrl)) Save(false);
    if (ctx.ConsumeKey(Key::S, ctrlShift)) Save(true);
    if (ctx.ConsumeKey(Key::E, ctrl)) Export(false);
    if (ctx.ConsumeKey(Key::E, ctrlShift)) Export(true);
    if (ctx.ConsumeKey(Key::Comma, ctrl)) {
        optionsVisible_ = !optionsVisible_;
        hooks_.settingsChanged();
        Dirty();
    }
    int zoom = editor_.ZoomIndex();
    if (ctx.ConsumeKey(Key::Equal, ctrl) || ctx.ConsumeKey(Key::Equal, ctrlShift) || ctx.ConsumeKey(Key::Plus, ctrl) ||
        ctx.ConsumeKey(Key::Plus, ctrlShift)) {
        zoom++;
    }
    if (ctx.ConsumeKey(Key::Minus, ctrl)) zoom--;
    if (ctx.ConsumeKey(Key::Digit0, ctrl)) {
        zoom = ui::kEditorZoomDefault;
        if (previewZoom_ != kPreviewZoomDefault) {
            previewZoom_ = kPreviewZoomDefault;
            hooks_.settingsChanged();
            Dirty();
        }
    }
    zoom = std::min(std::max(zoom, 0), ui::kEditorZoomCount - 1);
    if (zoom != editor_.ZoomIndex()) {
        editor_.SetZoomIndex(zoom);
        hooks_.settingsChanged();
        Dirty();
    }
    if (ctx.ConsumeKey(Key::Q, ctrl)) RequestClose();
}

// ---- Actions ----

void MainWindow::RequestClose() { Guarded(Action::Close); }

void MainWindow::DropFile(const std::string& path) {
    if (IsPictureName(path)) {
        PlacePicture(path);
        return;
    }
    const std::string ext = LowerExtension(path);
    if (ext != ".md" && ext != ".markdown" && ext != ".txt" && !IsConvertible(fs::u8path(path))) {
        SetStatus("Not a Markdown, text, PDF, EPUB, DOCX or image file: " + fs::u8path(path).filename().u8string(),
                  StatusKind::Warning);
        if (hooks_.requestFrame) hooks_.requestFrame();
        return;
    }
    Guarded(Action::OpenPath, path);
}

void MainWindow::PlacePicture(const std::string& path) {
    const std::string document = doc_.SourcePath();
    const std::string name = fs::u8path(path).filename().u8string();
    // A PDF may hold its Markdown, which needs no document: the loader reads it.
    if (document.empty() && !IsPdfName(path)) {
        SetStatus(kSaveFirst, StatusKind::Warning);
    } else {
        // What tells a deck stands in its first lines.
        constexpr size_t kFrontMatterBytes = 65536;
        const std::string front = editor_.Buffer().Copy(0, std::min(kFrontMatterBytes, editor_.Buffer().Size()));
        const bool slides = TinyPdf::Internal::BuildsDeck(front, export_.ToPdfOptions({}, false));
        if (loader_->CopyImage(path, document, slides) == 0) {
            SetStatus("Cannot copy " + name + ": too many images are being copied", StatusKind::Warning);
        } else {
            SetStatus((document.empty() ? "Reading " : "Copying ") + name + "\xE2\x80\xA6", StatusKind::Info);
        }
    }
    if (hooks_.requestFrame) hooks_.requestFrame();
}

void MainWindow::AskPicture() {
    AskPath(FileDialog::InsertPicture, SuggestedFolder(), [this](std::string path) {
        if (IsPictureName(path)) {
            PlacePicture(path);
        } else {
            SetStatus("Not a PNG, JPEG, SVG or PDF file: " + fs::u8path(path).filename().u8string(), StatusKind::Warning);
        }
    });
}

void MainWindow::Guarded(Action action, std::string path) {
    if (prompt_.open || pathPrompt_.open) return;
    if (doc_.modified) {
        prompt_.open = true;
        prompt_.action = action;
        prompt_.path = std::move(path);
        Dirty();
        if (hooks_.requestFrame) hooks_.requestFrame();
        return;
    }
    Proceed(action, path);
}

void MainWindow::Proceed(Action action, const std::string& path) {
    switch (action) {
    case Action::Close:
        if (hooks_.quit) hooks_.quit();
        break;
    case Action::OpenDialog:
        ShowOpenDialog();
        break;
    case Action::OpenPath:
        Open(path);
        break;
    case Action::New:
        NewDocument();
        break;
    }
}

void MainWindow::NewDocument() {
    // A file still opening is not wanted any more.
    loadId_ = 0;
    loading_ = false;
    reloadId_ = 0;
    DropPreviewBuild();
    doc_.New();
    editor_.SetText({});
    popup_.Close();
    ResetNames();
    syncedRevision_ = editor_.Revision();
    WatchDocument();
    stats_ = DocumentStats();
    ResetSourceSync();
    std::string().swap(spareText_);   // sized for the document before
    for (const char* extension : {".pdf", ".epub", ".docx"}) exportTargets_.erase(extension);
    SetStatus({}, StatusKind::Info);
    focusEditor_ = true;
    PreviewNow();
    if (hooks_.requestFrame) hooks_.requestFrame();
}

void MainWindow::Open(const std::string& path) {
    DropPreviewBuild();
    loading_ = true;
    reloadId_ = 0;
    // Beside the images' cache.
    fs::path cache = platform_.ImageCacheDir();
    if (!cache.empty()) cache = cache.parent_path() / "opened";
    loadId_ = loader_->Load(path, std::move(cache));
    SetStatus("Opening " + fs::u8path(path).filename().u8string() + "\xE2\x80\xA6", StatusKind::Info);
    if (hooks_.requestFrame) hooks_.requestFrame();
}

void MainWindow::OnLoaded(DocumentLoaded loaded) {
    if (loaded.id == reloadId_) {
        OnReloaded(std::move(loaded));
        return;
    }
    if (loaded.id != loadId_) return;  // a later open or a new document replaced it
    loading_ = false;
    if (!loaded.ok) {
        SetStatus(loaded.status, StatusKind::Error);
        // The document stays; its preview build was dropped for the open, and a change of its file
        // told meanwhile was not taken: watched again from the stamp it has.
        WatchDocument();
        PreviewNow();
        if (hooks_.requestFrame) hooks_.requestFrame();
        return;
    }
    trace_.opened = std::chrono::steady_clock::now();
    doc_ = std::move(loaded.document);
    editor_.SetText(doc_.text);
    popup_.Close();
    ResetNames();
    syncedRevision_ = editor_.Revision();
    WatchDocument();
    stats_ = loaded.stats;
    ResetSourceSync();
    std::string().swap(spareText_);   // sized for the document before
    for (const char* extension : {".pdf", ".epub", ".docx"}) exportTargets_.erase(extension);
    Remember(loaded.path);
    SetStatus(loaded.status, StatusKind::Info);
    // A converted document is shown as what it was.
    const std::string extension = LowerExtension(doc_.origin);
    if (extension == ".epub" || extension == ".docx") {
        const int format = extension == ".epub" ? ExportSettings::kEpub : ExportSettings::kDocx;
        if (export_.format != format) {
            export_.format = format;
            hooks_.settingsChanged();
        }
    }
    focusEditor_ = true;
    PreviewNow();
    if (hooks_.requestFrame) hooks_.requestFrame();
}

void MainWindow::WatchDocument() {
    worker_->WatchDocument(doc_.filePath, doc_.stamp, ++watchGeneration_);
}

void MainWindow::OnDocumentChanged(DocumentChange change) {
    // Told of the file as it was watched before an open, a save or a reload; or a file is opening,
    // which replaces the document (a failed open watches it again).
    if (change.generation != watchGeneration_ || doc_.filePath.empty() || loading_) return;
    const std::string& name = doc_.displayName;
    switch (change.kind) {
    case DocumentChange::Kind::Changed:
        if (doc_.modified) {
            SetStatus(name + " changed on disk; not reloaded over the unsaved edits", StatusKind::Warning);
        } else {
            // A reload still reading is replaced, or its result dropped: this one is newer.
            reloadId_ = loader_->Load(doc_.filePath);
            reloads_++;
        }
        break;
    case DocumentChange::Kind::Gone:
        SetStatus(name + " was deleted or moved on disk; the text here is kept", StatusKind::Warning);
        break;
    case DocumentChange::Kind::NotRegular:
        SetStatus(name + " on disk is no longer a regular file; the text here is kept", StatusKind::Warning);
        break;
    }
    if (hooks_.requestFrame) hooks_.requestFrame();
}

void MainWindow::OnReloaded(DocumentLoaded loaded) {
    reloadId_ = 0;
    if (hooks_.requestFrame) hooks_.requestFrame();
    if (!loaded.ok || loaded.document.filePath != doc_.filePath) {
        // Unreadable now (gone again, too large, not UTF-8): the text here stays; the worker tells
        // the next change.
        if (!loaded.ok) SetStatus(loaded.status, StatusKind::Warning);
        return;
    }
    if (doc_.modified) {
        // Edited while it was read.
        SetStatus(doc_.displayName + " changed on disk; not reloaded over the unsaved edits", StatusKind::Warning);
        return;
    }
    // Only the bytes between the common start and end are replaced, as one undo group (a reload is
    // no edit of the user's, but Undo then brings back the text before it, as an edit); past the
    // undo limit the text is set as an open sets it, the history gone. Code points stay whole.
    const std::string& text = loaded.document.text;
    const std::string_view old = editor_.Text();
    const size_t oldSize = old.size();
    size_t prefix = CommonPrefix(old, text);
    while (prefix > 0 && ((prefix < old.size() && Continuation(old[prefix])) ||
                          (prefix < text.size() && Continuation(text[prefix])))) {
        prefix--;
    }
    size_t suffix = CommonSuffix(old, text, std::min(old.size(), text.size()) - prefix);
    while (suffix > 0 && Continuation(old[old.size() - suffix])) suffix--;
    const size_t removed = oldSize - prefix - suffix;
    const size_t inserted = text.size() - prefix - suffix;
    // The caret and the selection stay on their text: before the change as they were, after it
    // moved with it, inside it at its start. The view keeps its scroll offset (clamped).
    const auto keep = [&](size_t pos) {
        if (pos <= prefix) return pos;
        if (pos >= oldSize - suffix) return pos - oldSize + text.size();
        return prefix;
    };
    const size_t caret = keep(editor_.Caret());
    const size_t anchor = keep(editor_.Anchor());
    const float scroll = editor_.ScrollY();
    const bool same = removed + inserted == 0;
    if (removed + inserted > ui::TextEditor::kUndoLimitBytes) {
        editor_.SetText(text);
    } else if (!same) {
        editor_.Replace(prefix, removed, std::string_view(text).substr(prefix, inserted), 0);
    }
    if (!same) {
        editor_.Select(anchor, caret);
        editor_.ScrollTo(scroll, false, 0);
        popup_.Close();
    }
    doc_ = std::move(loaded.document);
    syncedRevision_ = editor_.Revision();
    stats_ = loaded.stats;
    WatchDocument();
    // Rewritten with the same text (touched, saved again): nothing to show.
    if (same) return;
    SetStatus("Reloaded " + doc_.displayName + ": it changed on disk", StatusKind::Info);
    MarkPreviewDirty();
}

void MainWindow::OnImageCopied(ImageCopied copied) {
    if (copied.holdsMarkdown) {
        SetStatus({}, StatusKind::Info);
        Guarded(Action::OpenPath, std::move(copied.path));
        return;
    }
    if (!copied.ok) {
        SetStatus(std::move(copied.status), copied.documentPath.empty() ? StatusKind::Warning : StatusKind::Error);
    } else if (copied.documentPath != doc_.SourcePath() || loading_) {
        // Another document is open now: the copy stays, the link is not put into it.
        SetStatus(copied.status + "; the document changed, so no link was inserted", StatusKind::Warning);
    } else {
        // At the caret; a selection made since the drop stays text.
        editor_.Replace(editor_.Caret(), 0, copied.markdown, copied.markdown.size());
        SetStatus(std::move(copied.status), StatusKind::Info);
    }
    if (hooks_.requestFrame) hooks_.requestFrame();
}

void MainWindow::ShowOpenDialog() {
    AskPath(FileDialog::OpenDocument, SuggestedFolder(), [this](std::string path) { Open(path); });
}

void MainWindow::Save(bool ask, std::function<void()> then) {
    if (!ask && !doc_.filePath.empty()) {
        if (SaveTo(doc_.filePath) && then) then();
        return;
    }
    AskPath(FileDialog::SaveMarkdown, SuggestedSavePath(), [this, then = std::move(then)](std::string path) mutable {
        if (!doc_.media) {
            if (SaveTo(path) && then) then();
            return;
        }
        // A converted document's pictures first, beside the file: the text saved links to them there.
        savingMedia_.id = loader_->CopyMediaOf(doc_.media, path);
        savingMedia_.media = doc_.media;
        savingMedia_.path = std::move(path);
        savingMedia_.then = std::move(then);
        SetStatus("Saving the pictures\xE2\x80\xA6", StatusKind::Info);
    });
}

void MainWindow::OnMediaCopied(MediaCopied copied) {
    if (copied.id != savingMedia_.id) return;
    const MediaSave save = std::move(savingMedia_);
    savingMedia_ = {};
    if (hooks_.requestFrame) hooks_.requestFrame();
    if (save.media != doc_.media) return;   // another document is open now
    if (!copied.ok) {
        SetStatus("Cannot save the pictures of " + doc_.displayName + ": " + copied.error, StatusKind::Error);
        return;
    }
    if (!copied.renamed.empty()) {
        const std::string old = editor_.CopyText();
        const std::string text = WithRenamedMedia(old, copied.renamed);
        if (text != old) {
            const size_t start = CommonPrefix(old, text);
            const size_t end = CommonSuffix(old, text, std::min(old.size(), text.size()) - start);
            const size_t caret = editor_.Caret(), anchor = editor_.Anchor();
            const auto keep = [&](size_t at) {
                return at <= start ? at : at >= old.size() - end ? at - old.size() + text.size() : start;
            };
            editor_.Replace(start, old.size() - start - end, std::string_view(text).substr(start, text.size() - start - end), 0);
            editor_.Select(keep(anchor), keep(caret));
        }
    }
    if (SaveTo(save.path) && save.then) save.then();
}

bool MainWindow::SaveTo(const std::string& path) {
    SyncText();
    const std::string before = doc_.filePath;
    std::string status;
    const bool ok = doc_.Save(path, status);
    SetStatus(status, ok ? StatusKind::Info : StatusKind::Error);
    if (ok) {
        Remember(path);
        // The file as saved is no change to reload; a reload still reading is older than it.
        reloadId_ = 0;
        WatchDocument();
        // Relative images now resolve from the new place.
        if (before != doc_.filePath) MarkPreviewDirty();
    }
    if (hooks_.requestFrame) hooks_.requestFrame();
    return ok;
}

void MainWindow::Export(bool ask) {
    const ExportFormat format = WorkerFormat(export_.format);
    const char* extension = export_.Extension();
    // A target for each document and format: an EPUB or DOCX export never goes to the PDF's file.
    const std::string key = (doc_.filePath.empty() ? doc_.origin : doc_.filePath) + extension;
    const auto found = exportTargets_.find(key);
    if (!ask && found != exportTargets_.end()) {
        StartExport(found->second, format);
        return;
    }
    AskPath(ExportDialog(format), found != exportTargets_.end() ? found->second : SuggestedExportPath(),
            [this, key, extension, format](std::string path) {
                path = WithExtension(std::move(path), extension);
                exportTargets_[key] = path;
                StartExport(path, format);
            });
}

void MainWindow::StartExport(const std::string& path, ExportFormat format) {
    SyncText();
    TinyPdf::PdfOptions options = export_.ToPdfOptions(doc_.SourcePath(), false);
    if (export_.themeFile.empty()) options.theme = TinyPdf::PdfTheme();
    // The worker reads the theme file; the preview build in flight, if any, waits for this.
    worker_->RequestExport(doc_.text, doc_.SourcePath(), std::move(options), WithExtension(path, FormatExtension(format)),
                           export_.openAfterExport, export_.themeFile, doc_.filePath.empty() ? 0 : export_.LinkDepth(), format);
}

void MainWindow::ChooseThemeFile() {
    AskPath(FileDialog::ChooseTheme, export_.themeFile.empty() ? SuggestedFolder() : export_.themeFile,
            [this](std::string path) {
                export_.themeFile = std::move(path);
                export_.themeError.clear();  // the next build reads the file and says
                OptionsChanged();
            });
}

void MainWindow::ChooseVaultFolder() {
    std::string suggested = export_.vaultFolder;
    if (suggested.empty() && !doc_.filePath.empty()) suggested = fs::u8path(doc_.filePath).parent_path().u8string();
    // A folder's suggestion ends with a separator: the dialog opens in it.
    suggested = suggested.empty() ? SuggestedFolder() : (fs::u8path(suggested) / "").u8string();
    AskPath(FileDialog::ChooseVault, suggested, [this](std::string path) {
        export_.vaultFolder = std::move(path);
        OptionsChanged();
    });
}

std::string MainWindow::NotesFolder() const {
    if (!export_.vaultFolder.empty()) return export_.vaultFolder;
    if (doc_.filePath.empty()) return {};
    return fs::u8path(doc_.filePath).parent_path().u8string();
}

void MainWindow::RefreshNoteNames() {
    const std::string folder = NotesFolder();
    if (folder != notesFolder_) {
        // Another folder's names are not this one's.
        popup_.SetNotes({});
        notesFolder_ = folder;
        notesListedAt_.reset();
    }
    if (folder.empty() || notesPending_) return;
    const auto now = std::chrono::steady_clock::now();
    if (notesListedAt_ && now - *notesListedAt_ < std::chrono::milliseconds(kNotesMaxAgeMs)) return;
    notesPending_ = true;
    loader_->ListNotes(folder);
}

void MainWindow::OnNotesListed(NotesListed listed) {
    notesPending_ = false;
    // The folder changed meanwhile: the next completion asks again.
    if (listed.folder != notesFolder_ || !popup_.WikiLinks()) return;
    notesListedAt_ = std::chrono::steady_clock::now();
    popup_.SetNotes(std::move(listed.names));
    if (hooks_.requestFrame) hooks_.requestFrame();
}

void MainWindow::AskPath(FileDialog kind, std::string suggested, std::function<void(std::string)> onChosen) {
    platform_.ShowFileDialog(kind, suggested,
                             [link = link_, kind, suggested, onChosen = std::move(onChosen)](FileDialogResult result) mutable {
        if (!link->alive) return;
        MainWindow& window = *link->owner;
        switch (result.kind) {
        case FileDialogResult::Chosen:
            if (!result.path.empty() && onChosen) onChosen(std::move(result.path));
            break;
        case FileDialogResult::Cancelled:
            break;
        case FileDialogResult::Unavailable:
            if (!window.pathPrompt_.open) {
                window.pathPrompt_.open = true;
                window.pathPrompt_.focus = true;
                window.pathPrompt_.title = DialogTitle(kind);
                window.pathPrompt_.text = std::move(suggested);
                window.pathPrompt_.onChosen = std::move(onChosen);
            }
            break;
        case FileDialogResult::Failed:
            window.SetStatus("File dialog failed", StatusKind::Error);
            break;
        }
        if (window.hooks_.requestFrame) window.hooks_.requestFrame();
    });
}

void MainWindow::OptionsChanged() {
    hooks_.settingsChanged();
    MarkPreviewDirty();
    Dirty();
}

void MainWindow::MarkPreviewDirty() {
    previewDirty_ = true;
    // Within a frame the build starts at its end; else a frame comes for it.
    if (!inFrame_ && hooks_.requestFrame) hooks_.requestFrame();
}

void MainWindow::PreviewNow() {
    previewDirty_ = true;
    MaybeStartPreview();
}

void MainWindow::MaybeStartPreview() {
    if (previewInFlight_ || loading_) return;
    const ExportFormat format = WorkerFormat(export_.format);
    if (!previewDirty_) {
        // The pane has another width: the EPUB shown is only laid out again.
        if (!sheetChanged_ || format != ExportFormat::Epub || shownFormat_ != format) return;
        sheetChanged_ = false;
        previewInFlight_ = true;
        worker_->RequestLayout(++requestedGeneration_, sheetWidth_);
        return;
    }
    previewDirty_ = false;
    sheetChanged_ = false;
    // An empty paragraph or item the caret is in shows on the page only with something in it.
    ghost_ = format == ExportFormat::Docx && pageFocused_ ? flow_->Page().GhostOf() : doc::Ghost();
    requestedRevision_ = editor_.Revision();
    previewInFlight_ = true;
    // The one copy of the text this build makes, into the storage of an earlier build's; doc_.text
    // is synced only where it is needed (saving, exporting).
    std::string text = std::move(spareText_);
    if (editor_.Revision() == syncedRevision_) {
        text.assign(doc_.text);
    } else {
        std::string_view head, tail;
        editor_.Buffer().Pieces(0, editor_.Buffer().Size(), head, tail);
        text.assign(head.data(), head.size());
        text.append(tail.data(), tail.size());
    }
    if (ghost_.at != doc::kNoSource) text.insert(ghost_.at, PageEditor::kGhost);
    TinyPdf::PdfOptions options = export_.ToPdfOptions(doc_.SourcePath(), true);
    if (export_.themeFile.empty()) options.theme = TinyPdf::PdfTheme();
    const int generation = ++requestedGeneration_;
    requestedAt_ = std::chrono::steady_clock::now();
    worker_->RequestPreview(std::move(text), doc_.SourcePath(), std::move(options), generation, export_.themeFile,
                            popup_.WikiLinks(), format, sheetWidth_, ghost_);
    if (budgetTimer_ != 0) platform_.CancelTimer(budgetTimer_);
    budgetTimer_ = platform_.StartTimer(kPreviewBudgetMs, [link = link_, generation] {
        if (!link->alive) return;
        MainWindow& window = *link->owner;
        window.budgetTimer_ = 0;
        if (!window.previewInFlight_ || window.requestedGeneration_ != generation) return;
        // Not built again before the next change.
        window.worker_->CancelPreview();
        window.SetStatus("Preview stopped: the document takes too long to build", StatusKind::Warning);
        window.statusHeldUntil_ = 0;   // the next preview's word is the last on it
        if (window.hooks_.requestFrame) window.hooks_.requestFrame();
    });
}

void MainWindow::DropPreviewBuild() {
    if (!previewInFlight_) return;
    worker_->CancelPreview();
    // Its result, cancelled or not (it may have finished first), is not shown.
    discardThrough_ = requestedGeneration_;
}

void MainWindow::SyncText() {
    if (editor_.Revision() == syncedRevision_) return;
    doc_.text = editor_.CopyText();
    syncedRevision_ = editor_.Revision();
}

void MainWindow::Remember(const std::string& path) {
    const std::string dir = fs::u8path(path).parent_path().u8string();
    if (!dir.empty() && dir != lastDirectory_) {
        lastDirectory_ = dir;
        hooks_.settingsChanged();
    }
}

std::string MainWindow::SuggestedFolder() const {
    const fs::path dir = lastDirectory_.empty() ? platform_.DocumentsDir() : fs::u8path(lastDirectory_);
    return (dir / "").u8string();
}

std::string MainWindow::SuggestedSavePath() const {
    if (!doc_.filePath.empty()) return doc_.filePath;
    if (!doc_.origin.empty()) return (fs::u8path(doc_.origin).parent_path() / fs::u8path(doc_.displayName)).u8string();
    const fs::path dir = lastDirectory_.empty() ? platform_.DocumentsDir() : fs::u8path(lastDirectory_);
    return (dir / fs::u8path(doc_.displayName)).u8string();
}

std::string MainWindow::SuggestedExportPath() const {
    if (!doc_.filePath.empty()) {
        const fs::path source = fs::u8path(doc_.filePath);
        return (source.parent_path() / source.stem()).u8string() + export_.Extension();
    }
    if (!doc_.origin.empty()) {
        const fs::path source = fs::u8path(doc_.origin);
        return (source.parent_path() / source.stem()).u8string() + export_.Extension();
    }
    return (platform_.DocumentsDir() / fs::u8path(doc_.displayName).stem()).u8string() + export_.Extension();
}

// ---- Results ----

std::optional<MainWindow::Anchor> MainWindow::ViewAnchor(bool byLine) const {
    if (pageTops_.empty()) return std::nullopt;
    // The first page whose bottom margin reaches below the top of the view.
    size_t i = 0;
    while (i + 1 < pageTops_.size() && pageTops_[i] + pageHeights_[i] + kPageMargin <= previewOffset_) i++;
    Anchor anchor;
    anchor.page = static_cast<int>(i);
    anchor.fraction = pageHeights_[i] > 0 ? (previewOffset_ - pageTops_[i]) / pageHeights_[i] : 0;
    if (byLine && previewOffset_ > kPageMargin) anchor.line = sourceMap_.LineOfPage(editor_.Buffer(), PageOfPreviewY(previewOffset_));
    return anchor;
}

// ---- Source sync ----

void MainWindow::ResetSourceSync() {
    sourceMap_ = SourceMap();
    leader_ = ScrollLeader::Editor;
    lastEditorScroll_ = -1;
    editorReveal_.reset();
    previewReveal_.reset();
    editorScrollNext_.reset();
    flashPage_ = -1;
}

float MainWindow::PreviewYOfPage(double page) const {
    if (pageTops_.empty()) return 0;
    const size_t count = pageTops_.size();
    const double at = Within(page, 0, static_cast<double>(count));
    const size_t p = std::min(static_cast<size_t>(at), count - 1);
    return pageTops_[p] + static_cast<float>(Within(at - static_cast<double>(p), 0, 1)) * pageHeights_[p];
}

double MainWindow::PageOfPreviewY(float y) const {
    if (pageTops_.empty()) return 0;
    // The last page whose top is at or above y; the first when y is above it.
    const auto above = std::upper_bound(pageTops_.begin(), pageTops_.end(), y);
    const size_t p = above == pageTops_.begin() ? 0 : static_cast<size_t>(above - pageTops_.begin()) - 1;
    const double into = pageHeights_[p] > 0 ? (y - pageTops_[p]) / pageHeights_[p] : 0;
    return static_cast<double>(p) + Within(into, 0, 1);
}

float MainWindow::PreviewOffsetForEditor() const {
    const ui::TextBuffer& buffer = editor_.Buffer();
    const float reference = PreviewYOfPage(sourceMap_.PageOfLine(buffer, 0.0));
    const float scrollY = editor_.ScrollY();
    float target = PreviewYOfPage(sourceMap_.PageOfLine(buffer, editor_.LineAtScrollY(scrollY))) - reference;
    const float previewMax = std::max(0.0f, previewContent_ - previewView_);
    const float editorMax = editor_.MaxScrollY();
    if (editorMax > 0 && scrollY > editorMax - editor_.ViewHeight()) {
        const float from = std::max(0.0f, editorMax - editor_.ViewHeight());
        target += (previewMax - target) * ((scrollY - from) / (editorMax - from));
    }
    return std::min(std::max(target, 0.0f), previewMax);
}

float MainWindow::EditorScrollForPreview(float offset) const {
    const ui::TextBuffer& buffer = editor_.Buffer();
    const float reference = PreviewYOfPage(sourceMap_.PageOfLine(buffer, 0.0));
    float target = editor_.ScrollYOfLine(sourceMap_.LineOfPage(buffer, PageOfPreviewY(offset + reference)));
    const float previewMax = std::max(0.0f, previewContent_ - previewView_);
    const float editorMax = editor_.MaxScrollY();
    if (previewMax > 0 && offset > previewMax - previewView_) {
        const float from = std::max(0.0f, previewMax - previewView_);
        target += (editorMax - target) * ((offset - from) / (previewMax - from));
    }
    return std::min(std::max(target, 0.0f), editorMax);
}

void MainWindow::ResetNames() {
    popup_.SetHeadings({});
    popup_.SetNames({});
    faults_ = TinyPdf::ReferenceFaults();
    typedName_.clear();
    editor_.SetFaults({}, {});
}

std::string MainWindow::TypedName() const {
    const ui::TextBuffer& buffer = editor_.Buffer();
    const size_t caret = editor_.Caret(), line = buffer.LineOf(caret);
    const size_t from = caret - std::min(caret - buffer.LineStart(line), ui::markdown::kLinePrefixBytes);
    const size_t to = caret + std::min(buffer.LineEnd(line) - caret, ui::markdown::kLinePrefixBytes);
    std::string name = ui::markdown::ReferenceNameAt(buffer.Copy(from, to - from), caret - from);
    return std::find(faults_.unknown.begin(), faults_.unknown.end(), name) != faults_.unknown.end() ? name : std::string();
}

void MainWindow::ShowFaults(bool fresh) {
    typedName_ = TypedName();
    std::vector<std::string> unknown;
    for (const std::string& name : faults_.unknown) {
        if (name != typedName_) unknown.push_back(name);
    }
    std::string status = previewStatus_;
    // `"fig:a", "tbl:b" and 3 more`
    const auto list = [](const std::vector<std::string>& names) {
        constexpr size_t kShown = 3;
        std::string text;
        for (size_t i = 0; i < std::min(names.size(), kShown); i++) text += (i > 0 ? ", \"" : "\"") + names[i] + "\"";
        return names.size() > kShown ? text + " and " + std::to_string(names.size() - kShown) + " more" : text;
    };
    if (!unknown.empty()) status += "; nothing is named " + list(unknown);
    if (!faults_.repeated.empty()) status += "; given twice: " + list(faults_.repeated);
    editor_.SetFaults(std::move(unknown), faults_.repeated);
    if (fresh || statusFromPreview_ || !laterStatus_.empty()) SetStatus(std::move(status), StatusKind::Info, true);
}

void MainWindow::OnPreview(PreviewReady ready) {
    // Its text's storage takes the next copy (the larger one is kept; not a dropped build's, of
    // the document before).
    if (ready.generation > discardThrough_ && ready.text.capacity() > spareText_.capacity()) {
        spareText_ = std::move(ready.text);
    }
    if (ready.generation == requestedGeneration_) {
        previewInFlight_ = false;
        if (budgetTimer_ != 0) {
            platform_.CancelTimer(budgetTimer_);
            budgetTimer_ = 0;
        }
    }
    // Cancelled, dropped, or older than the one shown: changes nothing but lets the next build
    // start.
    if (ready.buildError == TinyPdf::BuildError::Cancelled || ready.generation <= discardThrough_ ||
        ready.generation <= shownGeneration_) {
        MaybeStartPreview();
        return;
    }
    shownGeneration_ = ready.generation;
    if (!ready.layoutOnly) {
        shownBuildMs_ = ready.ms;
        if (ready.generation == requestedGeneration_) trace_.buildRequested = requestedAt_;
        trace_.shown = std::chrono::steady_clock::now();
        stats_ = ready.stats;
        if (popup_.WikiLinks()) popup_.SetHeadings(std::move(ready.headings));
        popup_.SetNames(std::move(ready.names));
        if (ready.themeFile == export_.themeFile) export_.themeError = std::move(ready.themeError);
    }
    if (ready.pdf || ready.layout) {
        // Keep the view on the page at its top, at the same place within it; on the same line where the
        // pages are others.
        const bool sameFormat = ready.format == shownFormat_;
        if (!anchor_) anchor_ = ViewAnchor(!sameFormat || ready.format == ExportFormat::Epub);
        shownFormat_ = ready.format;
        if (ready.pdf) preview_->SetDocument(std::move(ready.pdf), ready.generation, ready.pageKeys);
        else flow_->SetLayout(std::move(ready.layout), std::move(ready.map), requestedRevision_);
        sourceMap_ = std::move(ready.sourceMap);
        // The anchor keeps the view first; the editor, when it leads, then sets it.
        if (syncScroll_ && leader_ == ScrollLeader::Editor) syncPreviewNow_ = true;
        if (!ready.layoutOnly) {
            const char* const unit = ready.format == ExportFormat::Epub ? "chapter" : "page";
            std::string status = "Preview: " + Count(ready.pages, unit) + " in " + FormatMs(ready.ms);
            previewStatus_ = std::move(status) + ready.warnings;
            faults_ = std::move(ready.faults);
            ShowFaults(true);
        }
    } else {
        faults_ = TinyPdf::ReferenceFaults();
        editor_.SetFaults({}, {});   // those of a build before
        SetStatus("Preview failed: " + ready.error, StatusKind::Error, true);
    }
    // Typed while it built: the next build starts now.
    MaybeStartPreview();
    if (hooks_.requestFrame) hooks_.requestFrame();
}

void MainWindow::OnExport(ExportFinished finished) {
    if (finished.themeFile == export_.themeFile) export_.themeError = std::move(finished.themeError);
    SetStatus(std::move(finished.message), finished.ok ? StatusKind::Info : StatusKind::Error);
    if (hooks_.requestFrame) hooks_.requestFrame();
}

} // namespace rgui
