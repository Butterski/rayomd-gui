// SPDX-License-Identifier: Apache-2.0
// Random keys on the DOCX page (app/pageeditor.h). Each is held against the page and the Markdown before it: what it shows,
// where the caret is, and that all it does not say stays, names, link targets, comments and tables among it. No step goes unheld.
// RGUI_PAGEEDIT_SEEDS=100000 for a long run, RGUI_PAGEEDIT_FROM=n to begin at a seed, RGUI_PAGEEDIT_SEED=n to follow one.
// Each sixth has emoji shown as pictures, or all or none (RGUI_COLOR_EMOJI=1, 0).
#include "emoji_font.h"
#include "page_random.h"

#include "text/emoji.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace {

using rgui::Key;
using rgui::PageEditor;
using rgui::pagemarkdown::AllBlank;
using rgui::pagemarkdown::Begins;
using rgui::pagemarkdown::BlankBehindMarks;
using rgui::pagemarkdown::ClosingBracket;
using rgui::pagemarkdown::Has;
using rgui::pagemarkdown::IsNote;
using rgui::test::kCtrl;
using rgui::test::kLoose;
using rgui::test::kShift;
using rgui::test::kThing;
using rgui::test::kThingEnd;
using rgui::test::PageLine;
using rgui::test::PagePlace;
using rgui::test::PageRig;
using rgui::test::PageView;
using rgui::test::Random;
using rgui::test::TextPosition;

constexpr size_t kNone = std::string::npos;

bool Blank(char c) { return c == ' ' || c == '\n' || c == '\t'; }
bool Small(char c) { return c >= 'a' && c <= 'z'; }

template <typename Test>
bool AnyLine(const PageView& view, Test test) { return std::any_of(view.lines.begin(), view.lines.end(), test); }
template <typename Test>
auto CountLines(const PageView& view, Test test) { return std::count_if(view.lines.begin(), view.lines.end(), test); }

// `text` without the characters that `gone` tells.
template <typename Test>
std::string Without(std::string text, Test gone) {
    text.erase(std::remove_if(text.begin(), text.end(), gone), text.end());
    return text;
}

// ---- the Markdown ----

// What of the Markdown is not seen: the tokens of RandomDocument, but for those that the page shows, and the names given.
struct Unseen {
    std::string text;
    size_t at;
    bool link;   // a link's target
    bool name;
};
// Whether a backslash stands before a character, which none stands before.
bool Escaped(const std::string& markdown, size_t at) {
    size_t marks = 0;
    while (marks < at && markdown[at - 1 - marks] == '\\') marks++;
    return marks % 2 != 0;
}

std::vector<Unseen> UnseenOf(const std::string& markdown, const PageView& view) {
    std::vector<bool> seen(markdown.size() + 1);
    for (const PageLine& line : view.lines) {
        for (size_t at = 0; at < line.text.size(); at++) {
            if (line.text[at] != kThing) {
                seen[line.source[at]] = true;
                continue;
            }
            const size_t end = line.text.find(kThingEnd, at), length = end - at - 1;
            const std::string_view thing = std::string_view(line.text).substr(at + 1, length);
            const bool reference = Begins(thing, "@") || (Begins(thing, "[") && !Begins(thing, "[!["));
            if (reference) std::fill_n(seen.begin() + static_cast<std::ptrdiff_t>(line.source[at]), length, true);
            at = end;
        }
    }
    std::vector<Unseen> found;
    for (size_t at = 0; at + 6 <= markdown.size(); at++) {
        const bool within = at > 0 && Small(markdown[at - 1]);
        if (markdown[at] != 'q' || markdown[at + 5] != 'q' || within || !std::all_of(&markdown[at], &markdown[at] + 6, Small)) continue;
        const size_t name = markdown.rfind("{#", at);
        if (seen[at] || (name != kNone && markdown.find_first_of(" }&](\n", name) > at)) continue;
        const size_t target = markdown.rfind("](", at), tag = markdown.rfind("title=", at);
        // A link without words goes.
        if (target != kNone && markdown[std::min(markdown.find_last_not_of(' ', target - 1), target)] == '[') continue;
        const size_t element = markdown.rfind("<a ", at), open = markdown.find('>', at);
        const bool html = element != kNone && markdown.find('>', element) == open;
        if (html && open != kNone && markdown.compare(open + 1, 4, "</a>") == 0) continue;
        const bool address = html || (target != kNone && markdown.find_first_of(" \n", target) > at), title = tag != kNone && at - tag <= 7;
        const bool link = address || title || (at > 1 && markdown.compare(at - 2, 2, "[[") == 0);
        found.push_back({markdown.substr(at, 6), at, link, false});
        at += 5;
    }
    for (size_t at = markdown.find("{#"); at != kNone; at = markdown.find("{#", at + 1)) {
        const size_t line = markdown.rfind('\n', at) + 1, mark = markdown.find_first_not_of(" >-", line);
        const bool note = markdown.compare(line, 2, "[^") == 0 && markdown.compare(line + 4, 2, "]:") == 0;
        const bool code = markdown.compare(mark, 3, "```") == 0 && markdown.compare(at, 6, "{#lst:") != 0;   // no name of it
        if (seen[at] || Escaped(markdown, at) || note || code) continue;
        const size_t end = markdown.find_first_of(" }&\n", at);   // "&#125;" at its end makes it text
        const bool named = end != kNone && (markdown[end] == '}' || markdown[end] == ' ');
        if (named) found.push_back({markdown.substr(at, end - at), at, false, true});
    }
    return found;
}

// ---- the page ----

std::string Compact(std::string_view text) {
    std::string out;
    std::copy_if(text.begin(), text.end(), std::back_inserter(out), [](char c) { return !Blank(c); });
    return out;
}
std::string Collapsed(std::string_view text) {
    std::string out;
    for (const char c : text) {
        if (!Blank(c)) out += c;
        else if (!out.empty() && out.back() != ' ') out += ' ';
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// Where the picture ends that `thing` begins with, with the link it is in; 0 for none.
size_t PictureEnd(std::string_view thing) {
    if (Begins(thing, "<a") && Has(thing, "<img")) return std::min(thing.find("</a>"), thing.size() - 4) + 4;
    if (Begins(thing, "<img")) return std::min(thing.find('>'), thing.size() - 1) + 1;
    if (!Begins(thing, "![") && !Begins(thing, "[![")) return 0;
    size_t end = thing.find(')', std::min(ClosingBracket(thing, thing.find("![") + 2), thing.size()));
    if (thing[0] == '[' && end != kNone) end = thing.find(')', end + 1);
    return std::min(end, thing.size() - 1) + 1;
}

// Whether a text has a picture right behind another.
bool SideBySide(std::string_view text) {
    for (size_t at = text.find(kThing); at != kNone; at = text.find(kThing, at + 1)) {
        const size_t end = at + 1 + PictureEnd(text.substr(at + 1));
        const size_t next = std::min(text.find_first_not_of(" \n\x03\x04", end), text.size());
        if (end > at + 1 && PictureEnd(text.substr(next)) > 0) return true;
    }
    return false;
}

// Names that lead nowhere now; with `loose`, blanks do not count.
struct Lost : std::vector<std::string> {
    bool loose = false;
};

// A text as two are compared: a run of blanks as one, none beside a picture or a formula that may be a block, a picture without
// its words, which are its caption's too, a reference without the brackets that only set it off, one to a name that is `lost` as
// the text it is then.
std::string Told(std::string_view text, const Lost& lost) {
    std::string out;
    for (size_t at = 0; at < text.size();) {
        if (text[at] == kLoose && at + 1 < text.size() && Blank(text[at + 1])) at++;
        if (text[at] != kThing) {
            out += text[at++];
            continue;
        }
        const size_t end = std::min(text.find(kThingEnd, at), text.size());
        std::string_view thing = text.substr(at + 1, end - at - 1);
        at = std::min(end + 1, text.size());
        const bool reference = thing[0] == '@' || (thing[0] == '[' && thing.find('@') != kNone && thing[1] != '!' && thing[1] != '^');
        const auto told = [&](const std::string& name) { return Has(thing, name.substr(2)); };   // "@fig:x", "@Fig:x"
        if (reference && std::any_of(lost.begin(), lost.end(), told)) {
            out += thing;
            continue;
        }
        if (reference && thing.substr(0, 2) == "[@" && thing.find_first_of(";, ") == kNone) thing = thing.substr(1, thing.size() - 2);
        if (const size_t behind = PictureEnd(thing), next = std::min(thing.find_first_not_of(" \n>", behind), thing.size());
            PictureEnd(thing.substr(next)) > 0) {
            // Pictures side by side.
            for (const std::string_view one : {thing.substr(0, behind), thing.substr(next)}) {
                out += Told(kThing + std::string(one) + kThingEnd, lost);
            }
            continue;
        }
        if (PictureEnd(thing) > 0 || Begins(thing, "$$")) {
            while (!out.empty() && Blank(out.back())) out.pop_back();
            const auto blank = [&](size_t i) { return i < text.size() && Blank(text[i]); };
            while (blank(at) || (at < text.size() && text[at] == kLoose && blank(at + 1))) at++;
        }
        out += kThing;
        // The page has a picture alone or with the link it is in.
        if (Begins(thing, "<a")) thing = thing.substr(std::min(thing.find("<img"), thing.size()));
        if (Begins(thing, "<img")) thing = thing.substr(0, thing.find('>'));
        std::string file;
        if (Begins(thing, "![") || Begins(thing, "[![")) {
            const bool linked = thing[0] == '[';
            file = "picture" + std::string(thing.substr(std::min(ClosingBracket(thing, thing.find("![") + 2), thing.size())));
            const size_t link = linked ? file.find(")](") : kNone;
            if (link != kNone) file.erase(link + 1, file.find(')', link + 1) - link);
            thing = file;
        }
        for (size_t i = 0; i < thing.size(); i++) {
            out += thing[i];
            if (thing[i] != '\n') continue;
            while (i + 1 < thing.size() && (thing[i + 1] == ' ' || thing[i + 1] == '>')) i++;   // the container's marks
        }
        out += kThingEnd;
    }
    return lost.loose ? Compact(out) : Collapsed(out);
}

std::string Unmarked(std::string text) {
    text.erase(std::remove_if(text.begin(), text.end(), [](char c) { return c == kThing || c == kThingEnd; }), text.end());
    return text;
}

// A text without its things.
std::string Bare(std::string_view text) {
    std::string out;
    for (size_t at = 0; at < text.size(); at++) {
        if (text[at] == kThing) at = std::min(text.find(kThingEnd, at), text.size());
        else out += text[at];
    }
    return out;
}

// The box of a task without text shows as text.
std::string Unboxed(std::string out) {
    for (const std::string_view box : {"[ ]", "[]", "[x]"}) {
        for (size_t at = out.find(box); at != kNone; at = out.find(box, at)) out.erase(at, box.size());
    }
    return out;
}

// "Figure" of "Figure 1: ".
std::string Word(const PageLine& line) {
    const size_t space = line.placed ? line.made.find("\xC2\xA0") : kNone;
    return space == kNone ? std::string() : line.made.substr(0, space);
}

std::vector<std::string> Texts(const PageView& view, const Lost& lost) {
    std::vector<std::string> texts;
    for (const PageLine& line : view.lines) {
        std::string text = Unboxed(Told(line.text, lost));
        const std::string word = Word(line);
        if (!word.empty() && !text.empty()) text.insert(0, "<" + word + ">");
        if (!text.empty()) texts.push_back(std::move(text));
    }
    return texts;
}
std::string Joined(const PageView& view, const Lost& lost, PagePlace until = {}) {
    std::string all;
    for (size_t i = 0; i < view.lines.size() && (!until.Valid() || i <= until.line); i++) {
        all += i == until.line ? Told(std::string_view(view.lines[i].text).substr(0, until.at), lost) : Told(view.lines[i].text, lost);
    }
    return Unboxed(std::move(all));
}
std::string Shown(const PageView& view) {
    std::string out;
    for (size_t i = 0; i < view.lines.size(); i++) {
        const PageLine& line = view.lines[i];
        std::string text = line.text;
        if (i == view.caret.line) text.insert(view.caret.at, "\xE2\x96\xAE");
        out += "    [" + line.kind + "] <" + line.made + "> " + text + "\n";
    }
    for (char& c : out) c = c == kThing ? '{' : c == kThingEnd ? '}' : c == kLoose ? '?' : c;
    return out;
}

// ---- a step ----

// What an edit is to leave: the page, and how it may be told.
struct Wanted {
    PageView view;
    size_t from = 0, to = 0;      // the stretch of the Markdown that may go; outside it nothing unseen is lost
    bool all = false;             // comments, names and files in it too, not only the targets of links
    bool joined = false;          // paragraphs may be joined or split
    bool caret = true;
    bool loose = false;           // blanks do not count: the ends of paragraphs that are lines of one then, or the other way round
    bool now = false;             // the page is as it is
    bool fence = false;           // code begins, whose first line may have a name
    bool names = false;           // a heading that becomes something else has no name any more
};

class Walk {
public:
    // With `emoji`, whose switch is on, emoji are pictures.
    Walk(unsigned seed, bool trace, rgui::doc::FontLibrary* emoji)
        : random_(seed), obsidian_(random_(5) == 0), each_(random_(2) == 0), trace_(trace), emoji_(emoji),
          start_(rgui::ui::NormalizeEditorText(rgui::test::RandomDocument(random_, obsidian_))), numbered_(random_(4) == 0),
          rig_(start_, obsidian_, numbered_, emoji_) {}

    // Empty, or what went wrong.
    std::string Run(int steps) {
        std::string problem = rgui::test::CheckPlaces(rig_);
        if (trace_) std::printf("%s\n%s", start_.c_str(), Shown(rgui::test::ViewOf(rig_)).c_str());
        for (int step = 0; step < steps && problem.empty(); step++) {
            if (random_(3) == 0) Press();
            anchor_ = rig_.editor.Anchor();
            problem = Once();
            if (trace_) std::printf("--%s\n%s\n", log_.c_str(), Marked(rig_.Markdown(), rig_.editor.Caret()).c_str());
        }
        if (problem.empty()) {
            const std::string last = rig_.Markdown();
            int groups = 0;
            while (rig_.editor.Undo()) groups++;
            if (rig_.Markdown() != start_) problem = "undoing all";
            while (groups-- > 0) rig_.editor.Redo();
            if (rig_.Markdown() != last) problem = "doing all again";
        }
        if (!problem.empty() && markdown_.empty()) markdown_ = start_;
        return problem;
    }

    std::string Report() const {
        const std::string after = Marked(rig_.Markdown(), rig_.editor.Caret());
        return " after" + log_ + "\n  before:\n" + Marked(markdown_, caret_) + "\n  after:\n" + after + "\n  page before:\n" +
               Shown(before_) + "  page after:\n" + Shown(rgui::test::ViewOf(rig_));
    }

    // The smallest document in which the last step goes wrong in the same way.
    std::string Least(const std::string& problem) const {
        std::string text = markdown_;
        text.insert(caret_, 1, '\x01');
        if (anchor_ != caret_) text.insert(anchor_ + (anchor_ > caret_), 1, '\x02');
        const size_t unplaced = Unplaced(before_);
        const auto fails = [&](const std::string& other) {
            Walk walk(*this, other);
            return walk.Once() == problem && walk.log_ == log_ && Unplaced(walk.before_) <= unplaced;
        };
        if (!fails(text)) return "only after the steps before it";
        for (bool again = true; again;) {
            again = false;
            for (const size_t size : {200, 60, 20, 8, 3, 1}) {
                for (size_t at = 0; at < text.size();) {
                    const auto within = [&](size_t i) { return i < text.size() && (static_cast<unsigned char>(text[i]) & 0xC0) == 0x80; };
                    size_t end = std::min(at + size, text.size());
                    while (within(end)) end++;
                    std::string less = text;
                    less.erase(at, end - at);
                    const auto marks = std::count(less.begin(), less.end(), '\x01') + std::count(less.begin(), less.end(), '\x02');
                    if (marks != (anchor_ == caret_ ? 1 : 2) || !fails(less)) {
                        for (at += size > 3 ? size / 3 : 1; within(at);) at++;
                        continue;
                    }
                    text = less;
                    again = true;
                }
            }
        }
        Walk least(*this, text);
        least.Once();
        return least.Report();
    }

private:
    static std::string Marked(std::string text, size_t caret) { return text.insert(caret, "\xE2\x96\xAE"); }

    // A click anywhere, or at an end of a paragraph.
    void Press() {
        const rgui::doc::PageMap& map = *rig_.page.Map();
        const rgui::doc::Layout& layout = map.Of();
        for (int tries = 0; tries < 20 && !layout.pages.empty(); tries++) {
            TextPosition place;
            if (random_(2)) {
                const uint32_t index = static_cast<uint32_t>(random_(layout.pages.size()));
                const rgui::doc::Page& page = layout.pages[index];
                const auto share = [&] { return static_cast<float>(random_(1000)) / 1000.0f; };
                const float y = share() * (random_(2) ? 1.0f : 0.5f) * page.height;
                place = map.At(index, page.left + share() * (page.width - 2 * page.left), y);
            } else {
                place.part = static_cast<uint32_t>(random_(layout.parts.size()));
                const auto& paragraphs = layout.parts[place.part]->chunk->paragraphs;
                if (paragraphs.empty()) continue;
                place.paragraph = static_cast<uint32_t>(random_(paragraphs.size()));
                place.at = random_(2) ? paragraphs[place.paragraph].textBegin : paragraphs[place.paragraph].textEnd;
            }
            if (!place.Valid() || !map.Sourced(place)) continue;
            rig_.page.Press(place, 1, false);
            rig_.Build();
            return;
        }
    }

    // The step that `other` took, in another document.
    Walk(const Walk& other, const std::string& marked)
        : random_(other.stepped_), obsidian_(other.obsidian_), each_(other.each_), trace_(false), emoji_(other.emoji_), start_(marked),
          numbered_(other.numbered_), rig_(marked, obsidian_, numbered_, emoji_) {}

    std::string Once() {
        if (rig_.editor.HasSelection() && !rgui::test::ViewOf(rig_).selected) rig_.Press(Key::Right);   // from or to what has no place
        before_ = rgui::test::ViewOf(rig_);
        markdown_ = rig_.Markdown();
        caret_ = rig_.editor.Caret();
        log_.clear();
        stepped_ = random_;
        return Step();
    }

    // Whether a paragraph's text has no place in the document.
    static bool Placeless(const PageLine& line) { return (line.text.empty() && !line.made.empty()) || line.text == "\xEF\xBF\xBC"; }
    static size_t Unplaced(const PageView& view) { return static_cast<size_t>(CountLines(view, Placeless)); }

    std::string Step() {
        const size_t kind = random_(100);
        const std::string document = markdown_;
        std::string problem;
        if (before_.selected) {
            problem = kind < 40 ? Move() : kind < 75 ? EraseSelected() : kind < 90 ? SetStyle() : SetBlock();
        } else {
            problem = kind < 45 ? Type() : kind < 65 ? Erase() : kind < 74 ? Enter() : kind < 86 ? Move() : kind < 90 ? Paste()
                    : kind < 94 ? SetStyle() : SetBlock();
        }
        if (problem.empty() && each_ && rig_.Markdown() != document) {
            const std::string after = rig_.Markdown();
            int groups = 0;
            while (groups < 8 && rig_.Markdown() != document && rig_.editor.Undo()) groups++;
            if (rig_.Markdown() != document) return "undoing it";
            while (groups-- > 0) rig_.editor.Redo();
            if (rig_.Markdown() != after) return "doing it again";
            rig_.Build();
        }
        return problem;
    }

    // The caret where it is wanted: as far in all that shows, in a line that shows the same up to there, where a caption may be
    // above it now, or among letters that are the same.
    static bool SamePlace(const PageView& view, const PageView& after, const Lost& lost) {
        const std::string wanted = Joined(view, lost, view.caret), is = Joined(after, lost, after.caret);
        if (wanted == is) return true;
        const auto until = [&](const PageView& of) { return Told(of.lines[of.caret.line].text.substr(0, of.caret.at), lost); };
        const std::string here = until(view), there = until(after);
        const auto told = [&](const PageView& of) { return Told(of.lines[of.caret.line].text, lost); };
        if (here == there && (!here.empty() || told(view) == told(after))) return true;
        const std::string &less = wanted.size() < is.size() ? wanted : is, &more = wanted.size() < is.size() ? is : wanted;
        return !less.empty() && more.compare(0, less.size(), less) == 0 && more.find_first_not_of(less.back(), less.size()) == kNone;
    }

    // All that shows in letters, with what has no place and without things and numbers.
    static std::string Loose(const PageView& view, const Lost& lost) {
        std::string all;
        for (const PageLine& line : view.lines) all += line.text.empty() ? Compact(line.made) : Told(line.text, lost);
        all = Bare(all);
        for (size_t at = all.find("\xEF\xBF\xBC"); at != kNone; at = all.find("\xEF\xBF\xBC", at)) all.erase(at, 3);
        return Compact(all);
    }
    // The same where each paragraph's text has a place before and after: a cell the engine finds in the Markdown only now is not
    // the edit's.
    static bool SameSeen(const PageView& view, const PageView& after, const Lost& lost) {
        if (Unplaced(view) + Unplaced(after) == 0) return false;
        if (Loose(view, lost) == Loose(after, lost)) return true;
        if (view.lines.size() != after.lines.size()) return false;
        for (size_t i = 0; i < view.lines.size(); i++) {
            const PageLine &line = view.lines[i], &other = after.lines[i];
            if (!Placeless(line) && !Placeless(other) && Told(line.text, lost) != Told(other.text, lost)) return false;
        }
        return true;
    }

    // A note is shown while a reference to it is.
    void DropNotes(PageView& view, const PageView& after) const {
        const auto noted = [](const PageView& in, const std::string& mark) {
            return AnyLine(in, [&](const PageLine& line) { return Has(line.text, kThing + mark + kThingEnd); });
        };
        for (size_t i = 0; i < view.lines.size(); i++) {
            if (view.lines[i].kind != "10.0" || view.lines[i].begin == 0) continue;
            const size_t start = markdown_.rfind("[^", view.lines[i].begin), end = markdown_.find(']', start);
            if (start == kNone || end == kNone) continue;
            const std::string mark = markdown_.substr(start, end + 1 - start);
            if (noted(after, mark) || !noted(before_, mark)) continue;
            view.lines[i].text.clear();
        }
    }

    static bool IsHeading(const PageLine& line) { return Begins(line.kind, "1."); }
    static bool IsCell(const PageLine& line) { return Begins(line.kind, "8"); }
    std::string Source(const PageLine& line) const { return markdown_.substr(line.begin, line.end - line.begin); }

    // Whether a heading has a picture, which it does not show.
    bool PictureInHeading() const {
        return AnyLine(before_, [&](const PageLine& line) { return IsHeading(line) && HasPicture(Source(line)); });
    }
    static bool HasPicture(const std::string& markdown) { return Has(markdown, "!["); }

    // Whether a name is given twice: which one has it depends on all the others.
    static bool Twice(const std::string& markdown) {
        for (size_t at = markdown.find("{#"); at != kNone; at = markdown.find("{#", at + 1)) {
            const std::string name = markdown.substr(at, markdown.find_first_of(" }", at) - at);
            if (name.size() > 3 && markdown.find(name, at + 1) != kNone) return true;
        }
        return false;
    }

    // Whether a picture stands in the words of another.
    static bool Nested(const std::string& markdown) {
        // Nor references in brackets in others, or in a link to a note.
        for (size_t at = markdown.find("@"); at != kNone; at = markdown.find("@", at + 1)) {
            const size_t open = markdown.rfind('[', at);
            const size_t more = open != kNone && open > 0 ? markdown.find_last_of("[]\n", open - 1) : kNone;
            const bool within = open != kNone && markdown.find(']', open) > at;
            if (within && more != kNone && markdown[more] == '[' && !Escaped(markdown, more)) return true;
        }
        for (size_t at = markdown.find("!["); at != kNone; at = markdown.find("![", at + 2)) {
            int depth = 0;
            for (size_t i = at + 2; i < markdown.size() && depth >= 0 && markdown[i] != '\n'; i++) {
                if (markdown.compare(i, 2, "![") == 0) return true;
                if (markdown[i] == '\\') i++;
                else depth += markdown[i] == '[' ? 1 : markdown[i] == ']' ? -1 : 0;
            }
        }
        return false;
    }

    // The same with `text` typed at the caret.
    std::string Check(Wanted wanted, const std::string& text) {
        wanted.view.lines[before_.caret.line].text.insert(before_.caret.at, text);
        wanted.view.caret.at += std::min(text.size(), text.find_last_not_of(' ') + 1);
        return Check(std::move(wanted));
    }

    // Holds the page and the Markdown against what is wanted.
    std::string Check(Wanted wanted) {
        const PageView after = rgui::test::ViewOf(rig_);
        const std::string markdown = rig_.Markdown();
        if (!wanted.now) DropNotes(wanted.view, after);
        if (!rig_.page.Current()) return "the page is not up to date";
        if (Has(markdown, "\xC2\xA0") || Has(markdown, PageEditor::kGhost)) return "what the engine made is in the document";
        if (std::string places = rgui::test::CheckPlaces(rig_); !places.empty()) return places;

        if (Has(markdown, "<!-->") || Has(markdown, "<!--->")) return {};   // a comment or the beginning of one
        for (size_t at = markdown.find("<!"); at != kNone; at = markdown.find("<!", at + 1)) {
            if (markdown.compare(at, 4, "<!--") != 0) return {};
        }
        // Which the engine reads this way or that.
        if (Nested(markdown) || Nested(markdown_) || (Unplaced(after) > 0 && AtComment(markdown))) return {};

        // Nothing unseen is gone but what may go, as often as it stands there.
        std::vector<Unseen> left = UnseenOf(markdown, after);
        Lost lost;
        lost.loose = wanted.loose;
        std::vector<Unseen> gone;
        for (const Unseen& one : UnseenOf(markdown_, before_)) {
            // A name is text then; what else is there is seen now.
            if (one.name ? before_.named != after.named : Has(markdown, one.text)) continue;
            const auto alike = [&](const Unseen& other) { return other.name == one.name && other.text == one.text; };
            const auto same = std::find_if(left.begin(), left.end(), alike);
            if (same != left.end()) left.erase(same);
            else gone.push_back(one);
        }
        for (const Unseen& one : left) {
            const bool may = wanted.fence || before_.named != after.named || Has(markdown, "![![");
            if (one.name && !may) return "a name is made: " + one.text;
        }
        // A listing or a table that lost its words, or another's caption below what went, has no number.
        for (const Unseen& one : UnseenOf(markdown_, before_)) {
            const auto told = [&](const PageView& view) {
                return AnyLine(view, [&](const PageLine& line) { return Has(Bare(line.text), one.text.substr(2)); });
            };
            if (!(wanted.all || wanted.names) || !one.name || !told(after) || told(before_)) continue;
            lost.push_back(one.text);
            gone.erase(std::remove_if(gone.begin(), gone.end(), [&](const Unseen& other) { return other.text == one.text; }), gone.end());
        }
        const std::vector<Unseen> now = UnseenOf(markdown, after);
        for (const Unseen& one : gone) {
            const auto same = [&](const Unseen& other) { return other.name == one.name && other.text == one.text; };
            const auto may = [&](const Unseen& other) {
                const bool tag = other.at >= 7 && markdown_.compare(other.at - 7, 7, "title=\"") == 0;   // whose other end went
                const bool within = other.at + other.text.size() > wanted.from && other.at < wanted.to;
                const bool section = other.name && other.text.compare(2, 4, "sec:") == 0;
                return (within && (wanted.all || other.link)) || (tag && wanted.all) || (wanted.names && section);
            };
            const std::vector<Unseen> had = UnseenOf(markdown_, before_);
            const auto free = [&](const Unseen& other) { return same(other) && may(other); };
            if (std::count_if(gone.begin(), gone.end(), same) > std::count_if(had.begin(), had.end(), free)) return "lost: " + one.text;
            // One given twice is there as long as one of them is.
            if (one.name && std::none_of(now.begin(), now.end(), same)) lost.push_back(one.text);
        }
        for (std::string& name : lost) name = "@" + name.substr(2);
        if (before_.named != after.named) return {};   // all shows as it is written then, or does no more

        if (trace_) std::printf("wanted %s\nshown  %s\n", Joined(wanted.view, lost).c_str(), Joined(after, lost).c_str());
        const auto notes = [](const PageView& of) { return CountLines(of, [](const PageLine& line) { return line.kind == "10.0"; }); };
        if (notes(after) > notes(before_)) return {};   // a reference shows, and with it its note
        if (wanted.joined) {
            if (Joined(wanted.view, lost) != Joined(after, lost) && !SameSeen(wanted.view, after, lost)) {
                // A table's caption may be another table's, above or below it, when words between them go.
                std::vector<std::string> had = Texts(wanted.view, lost), has = Texts(after, lost);
                std::sort(had.begin(), had.end());
                std::sort(has.begin(), has.end());
                if (had == has) return {};
                // One given twice shows its other words.
                const std::vector<std::string> before = Texts(before_, lost);
                const auto fresh = [&](const std::string& text) {
                    return text[0] == '<' && std::find(before.begin(), before.end(), text) == before.end();
                };
                has.erase(std::remove_if(has.begin(), has.end(), fresh), has.end());
                // Nor does the first of two captions side by side show.
                for (std::vector<std::string>* const list : {&had, &has}) {
                    const auto caption = [](const std::string& text) { return text[0] == '<'; };
                    list->erase(std::remove_if(list->begin(), list->end(), caption), list->end());
                }
                const auto captions = [](const PageView& of) {
                    return CountLines(of, [](const PageLine& line) { return !Word(line).empty(); });
                };
                const auto taken = [&](const PageLine& line) {
                    const std::string words = Compact(line.text);
                    return !Word(line).empty() && AnyLine(wanted.view, [&](const PageLine& other) {
                        const std::string text = Compact(other.text);
                        return text == ":" + words || text == "Listing:" + words;
                    });
                };
                // It stands beside another block now.
                if (captions(after) > captions(wanted.view) || AnyLine(after, taken)) return {};
                if (wanted.all && (had == has || captions(wanted.view) != captions(after))) return {};
                if (Twice(markdown_) || PictureInHeading()) return {};
                if (markdown_.find("\n-\n") != kNone || (markdown_.size() > 1 && markdown_.compare(markdown_.size() - 2, 2, "\n-") == 0)) {
                    // A '-' alone is an item, text or the line under a heading by all that is above and below it.
                    const auto dashes = [](std::string text) { return Without(std::move(text), [](char c) { return Has("-= ", c); }); };
                    if (dashes(Joined(wanted.view, lost)) == dashes(Joined(after, lost))) return {};
                }
                // Nor is the name of a caption that is another block's now.
                for (std::vector<std::string>* const list : {&had, &has}) {
                    for (std::string& text : *list) {
                        for (size_t at = text.find("{#"); at != kNone; at = text.find("{#", at)) {
                            text.erase(at, std::min(text.find('}', at), text.size() - 1) + 1 - at);
                        }
                    }
                    std::sort(list->begin(), list->end());
                }
                if (had == has) return {};
                // A reference that is text ends the link it is in.
                if (!lost.empty() && Has(markdown, "](http") && Has(Joined(after, lost), "](http")) return {};
                // A reference to what went is text, with what stands around it.
                const auto letters = [](std::string text) {
                    return Without(std::move(text), [](char c) { return Has(" []()@:;.-<>\x03\x04", c); });
                };
                if (!lost.empty() && letters(Joined(wanted.view, lost)) == letters(Joined(after, lost))) return {};
                // The sentence around a formula that went is read as one.
                const bool formula = wanted.from < wanted.to && Has(markdown_.substr(wanted.from, wanted.to - wanted.from), "$$");
                const auto marks = [&](std::string text) {
                    return Without(std::move(text), [&](char c) { return Has(formula ? " *_~`" : "*_~`", c); });
                };
                if (wanted.all && marks(Joined(wanted.view, lost)) == marks(Joined(after, lost))) return {};
                // What stood around a bracket that went may be a reference now.
                const bool same = Unmarked(Joined(wanted.view, lost)) == Unmarked(Joined(after, lost));
                return same && (wanted.all || wanted.names) ? "" : "the text is another";
            }
            std::vector<std::string> words, others;
            for (const PageLine& line : wanted.view.lines) words.push_back(line.text.empty() ? std::string() : Word(line));
            for (const PageLine& line : after.lines) others.push_back(line.text.empty() ? std::string() : Word(line));
            for (std::vector<std::string>* const list : {&words, &others}) {
                list->erase(std::remove(list->begin(), list->end(), std::string()), list->end());
                std::sort(list->begin(), list->end());
            }
            if (!wanted.all && words != others) return "the captions are others";
        } else {
            if (!after.caret.Valid() && AtComment(markdown)) return {};   // the engine has no places for what is behind one
            if (Texts(wanted.view, lost) != Texts(after, lost) && !SameSeen(wanted.view, after, lost)) return "the page shows another text";
            const bool held = Unplaced(before_) == 0 && after.lines.size() == wanted.view.lines.size() && notes(after) == notes(before_);
            for (size_t i = 0; held && !before_.selected && i < after.lines.size(); i++) {
                const std::string &is = after.lines[i].text, &was = wanted.view.lines[i].text;
                if (i == before_.caret.line || is.empty() || was.empty()) continue;
                if (Collapsed(Told(is, lost)) != Collapsed(Told(was, lost))) return "another paragraph changed";
            }
        }
        if (wanted.caret && !after.selected && wanted.view.caret.Valid()) {
            if (after.caret.Valid() && SideBySide(after.lines[after.caret.line].text)) return {};   // among those pictures
            if ((!after.caret.Valid() || Unplaced(after) + Unplaced(before_) > 0) && SameSeen(wanted.view, after, lost)) return {};
            const bool nothing = Told(wanted.view.lines[wanted.view.caret.line].text, lost).empty();
            if (!after.caret.Valid()) {
                const bool link = rig_.editor.Caret() > 0 && markdown[rig_.editor.Caret() - 1] == ')';
                return BelowComment(markdown) || link || nothing ? "" : "the caret has no place";
            }
            if (AtComment(markdown) || (wanted.all && nothing)) return {};
            if (!SamePlace(wanted.view, after, lost)) return "the caret is elsewhere";
        }
        return {};
    }

    // Whether the caret is before a comment that begins its line.
    bool AtComment(const std::string& markdown) const {
        const size_t line = rig_.editor.Caret() > 0 ? markdown.rfind('\n', rig_.editor.Caret() - 1) + 1 : 0;
        const size_t start = std::min(markdown.find_first_not_of(" >-*+.0123456789[]xX", line), markdown.size());
        return markdown.compare(start, 1, "<") == 0;
    }
    // An empty line there is a part of the comment for the engine.
    bool BelowComment(const std::string& markdown) const {
        if (AtComment(markdown)) return true;
        const size_t caret = rig_.editor.Caret(), above = caret > 1 ? markdown.rfind('\n', caret - 1) : kNone;
        return above != kNone && above > 0 && markdown.compare(markdown.rfind('\n', above - 1) + 1, 4, "<!--") == 0;
    }

    const PageLine& Line() const { return before_.lines[before_.caret.line]; }
    // Whether the caret is at a rule, or at a picture or formula that is all its paragraph has: text may go beside it.
    bool AtBlock() const {
        const PageLine& line = Line();
        const std::string text = Compact(line.text);
        if (line.rule || line.kind[0] == '6' || text == "\xEF\xBF\xBC") return true;
        if (text.empty() && !line.made.empty() && Word(line).empty()) return true;
        const bool alone = !text.empty() && text[0] == kThing && text.find(kThingEnd) + 1 == text.size();
        return alone && (Has("!$<", text[1]) || text.compare(1, 2, "[!") == 0);
    }

    std::string Type() {
        static const char* const kOften[] = {"a", "b", "Z", "7", " ", " ", "*", "_", "`", "[", "]", "(", ")", "<", ">", "&", "~", "#", "-",
                                             "+", ".", "!", "|", "\\", "$", ":", "=", "@", "\"", "{", "}", ";", "^", "%", "\xC5\xBC",
                                             "\xE4\xB8\xAD", "\xD7\xA9", "\xF0\x9F\x98\x80"};
        static const char* const kSeldom[] = {"@fig:x", "{#fig:z}", "{#sec:z}", "{#eq:z}", ": ", "$$", "```", "](", "<!--"};
        const bool picture = emoji_ && random_(3) == 0;
        const std::string text = picture ? random_(rgui::test::kAllEmoji) : random_(8) ? random_(kOften) : random_(kSeldom);
        log_ += " '" + text + "'";
        if (picture) rig_.TypeWhole(text);
        else rig_.Type(text);
        Wanted wanted;
        wanted.view = before_;
        wanted.from = wanted.to = caret_;
        const std::string typed = Compact(text);
        if (rig_.Markdown() == markdown_ && Refused(text)) return Check(wanted);
        // What the engine reads otherwise.
        const bool across = before_.caret.Valid() && Has(typed, '`') && Has(Source(Line()), "[^");
        const bool cell = before_.caret.Valid() && IsCell(Line()) && Source(Line()).find_first_of("@$") != kNone;
        if (across || cell) return rgui::test::CheckPlaces(rig_);
        if (InTitle(typed)) return rgui::test::CheckPlaces(rig_);
        if (!before_.caret.Valid() && Unplaced(before_) > 0) return rgui::test::CheckPlaces(rig_);
        // In what does not show.
        const auto same = [&] { return Joined(rgui::test::ViewOf(rig_), {}) == Joined(before_, {}); };
        if (!before_.caret.Valid() && same()) return rgui::test::CheckPlaces(rig_);
        if (!before_.caret.Valid()) return typed.empty() ? Check(wanted) : Apart(wanted, text, 0, before_.lines.size());
        if (Placeless(Line())) return rgui::test::CheckPlaces(rig_);
        PageLine& line = wanted.view.lines[before_.caret.line];
        const PageView after = rgui::test::ViewOf(rig_);
        if (typed.empty() && Compact(line.text) == ":") return rgui::test::CheckPlaces(rig_);   // a listing's caption begins
        if (typed.empty()) {
            // A marker and a space make a block of the paragraph.
            const std::string head = Compact(line.text.substr(0, before_.caret.at));
            static const char* const kMarkers[] = {"#", "##", "###", "####", "#####", "######", "-", "*", "+", ">", "[]", "[x]", "[X]",
                                                   "-[]", "-[x]", "1.", "1)"};
            const bool number = !head.empty() && head.find_first_not_of("0123456789") == head.size() - 1 && Has(".)", head.back());
            const bool marker = number || std::find(std::begin(kMarkers), std::end(kMarkers), head) != std::end(kMarkers);
            Lost loosely;
            loosely.loose = true;
            const auto tasks = [](const PageView& of) { return CountLines(of, [](const PageLine& one) { return Has(one.kind, "task"); }); };
            if (marker && (Texts(after, loosely) != Texts(before_, loosely) || tasks(after) != tasks(before_))) {
                line.text.erase(0, before_.caret.at);
                wanted.view.caret.at = 0;
                wanted.joined = true;   // a picture is a block in it
                return Check(wanted);
            }
            if (!Check(wanted).empty()) {
                if (std::string problem = Check(wanted, " "); !problem.empty()) return problem;
            }
            // Behind a character the space shows.
            const size_t at = before_.caret.at, shown = caret_ > 0 ? markdown_.find_last_not_of(" >", caret_ - 1) : kNone;
            const bool behind = at > 0 && !Blank(line.text[at - 1]) && line.text[at - 1] != kThingEnd;
            const bool within = caret_ > 0 && shown != kNone && markdown_[shown] != '\n' && markdown_.find("$$", caret_) > caret_ + 3;
            if (behind && within && after.caret.Valid()) {
                const PageLine& now = after.lines[after.caret.line];
                const size_t caret = rig_.editor.Caret(), place = after.caret.at;
                const bool wraps = caret < rig_.Markdown().size() && rig_.Markdown()[caret] == '\n' && at < line.text.size();
                const bool next = place < now.text.size() && now.text[place] == ' ', last = place > 0 && Blank(now.text[place - 1]);
                if (!wraps && !next && !last && !InCode(at, line) && !Begins(line.text, "[ ]")) return "the space is not there";
            }
            return {};
        }
        if (text.size() > 1 && Refused(text) && !line.code) {
            // Some of its characters.
            for (size_t some = 0; some < size_t(1) << text.size(); some++) {
                std::string taken;
                for (size_t i = 0; i < text.size(); i++) taken += some >> i & 1 ? std::string(1, text[i]) : std::string();
                if (Joined(after, {}).size() != Joined(before_, {}).size() + taken.size()) continue;
                Wanted one = wanted;
                one.view.lines[before_.caret.line].text.insert(before_.caret.at, taken);
                one.view.caret.at += taken.size();
                if (Check(one).empty()) return {};
            }
        }
        // Of two blanks side by side the page shows one, both with text between them.
        const bool blank = before_.caret.at > 0 && Blank(line.text[before_.caret.at - 1]);
        const bool hidden = blank && BlankBehindMarks(std::string_view(markdown_).substr(caret_, markdown_.find('\n', caret_) - caret_));
        if (hidden && Check(wanted, text + " ").empty()) return {};
        line.text.insert(before_.caret.at, text);
        wanted.view.caret.at += text.size();
        if (AtBlock()) wanted.joined = true;
        else return Check(wanted);
        // It may stand above or below.
        if (Check(wanted).empty()) return {};
        const bool placed = !Line().text.empty();
        return placed ? Apart(wanted, text, before_.caret.line, std::min(before_.caret.line + 2, before_.lines.size()))
                      : Apart(wanted, text, 0, before_.lines.size());
    }

    // Whether the caret is at the end of inline code, whose last space the page may leave out.
    bool InCode(size_t at, const PageLine& line) const {
        if (at >= line.source.size()) return false;
        const size_t source = markdown_.find_first_not_of(' ', line.source[at] == line.end ? caret_ : line.source[at]);
        return source < markdown_.size() && markdown_[source] == '`';
    }

    // Whether the caret is in the name of a note, which brackets, bars and marks of code are none of.
    bool InNoteName() const {
        const size_t at = Line().source[before_.caret.at], open = obsidian_ && at > 1 ? markdown_.rfind("[[", at) : kNone;
        const size_t close = open == kNone ? kNone : markdown_.find("]]", open);
        return close != kNone && close >= std::min(at, caret_) && markdown_.find('\n', open) > close;
    }

    // Whether there is what begins a callout, which is one, with a title that shows otherwise, only as the first of a quote.
    bool Titled() const { return obsidian_ && markdown_.find("[!") != kNone; }

    // Whether a backslash is in an alert's title, which the engine reads twice in Obsidian's dialect.
    bool InTitle(const std::string& typed) const {
        const size_t line = before_.caret.Valid() ? markdown_.rfind('\n', Line().begin - (Line().begin > 0)) + 1 : 0;
        const bool title = markdown_.compare(line, 4, "> [!") == 0 || markdown_.compare(line, 3, ">[!") == 0;
        const std::string all = typed + (before_.caret.Valid() ? Line().text : std::string());
        return title && all.find_first_of("\\`*_~[<&=") != kNone;
    }

    // Whether text may be left out: a backslash before what looks like a reference, a mark that ends code or a caption in it.
    bool Refused(const std::string& text) const {
        if (!before_.caret.Valid()) return false;
        const PageLine& line = Line();
        const char next = line.text[before_.caret.at], last = before_.caret.at > 0 ? line.text[before_.caret.at - 1] : ' ';
        const bool heading = IsHeading(line), cell = IsCell(line);
        // Beside a reference in a heading.
        if (heading && (next == '@' || next == kThing || last == kThingEnd || Has(text, '@'))) return true;
        if (text[0] == '@' && (last == '@' || (last == '\\' && cell))) return true;
        const size_t above = markdown_.rfind('\n', caret_ - (caret_ > 0)) + 1, group = markdown_.rfind("[@", caret_);
        if (obsidian_ && Has(text, '`') && markdown_.find("==", above) < markdown_.find('\n', caret_)) return true;
        if (text == "\\" && (next == '@' || (next == kThing && line.text[before_.caret.at + 1] == '@'))) return true;
        if (heading && Has(line.text, '@') && text.find_first_of("]_*") != kNone) return true;
        if (heading && text == "}") return true;
        if (InNoteName() && std::ispunct(static_cast<unsigned char>(text[0]))) return true;   // in the name of a note
        if (text.find(']') != kNone && markdown_.compare(caret_, 2, "](") == 0) return true;   // at a link's end
        if (Has(text, ']') && group != kNone && markdown_.find(']', group) >= caret_) return true;   // which would end one of references
        if (markdown_.compare(line.begin, 4, "<!--") == 0) return true;   // which stays before the text
        if (cell && Has(Source(line), '$')) return true;   // where the page does not say what is code or bold
        if (last == kThingEnd && text[0] >= '0' && text[0] <= '9') return true;   // behind a formula
        if (cell && Has(line.text + text, '@')) return true;   // which a cell shows otherwise
        return !Word(line).empty() && text.find_first_of("[]()`\"") != kNone;
    }

    // Checks `text` as a paragraph of its own, before one of [first, last].
    std::string Apart(Wanted wanted, const std::string& text, size_t first, size_t last) {
        std::string problem;
        for (size_t place = first; place <= last; place++) {
            wanted.view = before_;
            PageLine own;
            own.text = text;
            wanted.view.lines.insert(wanted.view.lines.begin() + static_cast<std::ptrdiff_t>(place), own);
            wanted.view.caret = {place, text.size()};
            problem = Check(wanted);
            if (problem.empty()) break;
        }
        return problem;
    }

    std::string Erase() {
        const bool forward = random_(2) != 0;
        log_ += forward ? " Delete" : " Backspace";
        rig_.Press(forward ? Key::Delete : Key::Backspace);
        Wanted wanted;
        wanted.view = before_;
        if (!before_.caret.Valid()) return rgui::test::CheckPlaces(rig_);
        const bool ends = !forward && caret_ > 0 && markdown_[caret_ - 1] == ' ' && markdown_[caret_] == '\n';
        if (ends && rig_.Markdown() == std::string(markdown_).erase(caret_ - 1, 1)) {
            return rgui::test::CheckPlaces(rig_);   // the space at a line's end, which the page has once with that
        }
        PageLine& line = wanted.view.lines[before_.caret.line];
        const std::string text = line.text;
        size_t from = before_.caret.at, to = from;
        const auto within = [&](size_t at) { return at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80; };
        if (forward && to < text.size()) {
            if (text[to] == kLoose) to++;
            to = text[to] == kThing ? text.find(kThingEnd, to) + 1 : to + 1;
            while (within(to)) to++;
            if (size_t begin = 0, end = 0; emoji_ && rgui::text::EmojiAround(text, to, begin, end)) to = end;
        } else if (!forward && from > 0) {
            from = text[from - 1] == kThingEnd ? text.rfind(kThing, from - 1) : from - 1;
            while (from > 0 && within(from)) from--;
            if (size_t begin = 0, end = 0; emoji_ && rgui::text::EmojiAround(text, from, begin, end)) from = begin;
        }
        // A caption without words is none, an item goes with what is in it.
        if (text.empty() && (!Word(line).empty() || Has(line.kind, "item"))) return rgui::test::CheckPlaces(rig_);
        if (rig_.Markdown() == markdown_) {
            // A backslash before what would show it no more, what a cell shows otherwise, and a part of a sentence around a formula.
            const bool escapes = from > 0 && text[from - 1] == '\\' && to < text.size() && (text[to] == '@' || text[to] == kThing);
            const size_t start = LineOf(line.begin);
            const bool sentence = from != to && Has(markdown_.substr(start, line.begin - start), "$$");
            if (escapes || sentence || (IsCell(line) && Has(text, '@')) || markdown_.compare(line.begin, 4, "<!--") == 0) return {};
        }
        if (from == to || text[from] == kLoose) {
            // At an end of the paragraph it joins the next one, takes the marker off it, or only the caret moves on.
            if (Titled()) return rgui::test::CheckPlaces(rig_);
            wanted.joined = wanted.loose = wanted.names = wanted.fence = true;   // a formula in the item is a block then, which has a name
            return Check(wanted);
        }
        line.text.erase(from, to - from);
        wanted.view.caret.at = from;
        const bool thing = text[from] == kThing;
        // One of two pictures side by side.
        const std::string of = text.substr(from, to - from);
        if (SideBySide(of)) return rgui::test::CheckPlaces(rig_);
        wanted.from = from > 0 ? line.source[from - 1] : line.begin;
        wanted.to = to < text.size() ? line.source[to] : line.end;
        wanted.all = thing || Compact(line.text).empty();
        // A link's target goes with its last word.
        const size_t end = markdown_.find_first_not_of(' ', wanted.to);
        if (end != kNone && markdown_.compare(end, 2, "](") == 0) wanted.to = markdown_.find(')', end);
        // So does that of an element.
        const size_t element = wanted.from > 0 ? markdown_.rfind("<a ", wanted.from) : kNone;
        if (element != kNone && wanted.to < markdown_.size() && markdown_.compare(wanted.to, 4, "</a>") == 0) wanted.from = element;
        if (rig_.Markdown() == markdown_ && (caret_ < line.begin || caret_ > line.end)) return {};   // the caret comes to the text first
        // The sentence around it is one again.
        const std::string_view gone = std::string_view(text).substr(std::min(from + 1, text.size()));
        if (thing && (Begins(gone, "$$") || PictureEnd(gone) > 0)) wanted.joined = true;
        if (thing && text.compare(from + 1, 1, "@") != 0) {
            TakeCaptions(wanted.view, before_.caret.line);
        }
        if (line.code && text.compare(0, 3, "```") == 0) wanted.joined = true;   // it was no fence for what goes
        std::string problem = Check(wanted);
        // One of two blanks side by side, of which the page shows one.
        if (problem.empty() || !AllBlank(text.substr(from, to - from))) return problem;
        line.text = text;
        return Check(wanted);
    }

    std::string Enter() {
        const bool soft = random_(4) == 0;
        log_ += soft ? " Shift+Enter" : " Enter";
        rig_.Press(Key::Enter, soft ? kShift : 0);
        if (before_.caret.Valid()) {
            // A caption without words; a box goes; a picture shows, which a heading does not.
            const bool words = !Word(Line()).empty() && Line().text.empty(), box = Unboxed(Compact(Line().text)).empty();
            if (words || box || (IsHeading(Line()) && HasPicture(Source(Line())))) return rgui::test::CheckPlaces(rig_);
        }
        if (soft && before_.caret.Valid() && AtBlock()) return rgui::test::CheckPlaces(rig_);
        Wanted wanted;
        wanted.view = before_;
        if (before_.caret.Valid() && before_.caret.at == Line().text.size() && (Line().kind == "10.0" || IsPicture(Line()))) {
            // Behind a note, which the page shows at its end, or a figure with its caption.
            if (!IsPicture(Line())) return Apart(wanted, {}, 0, before_.lines.size());
            return Apart(wanted, {}, before_.caret.line, std::min(before_.caret.line + 2, before_.lines.size()));
        }
        if (Titled() || markdown_.find(")  ![") != kNone) return rgui::test::CheckPlaces(rig_);
        wanted.joined = wanted.loose = true;
        if (before_.caret.Valid() && !soft && Line().kind[0] != '8' && !Line().code && rig_.Markdown() != markdown_) {
            const PageView after = rgui::test::ViewOf(rig_);
            const auto before = [&] { return after.lines[after.caret.line].text.substr(0, after.caret.at); };
            const bool told = after.caret.Valid() && !BelowComment(rig_.Markdown());
            if (told && !Unboxed(Compact(before())).empty()) return "the caret is not where a paragraph begins";
        }
        if (before_.caret.Valid() && !soft) {
            // "---" is a rule then, "```" the beginning of code.
            PageLine& line = wanted.view.lines[before_.caret.line];
            const std::string text = Compact(line.text);
            const bool end = Compact(line.text.substr(before_.caret.at)).empty();
            const PageView after = rgui::test::ViewOf(rig_);
            const bool begins = text == "---" || text == "***" || text == "___" || Begins(text, "```");
            if (end && begins && Joined(after, {}) != Joined(before_, {})) {
                line.text.clear();
                wanted.view.caret.at = 0;
                wanted.fence = true;
            }
        }
        return Check(wanted);
    }

    std::string Move() {
        static constexpr Key kKeys[] = {Key::Left, Key::Right, Key::Up, Key::Down, Key::Home, Key::End};
        const size_t which = random_(std::size(kKeys));
        const uint8_t mods = static_cast<uint8_t>((random_(2) ? kShift : 0) | (random_(4) == 0 && which != 2 && which != 3 ? kCtrl : 0));
        log_ += " Move" + std::to_string(which) + (mods & kShift ? "s" : "") + (mods & kCtrl ? "c" : "");
        for (size_t left = 1 + random_(6); left > 0; left--) rig_.Press(kKeys[which], mods);
        if (rig_.Markdown() != markdown_) return "moving changed the document";
        return rgui::test::CheckPlaces(rig_);
    }

    static bool IsPicture(const PageLine& line) { return Begins(line.text, "\x03![") || Begins(line.text, "\x03[!["); }

    // A figure goes with its caption.
    static void TakeCaptions(PageView& view, size_t figure) {
        const PageLine& line = view.lines[figure];
        for (PageLine& other : view.lines) {
            if (&other == &line || !other.placed || Word(other).empty() || other.begin < line.begin || other.end > line.end) continue;
            other.text.clear();
            other.made.clear();
        }
    }

    size_t LineOf(size_t at) const { return at > 0 ? markdown_.rfind('\n', at - 1) + 1 : 0; }

    // What is left without the selected text. A picture stays when some of its caption does.
    // `codeStays`: that before the caption that is its, where the selection begins.
    Wanted WithoutSelected(bool codeStays = false, bool together = false) const {
        Wanted wanted;
        wanted.view = before_;
        wanted.joined = wanted.all = true;
        std::vector<PageLine>& lines = wanted.view.lines;
        const PagePlace from = before_.from, to = before_.to;
        wanted.from = std::min(rig_.editor.Caret(), rig_.editor.Anchor());
        wanted.to = std::max(rig_.editor.Caret(), rig_.editor.Anchor());
        if (from.line == to.line) {
            if (from.at == 0 && IsPicture(lines[from.line])) TakeCaptions(wanted.view, from.line);
            wanted.from = std::min(wanted.from, from.at > 0 ? lines[from.line].source[from.at - 1] : LineOf(lines[from.line].begin));
            wanted.to = std::max(wanted.to, lines[to.line].source[to.at]);
            // All of it.
            const std::string left = lines[from.line].text.substr(0, from.at) + lines[from.line].text.substr(to.at);
            if (Compact(left).empty()) wanted.to = std::min(markdown_.find('\n', wanted.to), markdown_.size());
            lines[from.line].text.erase(from.at, to.at - from.at);
            wanted.view.caret = from;
            return wanted;
        }
        wanted.names = lines[to.line].kind.compare(0, 2, "1.") == 0;   // the rest of a heading joins what is before it
        for (size_t i = from.line; i <= to.line; i++) {
            const PageLine& last = before_.lines[to.line];
            const bool rest = !Compact(last.text.substr(to.at)).empty();
            const bool caption = i + 1 == to.line && !Word(last).empty() && last.placed;
            const bool picture = caption && rest && last.begin >= lines[i].begin && last.end <= lines[i].end;
            if (lines[i].placed) {
                // Whole paragraphs with what their lines have besides their text, a name among it.
                const size_t start = i == from.line && from.at > 0 ? lines[i].source[from.at - 1] : LineOf(lines[i].begin);
                const size_t below = std::min(markdown_.find('\n', lines[i].end), markdown_.size());
                wanted.from = std::min(wanted.from, start);
                wanted.to = std::max(wanted.to, i == to.line && rest ? last.source[to.at] : picture ? wanted.to : below);
            }
            const bool kept = codeStays && lines[i].code && i > from.line && lines[i].begin < before_.lines[from.line].begin;
            if (picture || kept) continue;
            if (IsPicture(lines[i]) && (i < to.line || to.at > 0)) TakeCaptions(wanted.view, i);
            if (i == from.line) lines[i].text.erase(from.at);
            else if (i == to.line) lines[i].text.erase(0, to.at);
            else lines[i].text.clear();
        }
        if (together) {
            lines[from.line].text += lines[to.line].text;
            lines[to.line].text.clear();
        }
        wanted.view.caret = from;
        return wanted;
    }
    // Checks it with the rest of the last paragraph behind what is left of the first, or as one of its own; `with`: behind that.
    std::string CheckWithout(bool codeStays, const std::string& with = {}) {
        std::string problem;
        for (const bool together : {true, false}) {
            Wanted wanted = WithoutSelected(codeStays, together);
            wanted.view.lines[before_.from.line].text.insert(before_.from.at, with);
            wanted.view.caret.at += with.size();
            wanted.caret = with.empty();
            problem = Check(wanted);
            if (problem.empty()) break;
        }
        return problem;
    }

    std::string EraseSelected() {
        const auto first = before_.lines.begin() + static_cast<std::ptrdiff_t>(before_.from.line);
        const auto last = before_.lines.begin() + static_cast<std::ptrdiff_t>(before_.to.line);
        // Which stays; a reference without its note is text.
        const auto stays = [](const PageLine& of) { return Placeless(of) || of.kind == "10.0"; };
        if (std::any_of(first, last + 1, stays)) {
            rig_.Press(Key::Backspace);
            return rgui::test::CheckPlaces(rig_);
        }
        Wanted wanted = WithoutSelected();
        PageLine& line = wanted.view.lines[before_.from.line];
        const auto emptied = [&](const PageLine& of) {
            const PageLine& was = before_.lines[static_cast<size_t>(&of - wanted.view.lines.data())];
            return !Word(of).empty() && Compact(of.text).empty() && !Compact(was.text).empty();
        };
        if (AnyLine(wanted.view, emptied)) {   // a caption without words is none
            rig_.Press(Key::Backspace);
            return rgui::test::CheckPlaces(rig_);
        }
        const bool reference = IsCell(before_.lines[before_.from.line]) && Has(line.text, '@');
        switch (random_(3)) {
        case 0:
            log_ += " Backspace over it";
            rig_.Press(Key::Backspace);
            if (rig_.Markdown() == markdown_) return {};   // it cannot be written without
            return CheckWithout(false).empty() ? std::string() : CheckWithout(true);
        case 1:
            log_ += " 'Q' over it";
            rig_.Type("Q");
            if (rig_.Markdown() == markdown_) return {};
            if (CheckWithout(false, "Q").empty()) return {};
            line.text.insert(before_.from.at, "Q");
            wanted.view.caret.at++;
            wanted.caret = false;
            if (reference && !Check(wanted).empty()) line.text.erase(before_.from.at, 1);
            if (!Word(before_.lines[before_.from.line]).empty() && before_.from.line > 0 && !Check(wanted).empty()) {
                // With all of the words it goes above.
                line.text.erase(0, 1);
                wanted.view.lines.insert(wanted.view.lines.begin() + static_cast<std::ptrdiff_t>(before_.from.line) - 1, PageLine());
                wanted.view.lines[before_.from.line - 1].text = "Q";
            } else if (IsPicture(before_.lines[before_.from.line]) && !Check(wanted).empty()) {
                // The picture stays with what is left of its caption.
                line.text.erase(0, 1);
                wanted.view.lines.insert(wanted.view.lines.begin() + static_cast<std::ptrdiff_t>(before_.from.line), PageLine());
                wanted.view.lines[before_.from.line].text = "Q";
            }
            return Check(wanted).empty() ? std::string() : CheckWithout(true, "Q");
        default: break;
        }
        log_ += " Cut";
        rig_.clipboard.clear();
        rig_.Press(Key::X, kCtrl);
        if (rig_.Markdown() == markdown_) return {};
        const std::string problem = CheckWithout(false).empty() ? std::string() : CheckWithout(true);
        if (!problem.empty() || rig_.clipboard.empty()) return problem;
        // What was cut from one paragraph comes back as it was, but where nothing of it is left.
        const std::string& whole = before_.lines[before_.from.line].text;
        if (Compact(whole).size() == Compact(whole.substr(before_.from.at, before_.to.at - before_.from.at)).size()) return {};
        if (!rig_.page.Caret().Valid() || before_.from.line != before_.to.line) return {};
        log_ += " Paste";
        const std::string cut = rig_.Markdown();
        if (obsidian_ && markdown_.find("[[") != kNone) return {};   // a name takes no brackets
        rig_.Paste(std::string(rig_.clipboard));
        if (rig_.Markdown() == cut && rig_.clipboard.find("]:") != kNone) return {};   // which would define what a name leads to
        wanted.view = before_;
        wanted.view.selected = false;
        wanted.view.caret = before_.to;
        return Check(wanted);
    }

    // Text from elsewhere: all else stays as it is.
    std::string Paste() {
        static const char* const kTexts[] = {"w1 w2", "**w** x", "one\ntwo", "- i\n- j", "`c`", "[l](u)", "a\n\nb",
                                             "| p | q |\n|---|---|\n| r | s |"};
        const std::string text = random_(kTexts);
        log_ += " Paste of '" + text + "'";
        rig_.Paste(text);
        if (rig_.Markdown() == markdown_ && (Refused(text) || text.compare(0, 2, "[@") == 0)) return {};
        if (before_.caret.Valid()) {
            // A cell shows it otherwise, a heading without words its name; what is set in below an item is in that.
            const bool cell = IsCell(Line()) && Has(Line().text, '@'), words = Line().kind[0] != '1' || !Line().text.empty();
            const size_t end = std::min(markdown_.find('\n', caret_), markdown_.size());
            const bool item = text[0] == '-' && markdown_.compare(end, 3, "\n\n ") == 0;
            if (cell || !words || item) return rgui::test::CheckPlaces(rig_);
        }
        Wanted wanted;
        wanted.view = before_;
        const PageView after = rgui::test::ViewOf(rig_);
        const bool names = obsidian_ && before_.caret.at > 0 && Line().text[before_.caret.at - 1] == '^';   // a block
        if (before_.named == after.named && before_.caret.Valid() && !names) {
            // All there was is before the text and behind it; behind a figure or a note that may be further on.
            const std::string had = Compact(Joined(before_, {})), now = Compact(Joined(after, {}));
            const size_t head = Compact(Joined(before_, {}, before_.caret)).size();
            const size_t front = static_cast<size_t>(std::mismatch(had.begin(), had.end(), now.begin(), now.end()).first - had.begin());
            const size_t back = static_cast<size_t>(std::mismatch(had.rbegin(), had.rend(), now.rbegin(), now.rend()).first - had.rbegin());
            const bool apart = AtBlock() || Line().kind == "10.0" || text[0] == '|';   // a table takes a caption below it
            if (front + back < had.size() && !(apart && Contains(after, before_))) return "a paste changed other text";
            const bool bracket = (before_.caret.at > 0 && Line().text[before_.caret.at - 1] == '[') ||
                                 (head > 0 && Joined(before_, {}, before_.caret).back() == '[');
            const bool elsewhere = front < head || back < had.size() - head;
            if (elsewhere && !apart && !bracket && !Line().code) return "a paste is elsewhere";
        }
        wanted.view = after;
        wanted.now = true;
        return Check(wanted);
    }

    static bool Contains(const PageView& view, const PageView& all) {
        std::vector<std::string> texts = Texts(view, {});
        for (const std::string& text : Texts(all, {})) {
            const auto found = std::find(texts.begin(), texts.end(), text);
            if (found == texts.end()) return false;
            texts.erase(found);
        }
        return true;
    }

    std::string SetStyle() {
        const size_t which = random_(6);
        log_ += " Style" + std::to_string(which);
        if (which == 5) {
            if (!before_.selected) return {};
            rig_.page.SetLink("https://l.m");
        } else {
            rig_.page.Toggle(static_cast<PageEditor::Style>(which));
        }
        rig_.Build();
        Wanted wanted;
        wanted.view = before_;
        if (before_.selected) wanted.caret = false;
        // The engine reads no note there.
        if (which == 5 && Has(rig_.Markdown(), "](https://l.m)[^")) return rgui::test::CheckPlaces(rig_);
        if (which == 5) {
            const Wanted selected = WithoutSelected();
            wanted.from = selected.from;
            wanted.to = selected.to;
        }
        return Check(wanted);
    }

    std::string SetBlock() {
        // A heading does not show its pictures.
        const bool pictures = before_.caret.Valid() && IsHeading(Line()) && HasPicture(Source(Line()));
        if (before_.caret.Valid() && (Placeless(Line()) || Line().kind[0] == '6' || pictures)) return {};
        using Block = PageEditor::Block;
        static constexpr Block kBlocks[] = {Block::Body, Block::Heading1, Block::Heading2, Block::Quote,
                                            Block::Code, Block::Bullets, Block::Numbers, Block::Tasks};
        Wanted wanted;
        wanted.view = before_;
        wanted.joined = wanted.loose = true;
        const size_t which = random_(std::size(kBlocks) + 2);
        if (which >= std::size(kBlocks)) {
            const bool back = random_(2) != 0;
            log_ += back ? " Shift+Tab" : " Tab";
            rig_.Press(Key::Tab, back ? kShift : 0);
            // HTML in an item is something else.
            if (before_.selected && Has(markdown_, "<div")) return rgui::test::CheckPlaces(rig_);
            wanted.caret = false;
            return Check(wanted);
        }
        log_ += " Block" + std::to_string(static_cast<int>(kBlocks[which]));
        rig_.page.Set(kBlocks[which]);
        rig_.Build();
        if (Titled()) return rgui::test::CheckPlaces(rig_);
        wanted.names = true;
        wanted.caret = !before_.selected;
        if (before_.caret.Valid() && Line().code) {
            // What stands behind the marks before code goes with them.
            wanted.all = true;
            wanted.from = markdown_.rfind("```", Line().begin);
            wanted.to = Line().end;
        }
        if (kBlocks[which] == Block::Code && rig_.Markdown() != markdown_) {
            // Text as it is written, links without their targets.
            const size_t first = before_.selected ? before_.from.line : before_.caret.line;
            const size_t last = before_.selected ? before_.to.line : first;
            for (size_t i = first; i < before_.lines.size() && i <= last; i++) {
                PageLine& line = wanted.view.lines[i];
                if (!line.placed || line.code) continue;
                wanted.all = true;
                wanted.from = i == first ? LineOf(line.begin) : wanted.from;
                wanted.to = line.end;
                line.text = Unmarked(std::move(line.text));
            }
            wanted.caret = false;
        }
        return Check(wanted);
    }

    Random random_;
    const bool obsidian_;
    const bool each_;      // each step is undone and done again, which ends what goes on from key to key
    const bool trace_;
    rgui::doc::FontLibrary* const emoji_;
    const std::string start_;
    const bool numbered_;
    PageRig rig_;
    Random stepped_{0};    // as the step began
    PageView before_;
    std::string markdown_;
    size_t caret_ = 0, anchor_ = 0;
    std::string log_;
};

unsigned Setting(const char* name, unsigned otherwise) {
    const char* const value = std::getenv(name);
    return value ? static_cast<unsigned>(std::strtoul(value, nullptr, 10)) : otherwise;
}

} // namespace

RGUI_TEST("app.pageedit.random") {
    const bool one = std::getenv("RGUI_PAGEEDIT_SEED") != nullptr;
    const unsigned from = one ? Setting("RGUI_PAGEEDIT_SEED", 0) : Setting("RGUI_PAGEEDIT_FROM", 0);
    const unsigned seeds = one ? 1 : Setting("RGUI_PAGEEDIT_SEEDS", 300);
    const unsigned most = Setting("RGUI_PAGEEDIT_FAILURES", 10);
    const char* const emoji = std::getenv("RGUI_COLOR_EMOJI");
    const rgui::test::UseEmojiFont font(rgui::test::UseEmojiFont::Kind::Layers);
    rgui::text::FontIndex index;
    rgui::doc::FontLibrary fonts(index);
    fonts.SetEmoji(true);
    unsigned failures = 0;
    for (unsigned seed = from; seed < from + seeds && failures < most; seed++) {
        Walk walk(seed, one, (emoji ? *emoji == '1' : seed % 6 == 5) ? &fonts : nullptr);
        const std::string problem = walk.Run(25);
        if (problem.empty()) continue;
        failures++;
        std::printf("app.pageedit.random seed %u: %s%s\n", seed, problem.c_str(), walk.Report().c_str());
        if (one) std::printf("with the least document%s", walk.Least(problem).c_str());
    }
    CHECK_EQ(failures, 0u);
}
