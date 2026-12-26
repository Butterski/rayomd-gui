// SPDX-License-Identifier: Apache-2.0
// Text and documents as Markdown: styled text as inline Markdown that the engine reads back as it is, for
// edits made on the page, and a whole Flow as a Markdown document, for an opened EPUB or DOCX file.
#pragma once

#include "doc/flow.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace rgui::doc {

class ReferenceWriter;

// A stretch of a paragraph's text in one style.
struct InlineSpan {
    std::string text;          // as it is to show; with `raw`, Markdown to be written as it is
    bool raw = false;          // a formula, a picture, a note reference, a line break
    bool bold = false;
    bool italic = false;
    bool strike = false;
    bool underline = false;
    bool code = false;
    bool mark = false;
    int8_t script = 0;         // 1 superscript, -1 subscript
    std::string link;          // its target, empty for none
};

// Where inline Markdown stands, which decides what of it would be read as something else.
enum class InlinePlace : uint8_t {
    Line,       // at the start of a paragraph's or list item's first line
    Heading,
    Cell,       // of a pipe table: "|" is escaped, a line break is <br>
    Within,     // after other text of its line
};

// `spans` as inline Markdown: neighbours of one style together, delimiters only where a style begins or
// ends, moved off spaces at their edges, nested so that each closes what it opened, as ** _ ~~ ` and, for
// what Markdown has no delimiters for, <u>, <mark>, <sup> and <sub>; every character that the engine would
// take for syntax escaped, and no other. `obsidian`: also what only Obsidian's dialect reads (==, [[, %%).
std::string InlineMarkdown(const std::vector<InlineSpan>& spans, InlinePlace place, bool obsidian);

// What inline Markdown shows, by the engine's own parser in GitHub's dialect: the text without its syntax,
// U+FFFC for a formula, a picture and a note reference. References show as `references`, a document's names, has
// them; in a `heading` they are looked for in its text.
std::string InlineText(std::string_view markdown, const ReferenceWriter* references = nullptr, bool heading = false);

// An opened document as Markdown, with its pictures as files beside it.
struct MarkdownDocument {
    std::string text;
    struct Picture {
        std::string name;                             // "images/image1.png", as the text links to it
        std::shared_ptr<const std::string> bytes;
    };
    std::vector<Picture> pictures;
};
// `flow` (an EPUB read with its notes) as a Markdown document that shows the same: headings, paragraphs,
// lists with their numbers and nesting, tasks, quotes and alerts, code blocks, tables, rules, pictures,
// formulas, notes, links (within the document to GitHub's heading anchors), page breaks. What Markdown
// cannot say goes: fonts, sizes, colours, exact spacing. Its pictures are named `pictures`, their number
// and their extension.
MarkdownDocument ToMarkdown(const Flow& flow, std::string_view pictures = "images/image");

} // namespace rgui::doc
