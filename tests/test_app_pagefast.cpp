// SPDX-License-Identifier: Apache-2.0
// Keys pressed on a page before it shows the ones before them are to do what they do when each waits for the page: the same
// keys on the same document, once with a build after each and once with one after all.
// Each sixth document has emoji shown as pictures.
#include "runner.h"

#include "emoji_font.h"
#include "page_random.h"

#include "text/emoji.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>
#include <vector>

using rgui::Key;
using rgui::PageEditor;
using rgui::test::PageLine;
using rgui::test::PageRig;
using rgui::test::PageView;
using rgui::test::Random;

namespace {

struct Press {
    Key key = Key::Enter;   // unless there is a text
    uint8_t mods = 0;
    std::string text;
    std::string name;
};

Press RandomPress(Random& random, bool emoji) {
    static const char* const kTexts[] = {"a", "b", "Z", "7", " ", " ", "*", "_", "`", "[", "]", "(", ")", "<", ">", "&", "~", "#", "-", "+",
                                         ".", "!", "|", "\\", "$", ":", "=", "@", "\"", "{", "}", "^", "%", "\xC5\xBC", "is"};
    static const struct {
        Key key;
        const char* name;
    } kKeys[] = {{Key::Backspace, "Backspace"}, {Key::Backspace, "Backspace"}, {Key::Enter, "Enter"},
                 {Key::Left, "Left"}, {Key::Right, "Right"}, {Key::Delete, "Delete"}};
    Press press;
    if (random(5) < 3) {
        press.text = emoji && random(3) == 0 ? random(rgui::test::kAllEmoji) : random(kTexts);
        press.name = "'" + press.text + "'";
    } else {
        const auto& key = kKeys[random(std::size(kKeys))];
        press.key = key.key;
        press.name = key.name;
        if (key.key == Key::Enter && random(4) == 0) {
            press.mods = rgui::kModShift;
            press.name = "Shift+Enter";
        }
    }
    return press;
}

// All that shows, a paragraph a line, blanks aside, and the caret in it.
std::string Seen(const PageRig& rig) {
    const PageView view = rgui::test::ViewOf(rig);
    std::string out;
    for (size_t i = 0; i < view.lines.size(); i++) {
        const PageLine& line = view.lines[i];
        for (size_t at = 0; at <= line.text.size(); at++) {
            if (i == view.caret.line && at == view.caret.at) out += "\xE2\x96\xAE";
            if (at < line.text.size() && line.text[at] != ' ' && line.text[at] != '\n') out += line.text[at];
        }
        out += '\n';
    }
    return out;
}

std::string Marked(const PageRig& rig) { return rig.Markdown().insert(rig.editor.Caret(), "\xE2\x96\xAE"); }

// Empty, or what differs after `presses` on `markdown` with the caret at `caret`; with `emoji`, whose switch is on, those are
// pictures.
std::string Differs(const std::string& markdown, size_t caret, bool obsidian, rgui::doc::FontLibrary* emoji,
                    const std::vector<Press>& presses) {
    PageRig slow(markdown, obsidian, false, emoji), fast(markdown, obsidian, false, emoji);
    for (PageRig* const rig : {&slow, &fast}) {
        rig->editor.Select(caret, caret);
        rig->Build();
    }
    bool ghosts = false;
    for (const Press& press : presses) {
        // An empty paragraph, or a space at an end, has its place as long as the page was built with the caret there: a step from
        // it, or back, is one from a place that is only there, or not, by when the page came.
        const bool step = press.text.empty() && (press.key == Key::Left || press.key == Key::Right || press.key == Key::Delete);
        ghosts = ghosts || slow.page.GhostOf().at != rgui::doc::kNoSource;
        if (step && ghosts) return {};
        for (PageRig* const rig : {&slow, &fast}) {
            if (press.text.empty()) rig->page.Key(press.key, press.mods, nullptr, 600);
            else rig->page.Type(press.text);
        }
        slow.Build();
    }
    fast.Build();
    for (int more = 0; more < 40 && !fast.page.Current(); more++) fast.Build();
    if (!fast.page.Current()) return "the page is not up to date";
    if (Seen(slow) != Seen(fast)) {
        return "each waited for:\n" + Marked(slow) + "\n" + Seen(slow) + "all at once:\n" + Marked(fast) + "\n" + Seen(fast);
    }
    for (int undone = 0; undone < 100 && fast.editor.Undo();) undone++;
    return fast.Markdown() == markdown ? std::string() : "undoing all";
}

} // namespace

RGUI_TEST("app.pageedit.fast") {
    const auto number = [](const char* name, unsigned otherwise) {
        const char* const value = std::getenv(name);
        return value ? static_cast<unsigned>(std::atoi(value)) : otherwise;
    };
    const bool one = std::getenv("RGUI_PAGEEDIT_SEED") != nullptr;
    const unsigned from = one ? number("RGUI_PAGEEDIT_SEED", 0) : number("RGUI_PAGEEDIT_FROM", 0);
    const unsigned seeds = one ? 1 : number("RGUI_PAGEEDIT_SEEDS", 300);
    const rgui::test::UseEmojiFont font(rgui::test::UseEmojiFont::Kind::Layers);
    rgui::text::FontIndex index;
    rgui::doc::FontLibrary fonts(index);
    fonts.SetEmoji(true);
    unsigned failures = 0;
    for (unsigned seed = from; seed < from + seeds && failures < number("RGUI_PAGEEDIT_FAILURES", 5); seed++) {
        rgui::doc::FontLibrary* const emoji = seed % 6 == 5 ? &fonts : nullptr;
        Random random(seed);
        const bool obsidian = random(5) == 0;
        std::string document = PageRig(rgui::test::RandomDocument(random, obsidian), obsidian).Markdown();
        for (int burst = 0; burst < 4; burst++) {
            size_t caret = random(document.size() + 1);
            while (caret > 0 && caret < document.size() && (static_cast<unsigned char>(document[caret]) & 0xC0) == 0x80) caret--;
            std::vector<Press> presses(2 + random(6));
            for (Press& press : presses) press = RandomPress(random, emoji != nullptr);
            std::string problem = Differs(document, caret, obsidian, emoji, presses);
            if (problem.empty()) continue;
            // As few keys, and as few lines, as still differ.
            for (size_t i = 0; i < presses.size();) {
                std::vector<Press> fewer = presses;
                fewer.erase(fewer.begin() + static_cast<std::ptrdiff_t>(i));
                if (Differs(document, caret, obsidian, emoji, fewer).empty()) i++;
                else presses = std::move(fewer);
            }
            for (size_t size = document.size(); one && size > 0; size /= 2) {
                for (size_t at = 0; at < document.size();) {
                    const size_t end = std::min(at + size, document.size());
                    const std::string less = document.substr(0, at) + document.substr(end);
                    const size_t place = caret >= end ? caret - (end - at) : std::min(caret, at);
                    const auto within = [](const std::string& text, size_t i) {
                        return i < text.size() && (static_cast<unsigned char>(text[i]) & 0xC0) == 0x80;
                    };
                    if (within(document, at) || within(document, end) || Differs(less, place, obsidian, emoji, presses).empty()) {
                        at = end;
                        continue;
                    }
                    document = less;
                    caret = place;
                }
            }
            std::string keys;
            for (const Press& press : presses) keys += " " + press.name;
            const std::string start = std::string(document).insert(caret, "\xE2\x96\xAE");
            const std::string differs = Differs(document, caret, obsidian, emoji, presses);
            std::printf("app.pageedit.fast seed %u:%s\n%s\n%s", seed, keys.c_str(), start.c_str(), differs.c_str());
            failures++;
            break;
        }
    }
    CHECK_EQ(failures, 0u);
}
