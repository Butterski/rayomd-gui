// SPDX-License-Identifier: Apache-2.0
// The names of figures, tables, equations, listings and sections (`{#fig:rig}`) and the references to
// them (`@fig:rig`, `[@fig:rig; @tbl:runs]`). What a name looks like is the engine's to say
// (core/label.h); here is what the app does with them: the names of a document, for the completion after
// `@`, names for a new figure, table or equation from the words of its caption, and how a reference is
// written beside other text.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace rgui::ui::markdown {

struct DocumentName {
    std::string name;      // "fig:rig"
    std::string caption;   // a figure's, table's or listing's words, a section's heading; empty for an equation
};

// The names a document gives, in its order, each once. The first kMaxNames have their captions, cut to
// kMaxCaptionBytes, kMaxNamesTotal bytes in all; the others are only not to be given again. Those in fenced code, inline code and the front matter are
// none. Linear; a text without names is only searched for '#'.
constexpr size_t kMaxNames = 1000;
constexpr size_t kMaxCaptionBytes = 100;
constexpr size_t kMaxNamesTotal = 64 * 1024;
std::vector<DocumentName> DocumentNames(std::string_view text);

// Up to three names of `kind` ("fig", "tbl", "eq") that `taken` does not have, the best one first, from the
// words of a caption: "The test rig" gives fig:test-rig, fig:rig and fig:test. Without words, one of
// `otherwise`.
constexpr size_t kMaxProposedBytes = 40;
std::vector<std::string> ProposeNames(std::string_view kind, std::string_view caption, std::string_view otherwise,
                                      const std::vector<DocumentName>& taken);

// `reference`, "@fig:rig", as it is written between `before` and `after` so that it is read as that name:
// in brackets where a letter stands beside it. A group has its brackets already.
std::string ReferenceBetween(std::string_view reference, std::string_view before, std::string_view after);

// The name of the reference in `line` that the offset `at` is in or right behind, in lower case as it is given;
// empty for none.
std::string ReferenceNameAt(std::string_view line, size_t at);

} // namespace rgui::ui::markdown
