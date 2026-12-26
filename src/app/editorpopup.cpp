// SPDX-License-Identifier: Apache-2.0
#include "app/editorpopup.h"

#include "ui/textbuffer.h"
#include "ui/widgets.h"

#include <algorithm>
#include <ctime>
#include <iterator>
#include <utility>

namespace rgui {

namespace {

namespace md = ui::markdown;

constexpr const char* kPopupId = "##editorPopup";

constexpr size_t kMaxTypedCaption = 200;
constexpr const char* kTable = "|   |   |   |\n|---|---|---|\n|   |   |   |\n|   |   |   |";
constexpr const char* kPicture = "image.png";   // where a new figure's file goes

const char* const kCalloutLabels[] = {"Note", "Tip", "Important", "Warning", "Caution"};

// Whether the line starting at `lineStart` lies in a fenced code block (so a fence typed there
// closes it or is code): md::InsideFence over at most kFenceScanBytes before the line, from the
// first whole line in them. Past that window the scan starts as if outside a block.
bool InFence(const ui::TextBuffer& buffer, size_t lineStart) {
    const size_t from = lineStart > md::kFenceScanBytes ? lineStart - md::kFenceScanBytes : 0;
    std::string before = buffer.Copy(from, lineStart - from);
    if (from > 0) {
        const size_t nl = before.find('\n');
        before.erase(0, nl == std::string::npos ? before.size() : nl + 1);
    }
    return md::InsideFence(before);
}

// Whether [from, to) holds text other than blanks; past kLinePrefixBytes it counts as text.
bool TextIn(const ui::TextBuffer& buffer, size_t from, size_t to) {
    if (to <= from) return false;
    if (to - from > md::kLinePrefixBytes) return true;
    return md::HasText(buffer.Copy(from, to - from));
}

std::string Today() {
    char stamp[16] = "";
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    const bool haveTime = localtime_s(&local, &now) == 0;
#else
    const bool haveTime = localtime_r(&now, &local) != nullptr;
#endif
    if (haveTime) std::strftime(stamp, sizeof stamp, "%Y-%m-%d", &local);
    return stamp;
}

} // namespace

// `block` goes on lines of its own with the caret at `caret` in it (kBeforeClose: at the end of the line before
// the block's last), or below it with `after`.
struct EditorPopup::InsertEntry {
    static constexpr size_t kBeforeClose = static_cast<size_t>(-1);
    const char* label;
    Insert what;
    const char* block;
    size_t caret;
    bool after;
};
const EditorPopup::InsertEntry EditorPopup::kInsertEntries[] = {
    {"Page break", Insert::Block, "\\pagebreak", 0, true},
    {"Table of contents", Insert::Block, "[TOC]", 0, true},
    {"Image or PDF file\xE2\x80\xA6", Insert::Picture, nullptr, 0, false},
    {"Table", Insert::Block, kTable, 2, false},
    {"Table with a caption\xE2\x80\xA6", Insert::Table, nullptr, 0, false},
    {"Figure with a caption\xE2\x80\xA6", Insert::Figure, nullptr, 0, false},
    {"Reference\xE2\x80\xA6", Insert::Reference, nullptr, 0, false},
    {"Callout\xE2\x80\xA6", Insert::Callout, nullptr, 0, false},
    {"Mermaid flowchart", Insert::Block,
     "```mermaid\nflowchart TD\n    A[Start] --> B{Choice}\n    B -->|Yes| C[Done]\n    B -->|No| A\n```", InsertEntry::kBeforeClose,
     false},
    {"Mermaid sequence diagram", Insert::Block, "```mermaid\nsequenceDiagram\n    Alice->>Bob: Hello\n    Bob-->>Alice: Hi\n```",
     InsertEntry::kBeforeClose, false},
    {"Math block", Insert::Block, "$$\n\n$$", 3, false},
    {"Named equation\xE2\x80\xA6", Insert::Equation, nullptr, 0, false},
    {"Code block", Insert::Code, "```\n\n```", 3, false},
    {"Front matter", Insert::FrontMatter, nullptr, 0, false},
    // `***`, not `---`: on the first line `---` would open front matter.
    {"Horizontal rule", Insert::Block, "***", 0, true},
};

void EditorPopup::SetHeadings(std::vector<std::string> headings) {
    headings_ = std::move(headings);
    if (mode_ == Mode::Completion && kind_ == md::Completion::WikiLink) {
        WikiLinkCandidates();
        Filter(filter_);
    }
}

void EditorPopup::SetNotes(std::vector<std::string> notes) {
    notes_ = std::move(notes);
    if (mode_ == Mode::Completion && kind_ == md::Completion::WikiLink) {
        WikiLinkCandidates();
        Filter(filter_);
    }
}

void EditorPopup::SetNames(std::vector<md::DocumentName> names) {
    names_ = std::move(names);
    if (!ListsNames()) return;
    NameCandidates();
    Filter(filter_);
}

void EditorPopup::NameCandidates() {
    all_.clear();
    const size_t count = std::min(names_.size(), md::kMaxNames);   // the first ones
    all_.reserve(count);
    for (size_t i = 0; i < count; i++) all_.push_back(names_[i].name);
}

void EditorPopup::WikiLinkCandidates() {
    all_.clear();
    all_.reserve((embed_ ? 0 : headings_.size()) + notes_.size());
    if (!embed_) {
        for (const std::string& heading : headings_) all_.push_back("#" + heading);
    }
    all_.insert(all_.end(), notes_.begin(), notes_.end());
}

void EditorPopup::OpenInsert() {
    mode_ = Mode::Insert;
    kind_ = md::Completion::None;
    all_.clear();
    for (const InsertEntry& entry : kInsertEntries) all_.emplace_back(entry.label);
    filter_.clear();
    Filter(filter_);
    reset_ = true;
}

void EditorPopup::OpenNext(Mode mode) {
    mode_ = mode;
    if (mode == Mode::Callout) all_.assign(std::begin(kCalloutLabels), std::end(kCalloutLabels));
    else if (mode == Mode::Reference) NameCandidates();
    filter_.clear();
    Filter(filter_);
    reset_ = true;
}

void EditorPopup::Close() {
    mode_ = Mode::Closed;
    kind_ = md::Completion::None;
    all_.clear();
    items_.clear();
    rows_.clear();
    filter_.clear();
}

void EditorPopup::Reset(ui::Context& ctx) {
    if (!reset_) return;
    ui::ResetPopupList(ctx, kPopupId);
    reset_ = false;
}

void EditorPopup::Filter(const std::string& filter) {
    items_.clear();
    rows_.clear();
    complete_ = false;
    if (mode_ == Mode::Caption) {
        // A row for each name the caption's words make.
        const char* const kind = wanted_ == Insert::Figure ? "fig" : wanted_ == Insert::Table ? "tbl" : "eq";
        const char* const otherwise = wanted_ == Insert::Figure ? "figure" : wanted_ == Insert::Table ? "table" : "equation";
        all_ = md::ProposeNames(kind, filter, otherwise, names_);
        const std::string words = !filter.empty() ? filter : wanted_ == Insert::Equation ? "(type its name)" : "(type the caption)";
        for (size_t i = 0; i < all_.size(); i++) {
            items_.push_back(all_[i] + "  " + words);
            rows_.push_back(i);
        }
        return;
    }
    // A wiki link's `#Heading` matches by its text unless the filter starts with `#` too.
    const bool headingText = kind_ == md::Completion::WikiLink && (filter.empty() || filter[0] != '#');
    const bool names = ListsNames();
    std::vector<int8_t> ranks(all_.size());
    for (size_t i = 0; i < all_.size(); i++) {
        std::string_view item = all_[i];
        if (headingText && !item.empty() && item[0] == '#') item.remove_prefix(1);
        ranks[i] = static_cast<int8_t>(md::MatchRank(item, filter));
        // A name also by its caption.
        if (names && ranks[i] < 0 && md::MatchRank(names_[i].caption, filter) >= 0) ranks[i] = 2;
        complete_ = complete_ || (names && ranks[i] == 0 && !filter.empty());
    }
    // Exact matches first, then those that start with the filter, then the rest; in list order.
    for (int8_t rank = 0; rank <= 2; rank++) {
        for (size_t i = 0; i < all_.size(); i++) {
            if (ranks[i] != rank) continue;
            items_.push_back(names && !names_[i].caption.empty() ? all_[i] + "  " + names_[i].caption : all_[i]);
            rows_.push_back(i);
        }
    }
}

void EditorPopup::BeforeEditor(ui::Context& ctx, ui::TextEditor& editor, bool editorFocused) {
    revisionBefore_ = editor.Revision();
    handled_ = false;
    if (!editorFocused) {
        if (IsOpen()) Close();
        return;
    }
    if (mode_ == Mode::Closed) {
        if (!ctx.ConsumeKey(Key::I, kModCtrl)) return;
        OpenInsert();
    }
    ui::PopupEvent event;
    if (TakesText()) {
        // The typed text filters the list, or is the caption; Backspace takes it back, and with nothing typed
        // returns from a list of the insert list's to that.
        const size_t most = mode_ == Mode::Caption ? kMaxTypedCaption : md::kMaxFilterBytes;
        const std::vector<InputEvent>& events = ctx.Events();
        for (size_t i = 0; i < events.size(); i++) {
            if (ctx.IsConsumed(i)) continue;
            const InputEvent& e = events[i];
            if (e.type == InputEvent::Type::Text) {
                if (filter_.size() + e.text.size() <= most) filter_ += e.text;
            } else if (e.type == InputEvent::Type::KeyDown && e.key == Key::Backspace && e.mods == 0) {
                if (!filter_.empty()) {
                    while (!filter_.empty() && (static_cast<unsigned char>(filter_.back()) & 0xC0) == 0x80) filter_.pop_back();
                    if (!filter_.empty()) filter_.pop_back();
                } else if (mode_ != Mode::Insert) {
                    OpenInsert();
                }
            } else {
                continue;
            }
            ctx.ConsumeEvent(i);
            handled_ = true;
            Filter(filter_);
            reset_ = true;
        }
        Reset(ctx);
        event = ui::PopupListKeys(ctx, kPopupId, static_cast<int>(items_.size()), true);
        // Enter with no row to pick does nothing behind the list.
        ctx.ConsumeKey(Key::Enter);
    } else {
        Reset(ctx);
        if (items_.empty()) return;
        event = ui::PopupListKeys(ctx, kPopupId, static_cast<int>(items_.size()), !filter_.empty() && !complete_);
        // The code block's fence without a language: Enter goes into the block.
        if (event.action == ui::PopupAction::None && fenceTemplate_ && ctx.ConsumeKey(Key::Enter)) {
            handled_ = true;
            const size_t caret = editor.Caret();
            Close();
            editor.Replace(caret, 0, "", 1);
            return;
        }
    }
    if (event.action != ui::PopupAction::None) handled_ = true;
    if (event.action == ui::PopupAction::Pick) Pick(event.index, editor);
    else if (event.action == ui::PopupAction::Close) Close();
}

void EditorPopup::AfterEditor(ui::Context& ctx, ui::TextEditor& editor, ui::RectF editorRect, bool editorFocused) {
    // Typing the editor took in this frame may have completed a trigger at the caret. Not text
    // the list took as its filter, nor an entry it put in, nor text another widget took.
    size_t typed = 0;
    for (const InputEvent& e : ctx.Events()) typed += e.type == InputEvent::Type::Text ? e.text.size() : 0;
    if (typed > 0 && editorFocused && !handled_ && editor.Revision() != revisionBefore_ && !TakesText() && !editor.HasSelection()) {
        const ui::TextBuffer& buffer = editor.Buffer();
        const size_t caret = editor.Caret();
        const size_t line = buffer.LineOf(caret), lineStart = buffer.LineStart(line);
        if (caret - lineStart <= md::kLinePrefixBytes) {
            const std::string before = buffer.Copy(lineStart, caret - lineStart);
            const md::Completion kind = md::CompletionTrigger(before, wikiLinks_, typed);
            if (kind == md::Completion::Reference) {
                if (!names_.empty() && !editor.Highlighter().InCode(line)) OpenCompletion(kind, lineStart + before.rfind('@') + 1, editor, false);
            } else if (kind != md::Completion::None && !(kind == md::Completion::Fence && InFence(buffer, lineStart))) {
                OpenCompletion(kind, caret, editor, false);
            }
        }
    }
    if (mode_ == Mode::Completion) {
        std::string filter;
        if (!CompletionFilter(editor, filter)) {
            Close();
        } else if (filter != filter_) {
            filter_ = std::move(filter);
            Filter(filter_);
            reset_ = true;
        }
    }
    if (mode_ == Mode::Closed) return;
    Reset(ctx);
    if (mode_ == Mode::Completion && items_.empty()) return;
    const gfx::RectF caret = editor.CaretRect();
    const ui::RectF anchor{editorRect.x + caret.x, editorRect.y + caret.y, caret.w, caret.h};
    const char* const none = mode_ == Mode::Completion ? "" : mode_ == Mode::Reference && names_.empty() ? "Nothing has a name yet" : "No match";
    const ui::PopupEvent event = ui::PopupList(ctx, kPopupId, items_, anchor, none);
    if (event.action == ui::PopupAction::Pick) {
        Pick(event.index, editor);
        ctx.RequestAnimation();
    } else if (event.action == ui::PopupAction::Close) {
        Close();
        ctx.RequestAnimation();
    }
}

void EditorPopup::OpenCompletion(md::Completion kind, size_t start, ui::TextEditor& editor, bool fenceTemplate) {
    mode_ = Mode::Completion;
    kind_ = kind;
    start_ = start;
    fenceTemplate_ = fenceTemplate;
    const ui::TextBuffer& buffer = editor.Buffer();
    closeFence_ = kind == md::Completion::Fence && !fenceTemplate && buffer.LineEnd(buffer.LineOf(start)) == start;
    switch (kind) {
    case md::Completion::Fence: all_ = md::FenceNames(); break;
    case md::Completion::Alert: all_ = md::AlertTypes(); break;
    case md::Completion::WikiLink:
        // `![[` embeds a note: no headings of this document then.
        embed_ = start >= 3 && buffer.At(start - 3) == '!';
        wikiLinkOpened_ = true;
        WikiLinkCandidates();
        break;
    case md::Completion::Reference: NameCandidates(); break;
    case md::Completion::None: all_.clear(); break;
    }
    filter_.clear();
    Filter(filter_);
    reset_ = true;
}

bool EditorPopup::CompletionFilter(const ui::TextEditor& editor, std::string& filter) const {
    const ui::TextBuffer& buffer = editor.Buffer();
    const size_t caret = editor.Caret();
    const std::string_view trigger = md::TriggerText(kind_);
    if (editor.HasSelection() || caret < start_ || caret - start_ > md::kMaxFilterBytes || start_ < trigger.size() ||
        start_ > buffer.Size()) {
        return false;
    }
    if (buffer.Copy(start_ - trigger.size(), trigger.size()) != trigger) return false;
    filter = buffer.Copy(start_, caret - start_);
    return md::FilterValid(kind_, filter);
}

void EditorPopup::Pick(int row, ui::TextEditor& editor) {
    if (row < 0 || static_cast<size_t>(row) >= rows_.size()) return;
    const size_t index = rows_[static_cast<size_t>(row)];
    switch (mode_) {
    case Mode::Insert:
        PickInsert(index, editor);
        break;
    case Mode::Callout: {
        const std::string type = md::AlertTypes()[index];
        Close();
        const std::string block = "> [!" + type + "]\n> ";
        InsertBlock(editor, block, block.size(), false);
        break;
    }
    case Mode::Caption:
    case Mode::Reference: {
        const std::string name = all_[index];
        if (mode_ == Mode::Caption) InsertNamed(name, editor);
        else InsertReference(name, editor);
        Close();
        break;
    }
    case Mode::Completion: {
        const std::string item = all_[index];
        PickCompletion(item, editor);
        break;
    }
    case Mode::Closed:
        break;
    }
}

void EditorPopup::PickInsert(size_t entry, ui::TextEditor& editor) {
    const InsertEntry& e = kInsertEntries[entry];
    switch (e.what) {
    case Insert::Callout: OpenNext(Mode::Callout); return;
    case Insert::Reference: OpenNext(Mode::Reference); return;
    case Insert::Figure:
    case Insert::Table:
    case Insert::Equation:
        wanted_ = e.what;
        OpenNext(Mode::Caption);
        return;
    case Insert::Picture:
        Close();
        pictureAsked_ = true;
        return;
    case Insert::FrontMatter:
        Close();
        InsertFrontMatter(editor);
        return;
    case Insert::Block:
    case Insert::Code: break;
    }
    Close();
    const std::string_view block = e.block;
    const size_t caret = e.caret == InsertEntry::kBeforeClose ? block.rfind('\n') : e.caret;
    InsertBlock(editor, block, caret, e.after);
    // The code block asks for its language next.
    if (e.what == Insert::Code) OpenCompletion(md::Completion::Fence, editor.Caret(), editor, true);
}

void EditorPopup::InsertNamed(const std::string& name, ui::TextEditor& editor) const {
    const std::string label = " {#" + name + "}";
    if (wanted_ == Insert::Equation) {
        InsertBlock(editor, "$$\n\n$$" + label, 3, false);
    } else if (wanted_ == Insert::Table) {
        // The caret in the first cell, or where the caption goes.
        const std::string caption = ": " + filter_ + label + "\n\n";
        InsertBlock(editor, caption + kTable, filter_.empty() ? 2 : caption.size() + 2, false);
    } else {
        // The file's name selected, or the caret where the caption goes.
        const std::string caption = "![" + filter_ + "](", figure = caption + kPicture;
        InsertBlock(editor, figure + ")" + label.substr(1), filter_.empty() ? 2 : figure.size(), false);
        if (!filter_.empty()) editor.Select(editor.Caret() - (figure.size() - caption.size()), editor.Caret());
    }
}

void EditorPopup::InsertReference(const std::string& name, ui::TextEditor& editor) {
    const ui::TextBuffer& buffer = editor.Buffer();
    const size_t from = editor.SelectionStart(), to = editor.SelectionEnd();
    const size_t before = from - std::min(from - buffer.LineStart(buffer.LineOf(from)), md::kLinePrefixBytes);
    const size_t after = std::min(buffer.LineEnd(buffer.LineOf(to)) - to, md::kLinePrefixBytes);
    const std::string text = md::ReferenceBetween("@" + name, buffer.Copy(before, from - before), buffer.Copy(to, after));
    editor.Replace(from, to - from, text, text.size());
}

void EditorPopup::PickCompletion(const std::string& item, ui::TextEditor& editor) {
    std::string filter;
    if (!CompletionFilter(editor, filter)) {
        Close();
        return;
    }
    const ui::TextBuffer& buffer = editor.Buffer();
    const size_t caret = editor.Caret();
    const size_t lineStart = buffer.LineStart(buffer.LineOf(start_));
    const bool restEmpty = buffer.LineEnd(buffer.LineOf(caret)) == caret;
    const size_t trigger = md::TriggerText(kind_).size();
    // The line before the trigger (its container markers), read as the trigger was.
    const size_t headLength = std::min(start_ - trigger - lineStart, md::kLinePrefixBytes);
    const std::string head = buffer.Copy(lineStart, headLength);
    std::string text;
    size_t caretOffset = 0;
    switch (kind_) {
    case md::Completion::Fence:
        text = item;
        caretOffset = text.size();
        if (fenceTemplate_) {
            caretOffset = text.size() + 1;   // the empty line inside the inserted block
        } else if (closeFence_ && restEmpty) {
            // The code goes in a quote or list item as the fence does: quote markers stay,
            // list markers become spaces.
            std::string indent = head;
            for (char& c : indent) {
                if (c != '>' && c != ' ' && c != '\t') c = ' ';
            }
            text += "\n" + indent;
            caretOffset = text.size();
            text += "\n" + indent + "```";
        }
        break;
    case md::Completion::Alert:
        text = item + "]";
        if (restEmpty) text += "\n" + head;
        caretOffset = text.size();
        break;
    case md::Completion::WikiLink:
        text = item + "]]";
        caretOffset = text.size();
        break;
    case md::Completion::Reference:
        // "@Fig:rig" begins a sentence: "Fig. 1".
        text = item;
        if (filter[0] >= 'A' && filter[0] <= 'Z') text[0] = static_cast<char>(text[0] - ('a' - 'A'));
        caretOffset = text.size();
        break;
    case md::Completion::None:
        return;
    }
    const size_t start = start_;
    Close();
    editor.Replace(start, caret - start, text, caretOffset);
}

void EditorPopup::InsertBlock(ui::TextEditor& editor, std::string_view block, size_t caretInBlock, bool caretAfter) {
    const ui::TextBuffer& buffer = editor.Buffer();
    size_t from = editor.SelectionStart();
    size_t to = editor.SelectionEnd();
    const size_t first = buffer.LineOf(from);
    const size_t last = buffer.LineOf(to);
    const size_t lineStart = buffer.LineStart(first);
    const size_t lineEnd = buffer.LineEnd(last);
    md::BlockSite site;
    site.textBefore = TextIn(buffer, lineStart, from);
    site.textAfter = TextIn(buffer, to, lineEnd);
    site.textAbove = first > 0 && TextIn(buffer, buffer.LineStart(first - 1), buffer.LineEnd(first - 1));
    site.textBelow = last + 1 < buffer.LineCount() && TextIn(buffer, buffer.LineStart(last + 1), buffer.LineEnd(last + 1));
    site.atEnd = last + 1 == buffer.LineCount();
    // Blanks alone around the caret go: the block takes the line.
    if (!site.textBefore) from = lineStart;
    if (!site.textAfter) to = lineEnd;
    const md::TextEdit edit = md::PlaceBlock(block, caretInBlock, caretAfter, site);
    editor.Replace(from, to - from, edit.text, edit.caret);
}

void EditorPopup::InsertFrontMatter(ui::TextEditor& editor) {
    const ui::TextBuffer& buffer = editor.Buffer();
    // The engine reads front matter at the top only; a document that has one gets the caret in it.
    if (buffer.Copy(0, 4) == "---\n") {
        editor.Replace(0, 0, "", 4);
        return;
    }
    std::string text = "---\ntitle: \nauthor: \ndate: " + Today() + "\n---\n";
    if (buffer.Size() > 0 && buffer.At(0) != '\n') text += "\n";
    editor.Replace(0, 0, text, 11);   // after "title: "
}

} // namespace rgui
