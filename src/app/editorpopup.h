// SPDX-License-Identifier: Apache-2.0
// The editor's popup list at the caret (ui::PopupList), while the editor keeps the focus: the
// insert list (Ctrl+I, the footer's button: page break, table of contents, image or PDF file, table, callout with its
// types, Mermaid flowchart and sequence diagram, math block, code block, front matter, rule; a figure or
// table with a caption and a name, a named equation, a reference) and
// the completions that open as Markdown is typed: fence names after ```, alert types after `> [!`,
// the document's names (`fig:rig  The test rig`) after `@` and, when the caller turns wiki links on,
// the document's headings (`#Heading`) and the note names around it after `[[`, the note names after
// `![[`.
//
// The open list takes Up, Down, Enter and Escape before the editor's frame; the insert list also
// takes the typed text as its filter, and for a figure, table or equation as the caption, whose words
// its rows make names of. A completion filters by the text typed after its trigger,
// which the editor gets as usual; Enter picks only once something was typed or chosen with Up or
// Down, else it stays a line break. A completion without matches hides until the filter matches
// again. Every insertion is one undo group (TextEditor::Replace). Each frame reads at most a
// line's first kLinePrefixBytes and the filter's bytes, never the document; the headings and names
// come from the preview build's worker, the note names from the document loader's thread.
#pragma once

#include "ui/markdownedit.h"
#include "ui/markdownnames.h"
#include "ui/texteditor.h"
#include "ui/ui.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rgui {

class EditorPopup {
public:
    // Caption: of the figure, table or equation picked in the insert list.
    enum class Mode : uint8_t { Closed, Insert, Callout, Caption, Reference, Completion };

    // `[[` and `![[` complete (off by default; the caller turns it on).
    void SetWikiLinks(bool on) { wikiLinks_ = on; }
    bool WikiLinks() const { return wikiLinks_; }
    // The document's headings, from the last preview build.
    void SetHeadings(std::vector<std::string> headings);
    const std::vector<std::string>& Headings() const { return headings_; }
    // The note names (ListNoteNames), shown after the headings.
    void SetNotes(std::vector<std::string> notes);
    const std::vector<std::string>& Notes() const { return notes_; }
    // The document's names, from the last preview build.
    void SetNames(std::vector<ui::markdown::DocumentName> names);
    const std::vector<ui::markdown::DocumentName>& Names() const { return names_; }
    // Whether a wiki-link completion opened since the last call (the caller then refreshes the
    // note names); clears it.
    bool TakeWikiLinkOpened() {
        const bool opened = wikiLinkOpened_;
        wikiLinkOpened_ = false;
        return opened;
    }

    // Whether the insert list's image or PDF file was picked since the last call (the caller then asks which); clears it.
    bool TakePictureAsked() {
        const bool asked = pictureAsked_;
        pictureAsked_ = false;
        return asked;
    }

    // Opens the insert list at the caret.
    void OpenInsert();
    void Close();
    Mode CurrentMode() const { return mode_; }
    bool IsOpen() const { return mode_ != Mode::Closed; }
    ui::markdown::Completion CompletionKind() const { return kind_; }
    // The rows the list shows now (filtered).
    const std::vector<std::string>& Items() const { return items_; }

    // Before the editor's frame. `editorFocused`: the editor has the keyboard (no prompt is
    // open); without it the list closes. Ctrl+I opens the insert list.
    void BeforeEditor(ui::Context& ctx, ui::TextEditor& editor, bool editorFocused);
    // After it: a trigger typed in this frame opens its completion, the filter follows the
    // text, and the list is drawn at the caret of the editor in `editorRect`.
    // Only text the editor took while focused (`editorFocused` as for BeforeEditor) opens a
    // completion; ``` on a line inside a fenced block (md::InsideFence over the kFenceScanBytes
    // before it) opens none.
    void AfterEditor(ui::Context& ctx, ui::TextEditor& editor, ui::RectF editorRect, bool editorFocused);

private:
    // What an entry of the insert list does.
    enum class Insert : uint8_t { Block, Picture, Callout, Code, FrontMatter, Figure, Table, Equation, Reference };
    struct InsertEntry;
    static const InsertEntry kInsertEntries[];

    // The list takes the typed text; a completion's goes to the editor.
    bool TakesText() const { return mode_ != Mode::Closed && mode_ != Mode::Completion; }
    // A list opened from the insert list.
    void OpenNext(Mode mode);
    void OpenCompletion(ui::markdown::Completion kind, size_t start, ui::TextEditor& editor, bool fenceTemplate);
    // A wiki-link completion's candidates: `#` and the headings (not after `![[`), then the notes.
    void WikiLinkCandidates();
    void NameCandidates();
    // The list shows the document's names.
    bool ListsNames() const { return mode_ == Mode::Reference || kind_ == ui::markdown::Completion::Reference; }
    // The completion's typed filter; false when the text no longer belongs to it.
    bool CompletionFilter(const ui::TextEditor& editor, std::string& filter) const;
    void Filter(const std::string& filter);
    void Pick(int row, ui::TextEditor& editor);
    void PickInsert(size_t entry, ui::TextEditor& editor);
    void PickCompletion(const std::string& item, ui::TextEditor& editor);
    // Puts `block` at the caret on lines of its own (markdown::PlaceBlock) as one undo group.
    static void InsertBlock(ui::TextEditor& editor, std::string_view block, size_t caretInBlock, bool caretAfter);
    static void InsertFrontMatter(ui::TextEditor& editor);
    // The figure, table or equation of wanted_, with the caption typed.
    void InsertNamed(const std::string& name, ui::TextEditor& editor) const;
    static void InsertReference(const std::string& name, ui::TextEditor& editor);
    void Reset(ui::Context& ctx);

    Mode mode_ = Mode::Closed;
    bool wikiLinks_ = false;
    bool reset_ = false;            // the list's highlight goes back to its first row
    bool handled_ = false;          // this frame the list took text or keys that changed things
    uint64_t revisionBefore_ = 0;   // the editor's revision before its frame
    std::vector<std::string> headings_;
    std::vector<std::string> notes_;
    std::vector<ui::markdown::DocumentName> names_;
    Insert wanted_ = Insert::Figure;   // Mode::Caption
    bool wikiLinkOpened_ = false;
    bool pictureAsked_ = false;
    bool embed_ = false;            // the wiki-link completion follows `![[`
    // The candidates and, after the filter, the rows and their candidates' indices.
    std::vector<std::string> all_;
    std::vector<std::string> items_;
    std::vector<size_t> rows_;
    std::string filter_;            // the insert list's typed filter or caption; a completion's last filter
    bool complete_ = false;         // the filter is a whole name: Enter has nothing to add
    // The completion: its kind, where its filter starts, and how a fence name goes in.
    ui::markdown::Completion kind_ = ui::markdown::Completion::None;
    size_t start_ = 0;
    bool closeFence_ = false;       // a typed ``` at a line's end: the closing fence comes too
    bool fenceTemplate_ = false;    // the insert list's code block: the caret goes into it
};

} // namespace rgui
