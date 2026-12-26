// SPDX-License-Identifier: Apache-2.0
// The editor's Markdown helpers (ui/markdownedit.h, ui/markdownnames.h) on any text: the headings and names a
// preview build collects stay within their caps, a name proposed is free and a reference to it is read as one
// beside any text; every line's prefix, continuation, indentation and completion
// trigger give edits inside the bytes they read; and Enter and Tab through a TextEditor, all
// undone, give the text back. And the pictures and notes a preview looks for in it (app/shownfiles.h) stay within
// their caps.
#include "harness.h"

#include "app/shownfiles.h"
#include "core/label.h"
#include "ui/markdownedit.h"
#include "ui/markdownnames.h"
#include "ui/textbuffer.h"
#include "ui/texteditor.h"

#include <algorithm>
#include <string>
#include <string_view>

namespace rgui::fuzz {

namespace {

namespace md = ui::markdown;

// Lines and keys tried through the editor; the text it gets.
constexpr size_t kEditorLines = 64;
constexpr size_t kEditorBytes = 16384;

void CheckEdit(const md::TextEdit& edit, size_t lineSize, const char* what) {
    if (edit.pos > lineSize || edit.len > lineSize - edit.pos) Fail(what);
    if (edit.caret > edit.text.size() + lineSize) Fail(what);
}

} // namespace

int FuzzMarkdown(const uint8_t* data, size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);

    const std::vector<std::string> headings = md::DocumentHeadings(text);
    if (headings.size() > md::kMaxHeadings) Fail("too many headings");
    size_t total = 0;
    for (const std::string& heading : headings) {
        if (heading.empty() || heading.size() > md::kMaxHeadingBytes) Fail("a heading's length");
        if (heading.find('\n') != std::string::npos) Fail("a heading spans lines");
        total += heading.size();
    }
    if (total > md::kMaxHeadingTotal) Fail("headings over their total");

    TinyPdf::PdfOptions options;
    options.sourcePath = "/nowhere/document.md";
    for (const auto dialect : {TinyPdf::MarkdownDialect::GitHub, TinyPdf::MarkdownDialect::Obsidian}) {
        options.dialect = dialect;
        ShownFiles files;
        files.Update(text, options);
        if (files.Count() > ShownFiles::kMaxFiles) Fail("too many files");
        const size_t found = files.Count();
        files.Update(text, options);
        if (files.Count() != found || files.Changed()) Fail("the same text shows other files");
    }
    const std::vector<md::DocumentName> names = md::DocumentNames(text);
    if (names.size() > md::kMaxNames) Fail("too many names");
    total = 0;
    for (const md::DocumentName& name : names) {
        if (name.name.empty() || name.caption.size() > md::kMaxCaptionBytes || name.caption.find('\n') != std::string::npos) Fail("a name");
        total += name.name.size() + name.caption.size();
    }
    if (total > md::kMaxNamesTotal) Fail("names over their total");

    for (size_t start = 0; start < text.size();) {
        size_t end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        const std::string_view whole = text.substr(start, end - start);
        const std::string_view line = whole.substr(0, md::kLinePrefixBytes);
        const md::LinePrefix prefix = md::ParseLinePrefix(line);
        if (prefix.quoteEnd > prefix.markerEnd || prefix.markerEnd > line.size()) Fail("prefix bounds");
        for (const size_t caret : {prefix.markerEnd, line.size()}) {
            md::TextEdit edit;
            if (md::ContinueOnEnter(line, whole.size() == line.size(), caret, edit)) CheckEdit(edit, line.size(), "enter");
            if (md::IndentListItem(line, caret, false, edit)) CheckEdit(edit, line.size(), "indent");
            if (md::IndentListItem(line, caret, true, edit)) CheckEdit(edit, line.size(), "outdent");
        }
        const md::Completion kind = md::CompletionTrigger(line, true);
        if (kind != md::Completion::None && md::TriggerText(kind).size() > line.size()) Fail("trigger bounds");
        (void)md::FilterValid(md::Completion::Fence, line);
        (void)md::MatchRank(line, text.substr(0, 8));
        const std::string written = ui::NormalizeEditorText(line);   // as the editor has it
        const size_t sign = std::min(written.find('@'), written.size());
        const std::vector<std::string> proposed = md::ProposeNames("fig", written, "figure", names);
        if (proposed.empty()) Fail("no name is proposed");
        for (const std::string& name : proposed) {
            if (name.size() > 4 + md::kMaxProposedBytes + 6) Fail("a proposed name's length");
            if (std::any_of(names.begin(), names.end(), [&](const md::DocumentName& other) { return other.name == name; })) Fail("a name is taken");
            const std::string label = "{#" + name + "}";
            if (TinyPdf::Internal::LabelAt(label, 0).name != name) Fail("a proposed name is none");
            const std::string before = written.substr(0, sign), after = written.substr(sign), reference = md::ReferenceBetween("@" + name, before, after);
            const std::string all = before + reference + after;
            const size_t at = before.size() + (reference[0] == '[' ? 1 : 0);
            if (md::ReferenceNameAt(all, at + 1 + name.size()) != name) Fail("a reference is not read as its name");
        }
        start = end + 1;
    }

    // Enter, Tab and Shift+Tab at line ends, then every edit undone: the text as it was.
    ui::TextEditor editor;
    editor.SetText(text.substr(0, kEditorBytes));
    const std::string before = editor.CopyText();
    size_t tried = 0;
    for (size_t line = 0; line < editor.Buffer().LineCount() && tried < kEditorLines; line++, tried++) {
        const size_t at = editor.Buffer().LineEnd(line);
        editor.Select(at, at);
        const Key key = line % 3 == 0 ? Key::Enter : Key::Tab;
        const uint8_t mods = line % 3 == 2 ? kModShift : 0;
        editor.HandleKey(key, mods, nullptr);
    }
    while (editor.Undo()) {
    }
    if (editor.CopyText() != before) Fail("undo does not give the text back");
    return 0;
}

} // namespace rgui::fuzz
