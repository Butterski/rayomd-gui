// SPDX-License-Identifier: Apache-2.0
// What the tests of the DOCX page (app/pageeditor.h) share: a text editor with its page, built by the engine and read
// back as the preview does.
#pragma once

#include "app_harness.h"
#include "runner.h"

#include "app/flowbuild.h"
#include "app/pageeditor.h"
#include "ui/texteditor.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace rgui::test {

using doc::TextPosition;

constexpr uint8_t kCtrl = kModCtrl;
constexpr uint8_t kShift = kModShift;

// An editor with its page, built again after every step as the preview would.
class PageRig {
public:
    // With `emoji`, whose switch is on, emoji are pictures in the editor and on the page.
    explicit PageRig(std::string_view markdown, bool obsidian = false, bool numbered = false, doc::FontLibrary* emoji = nullptr)
        : page(editor), builder_(emoji ? *emoji : DocFonts()) {
        editor.SetEmoji(emoji != nullptr);
        options_.sourcePath = std::string(SourceDir()) + "/tests/data/jpeg/page.md";   // where gray.jpg is
        if (obsidian) options_.dialect = TinyPdf::MarkdownDialect::Obsidian;
        page.SetObsidian(obsidian);
        if (numbered) options_.numberHeadings = 1;
        // \x01 is where the caret starts, \x02 where the selection does.
        std::string text(markdown);
        size_t caret = text.find('\x01'), anchor = text.find('\x02');
        if (anchor != std::string::npos) {
            text.erase(anchor, 1);
            if (caret != std::string::npos && caret > anchor) caret--;
        }
        if (caret != std::string::npos) {
            text.erase(caret, 1);
            if (anchor != std::string::npos && anchor > caret) anchor--;
        }
        editor.SetText(text);
        editor.SetLayout(500, 400, 8, 16);
        context_.SetClipboard([this](std::string copied) { clipboard = std::move(copied); }, nullptr);
        if (caret == std::string::npos) caret = 0;
        editor.Select(anchor == std::string::npos ? caret : anchor, caret);
        Build();
    }

    void Build() {
        for (int i = 0; i < 4; i++) {
            const doc::Ghost ghost = page.GhostOf();
            std::string text = editor.CopyText();
            if (ghost.at != doc::kNoSource) text.insert(ghost.at, PageEditor::kGhost);
            const auto result = builder_.Build(text, options_, ExportFormat::Docx, 0, ghost);
            CHECK(result.map != nullptr);
            page.SetMap(result.map, editor.Revision());
            page.Sync(nullptr);
            if (page.Current() && page.GhostOf().at == ghost.at) return;
        }
    }

    PageRig& Press(Key key, uint8_t mods = 0) {
        page.Key(key, mods, &context_, 600);
        Build();
        return *this;
    }
    PageRig& Paste(const std::string& text) {
        page.Paste(text);
        Build();
        return *this;
    }
    PageRig& Type(std::string_view text) {
        for (size_t i = 0; i < text.size();) {
            size_t length = 1;
            while (i + length < text.size() && (static_cast<unsigned char>(text[i + length]) & 0xC0) == 0x80) length++;
            page.Type(text.substr(i, length));
            i += length;
            Build();
        }
        return *this;
    }
    // All at once, as a list of emoji gives it.
    PageRig& TypeWhole(std::string_view text) {
        page.Type(text);
        Build();
        return *this;
    }
    // Several characters before the next build comes.
    PageRig& TypeFast(std::string_view text) {
        for (const char c : text) page.Type(std::string_view(&c, 1));
        Build();
        return *this;
    }

    std::string Markdown() const { return editor.CopyText(); }

    // The page's own text: a line a paragraph, "|" at the caret, "[" and "]" around a selection, a mark for
    // what the paragraph is.
    std::string Page() const {
        const doc::PageMap& map = *page.Map();
        std::string out;
        TextPosition begin, end;
        const bool selected = page.Selection(begin, end);
        const doc::Layout& layout = map.Of();
        for (uint32_t part = 0; part < layout.parts.size(); part++) {
            const doc::Chunk& chunk = *layout.parts[part]->chunk;
            for (uint32_t i = 0; i < chunk.paragraphs.size(); i++) {
                const doc::Paragraph& p = chunk.paragraphs[i];
                const doc::ParagraphStyle& style = layout.flow->styles->paragraphs[p.style];
                if (!p.sourced && p.textBegin == p.textEnd) continue;   // behind a last table
                if (!out.empty()) out += '\n';
                switch (style.role) {
                case doc::Role::Heading: out += "h" + std::to_string(style.level) + " "; break;
                case doc::Role::Quote: out += "> "; break;
                case doc::Role::Code: out += "` "; break;
                case doc::Role::Rule: out += "---"; break;
                default: break;
                }
                if (p.item) {
                    const auto& level = layout.flow->lists[p.list].levels[p.listLevel];
                    out += std::string(p.listLevel, ' ') + (level.ordered ? "1. " : "* ");
                }
                for (uint32_t at = p.textBegin; at <= p.textEnd; at++) {
                    const TextPosition here{part, i, at};
                    if (selected && here == begin) out += '[';
                    if (selected && here == end) out += ']';
                    if (!selected && here == page.Caret()) out += '|';
                    if (at == p.textEnd) break;
                    if (chunk.text.compare(at, 3, PageEditor::kGhost) == 0) {
                        at += 2;
                        if (!selected && (TextPosition{part, i, at + 1} == page.Caret()) && at + 1 != p.textEnd) out += '|';
                        continue;
                    }
                    out += chunk.text[at] == '\n' ? '/' : chunk.text[at];
                }
            }
        }
        return out;
    }

    ui::Context& Context() { return context_; }

    ui::TextEditor editor;
    PageEditor page;
    std::string clipboard;

private:
    ui::Context context_;
    FlowBuilder builder_;
    TinyPdf::PdfOptions options_;
};

} // namespace rgui::test
