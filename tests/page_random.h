// SPDX-License-Identifier: Apache-2.0
// Random documents of everything a page can show, and what the page shows as a text that an edit can be held against:
// what is one thing on the page, a reference, a formula or a picture, stands in it as it is written, so that numbers do
// not matter and names do.
#pragma once

#include "page_rig.h"

#include <cstddef>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace rgui::test {

class Random {
public:
    explicit Random(unsigned seed) : engine_(seed * 2654435761u + 17) {}
    size_t operator()(size_t below) { return below ? static_cast<size_t>(engine_() % below) : 0; }
    template <size_t N>
    const char* operator()(const char* const (&list)[N]) { return list[(*this)(N)]; }

private:
    std::mt19937 engine_;
};

// A document with names, captions and references of every kind, in quotes, lists, tables and notes, with Markdown between them
// that shows nothing. Every word of it that is not seen is a Token, so that a lost one is missed.
std::string RandomDocument(Random& random, bool obsidian);

// A paragraph of the page.
struct PageLine {
    std::string kind;       // its role, level, and whether it is an item or a task
    std::string made;       // what the engine put before its text: "Figure 1: ", a heading's number, a task's box
    // Its text: a thing between kThing and kThingEnd, a character without a place in the document behind kLoose.
    std::string text;
    std::vector<size_t> source;   // where each byte of `text` is written, a thing's bytes where that begins; then the end
    bool placed = false;
    bool code = false;
    bool rule = false;
    size_t begin = 0, end = 0;    // its content in the Markdown
};
constexpr char kThing = '\x03', kThingEnd = '\x04', kLoose = '\x05';

struct PagePlace {
    size_t line = std::string::npos;
    size_t at = 0;                // PageLine::text
    bool Valid() const { return line != std::string::npos; }
};

struct PageView {
    std::vector<PageLine> lines;
    PagePlace caret, from, to;    // the caret; what is selected
    bool selected = false;
    bool named = false;           // the document has a name
};
PageView ViewOf(const PageRig& rig);

// Empty when every place on the page is where its text is written, none of it twice; else what is not.
std::string CheckPlaces(const PageRig& rig);

} // namespace rgui::test
