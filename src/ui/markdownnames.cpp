// SPDX-License-Identifier: Apache-2.0
#include "ui/markdownnames.h"

#include "core/label.h"
#include "ui/markdownedit.h"

#include <algorithm>
#include <iterator>
#include <unordered_set>

namespace rgui::ui::markdown {
namespace {

namespace engine = TinyPdf::Internal;
using engine::Label;

constexpr size_t kNpos = std::string_view::npos;

bool Blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }

std::string_view Trimmed(std::string_view s) {
    while (!s.empty() && Blank(s.front())) s.remove_prefix(1);
    while (!s.empty() && Blank(s.back())) s.remove_suffix(1);
    return s;
}

// The next label in `text` from `at` on, or one without a kind.
Label NextLabel(std::string_view text, size_t at) {
    for (at = text.find('{', at); at != kNpos; at = text.find('{', at + 1)) {
        const Label label = engine::LabelAt(text, at);
        if (label.kind != Label::None) return label;
    }
    return {};
}

// Whether "#fig:" or the like stands anywhere: a document without one gives no name, whatever braces its formulas have.
bool MayName(std::string_view text) {
    for (size_t at = text.find('#'); at != kNpos; at = text.find('#', at + 1)) {
        if (engine::KindAt(text, at + 1) != Label::None) return true;
    }
    return false;
}

// Whether `line` under a text makes a heading of it.
bool Underlines(std::string_view line) {
    line = Trimmed(line);
    return !line.empty() && (line[0] == '=' || line[0] == '-') && line.find_first_not_of(line[0]) == kNpos;
}

// The words `label` in `line`, over the line `next`, names; false where it is no name.
bool CaptionOf(std::string_view line, std::string_view next, const Label& label, std::string_view& caption) {
    std::string_view before = Trimmed(line.substr(0, label.begin));
    if (label.kind == Label::Equation) {
        caption = {};
        return before.size() >= 2 && before.substr(before.size() - 2) == "$$";
    }
    const char* const ends = label.kind == Label::Section ? " \t\r#" : " \t\r";
    if (line.find_first_not_of(ends, label.end) != kNpos) return false;
    before.remove_prefix(std::min(ParseLinePrefix(before).markerEnd, before.size()));
    before = Trimmed(before);
    if (label.kind == Label::Figure) {
        // "![caption](file)", also in a link.
        const size_t open = before.find("!["), close = before.rfind("](");
        if (open == kNpos || close == kNpos || close < open + 2) return false;
        caption = before.substr(open + 2, close - open - 2);
        if (open > 0) caption = caption.substr(0, caption.find("]("));
        return true;
    }
    if (label.kind == Label::Section) {
        const size_t marks = std::min(before.find_first_not_of('#'), before.size());
        caption = Trimmed(before.substr(marks));
        return !caption.empty() && (marks > 0 || Underlines(next));
    }
    // "Table: caption" or ": caption"; a caption's second line has its words alone.
    const size_t colon = before.find(':');
    const std::string_view word = before.substr(0, colon);
    caption = colon != kNpos && (word.empty() || word == "Table" || word == "table" || word == "Listing") ? Trimmed(before.substr(colon + 1)) : before;
    return true;
}

constexpr std::string_view kSmallWords[] = {"a", "an", "the", "of", "in", "on", "at", "to", "for", "and", "or", "with", "by", "from", "as", "is", "are"};

} // namespace

std::vector<DocumentName> DocumentNames(std::string_view text) {
    std::vector<DocumentName> names;
    if (!MayName(text)) return names;
    std::unordered_set<std::string_view> given;
    size_t total = 0;
    FenceTracker fence;
    const auto lineAt = [&](size_t start) { return start < text.size() ? text.substr(start, text.find('\n', start) - start) : std::string_view(); };
    size_t start = FrontMatterEnd(text);
    std::string_view line = lineAt(start), next;
    for (; start < text.size(); line = next) {
        start += line.size() + 1;
        next = lineAt(start);
        const std::string_view head = line.substr(0, kLinePrefixBytes);
        size_t content = ParseLinePrefix(head).markerEnd;
        while (content < head.size() && Blank(head[content])) content++;
        const FenceTracker::Line kind = fence.Read(line.substr(content));
        if (kind == FenceTracker::Line::Inside || kind == FenceTracker::Line::Closes) continue;
        std::vector<engine::Span> code;   // the line's, once a label asks, and the first not passed yet
        size_t span = 0;
        bool known = false;
        for (Label label = NextLabel(line, 0); label.kind != Label::None; label = NextLabel(line, label.end)) {
            std::string_view caption;
            if (kind == FenceTracker::Line::Opens) {
                if (label.kind != Label::Listing) continue;
                caption = label.Value("caption");
            } else {
                if (!CaptionOf(line, next, label, caption)) continue;
                if (!known) code = engine::CodeSpans(line);
                known = true;
                while (span < code.size() && code[span].end <= label.begin) span++;
                if (span < code.size() && code[span].begin <= label.begin) continue;
            }
            if (!given.insert(label.name).second) continue;
            caption = caption.substr(0, CutAt(caption, kMaxCaptionBytes));
            total += label.name.size() + caption.size();
            if (names.size() >= kMaxNames || total > kMaxNamesTotal) caption = {};
            names.push_back({std::string(label.name), std::string(caption)});
        }
    }
    return names;
}

std::vector<std::string> ProposeNames(std::string_view kind, std::string_view caption, std::string_view otherwise,
                                      const std::vector<DocumentName>& taken) {
    // The words, in lower case, what joins two as a space.
    std::vector<std::string> words;
    for (size_t at = 0; at < caption.size();) {
        const size_t end = engine::NameEnd(caption, at, true);
        std::string word;
        for (const char c : caption.substr(at, end - at)) {
            const bool letter = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || static_cast<unsigned char>(c) >= 0x80;
            if (letter || (c >= 'A' && c <= 'Z')) {
                word += letter ? c : static_cast<char>(c + ('a' - 'A'));
                continue;
            }
            if (!word.empty()) words.push_back(std::move(word));
            word.clear();
        }
        if (!word.empty()) words.push_back(std::move(word));
        at = std::max(end, at + 1);
    }
    std::vector<std::string> telling;
    std::copy_if(words.begin(), words.end(), std::back_inserter(telling), [](const std::string& word) {
        return std::find(std::begin(kSmallWords), std::end(kSmallWords), word) == std::end(kSmallWords);
    });
    if (telling.empty()) telling.swap(words);
    if (telling.empty()) telling.emplace_back(otherwise);
    std::string all;
    for (size_t k = 0; k < telling.size() && k < 4 && all.size() + telling[k].size() < kMaxProposedBytes; k++) all += (k > 0 ? "-" : "") + telling[k];

    std::unordered_set<std::string_view> given;
    given.reserve(taken.size());
    for (const DocumentName& other : taken) given.insert(other.name);
    std::vector<std::string> names;
    for (const std::string* slug : {&all, &telling.back(), &telling.front()}) {
        if (slug->empty()) continue;
        const std::string name = std::string(kind) + ":" + slug->substr(0, CutAt(*slug, kMaxProposedBytes));
        std::string free = name;
        for (int n = 2; given.count(free) != 0; n++) free = name + "-" + std::to_string(n);
        if (std::find(names.begin(), names.end(), free) == names.end()) names.push_back(std::move(free));
    }
    return names;
}

std::string ReferenceBetween(std::string_view reference, std::string_view before, std::string_view after) {
    constexpr size_t kBeside = 64;
    if (reference.empty() || reference[0] != '@') return std::string(reference);
    std::string text(before.substr(before.size() - std::min(before.size(), kBeside)));
    const size_t at = text.size();
    text += reference;
    const size_t end = text.size();
    text += after.substr(0, kBeside);
    const bool apart = !engine::WordBefore(text, at, true) && (at == 0 || text[at - 1] != '\\') && engine::NameEnd(text, at + 1, true) == end;
    return apart ? std::string(reference) : "[" + std::string(reference) + "]";
}

std::string ReferenceNameAt(std::string_view line, size_t at) {
    const size_t sign = at > 0 ? line.rfind('@', at - 1) : kNpos;
    bool capital = false;
    if (sign == kNpos || !engine::ReferenceAt(line, sign, true, &capital)) return {};
    const size_t end = engine::NameEnd(line, sign + 1, true);
    if (end < at) return {};
    std::string name(line.substr(sign + 1, end - sign - 1));
    if (capital) name[0] = static_cast<char>(name[0] | 0x20);
    return name;
}

} // namespace rgui::ui::markdown
