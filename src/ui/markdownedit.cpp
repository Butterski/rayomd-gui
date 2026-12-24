// SPDX-License-Identifier: Apache-2.0
#include "ui/markdownedit.h"

#include "core/label.h"

#include <algorithm>

namespace rgui::ui::markdown {

namespace {

namespace engine = TinyPdf::Internal;

bool IsBlank(char c) { return c == ' ' || c == '\t'; }

size_t SkipBlanks(std::string_view s, size_t i) {
    while (i < s.size() && IsBlank(s[i])) i++;
    return i;
}

char Lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

// A thematic break such as `- - -` or `* * *`: the bullet and two more of it, blanks between.
bool IsRule(std::string_view line, size_t from, char bullet) {
    int marks = 0;
    for (size_t i = from; i < line.size(); i++) {
        if (line[i] == bullet) marks++;
        else if (!IsBlank(line[i])) return false;
    }
    return marks >= 3;
}

// `s` without the blanks, and the CR of a line end, at its ends.
std::string_view Trimmed(std::string_view s) {
    while (!s.empty() && (IsBlank(s.front()) || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (IsBlank(s.back()) || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

// Whether a code span is open at the end of `before`: a run of backticks that no other one as long has closed.
bool InCodeSpan(std::string_view before) {
    size_t open = 0;
    for (size_t at = before.find('`'); at != std::string_view::npos; at = before.find('`', at)) {
        size_t run = 0;
        while (at < before.size() && before[at] == '`') {
            at++;
            run++;
        }
        if (open == 0) open = run;
        else if (open == run) open = 0;
    }
    return open != 0;
}

} // namespace

bool HasText(std::string_view text) {
    for (char c : text) {
        if (!IsBlank(c)) return true;
    }
    return false;
}

size_t CutAt(std::string_view text, size_t limit) {
    size_t keep = std::min(text.size(), limit);
    while (keep < text.size() && keep > 0 && (static_cast<unsigned char>(text[keep]) & 0xC0) == 0x80) keep--;
    return keep;
}

LinePrefix ParseLinePrefix(std::string_view line) {
    LinePrefix p;
    const size_t n = line.size();
    // `>` markers, each with the indentation before it and one blank after it.
    size_t at = 0;
    for (;;) {
        const size_t q = SkipBlanks(line, at);
        if (q >= n || line[q] != '>') break;
        at = q + 1;
        if (at < n && IsBlank(line[at])) at++;
        p.quote = true;
    }
    p.quoteEnd = at;
    p.markerEnd = at;
    const size_t m = SkipBlanks(line, at);
    if (m >= n) return p;
    size_t after = 0;   // the byte after the marker
    if (line[m] == '-' || line[m] == '*' || line[m] == '+') {
        after = m + 1;
        p.bullet = line[m];
    } else if (line[m] >= '0' && line[m] <= '9') {
        size_t d = m;
        uint64_t number = 0;
        while (d < n && d - m < 9 && line[d] >= '0' && line[d] <= '9') number = number * 10 + static_cast<uint64_t>(line[d++] - '0');
        if (d >= n || (line[d] != '.' && line[d] != ')')) return p;
        p.ordered = true;
        p.number = number;
        p.bullet = line[d];
        after = d + 1;
    } else {
        return p;
    }
    // The marker needs a blank after it: a lone `-` may underline a heading.
    if (after >= n || !IsBlank(line[after])) {
        p.ordered = false;
        p.bullet = 0;
        p.number = 0;
        return p;
    }
    if (!p.ordered && IsRule(line, m, p.bullet)) {
        p.bullet = 0;
        return p;
    }
    p.list = true;
    p.indent = m - at;
    size_t end = SkipBlanks(line, after);
    if (end + 3 <= n && line[end] == '[' && (line[end + 1] == ' ' || line[end + 1] == 'x' || line[end + 1] == 'X') &&
        line[end + 2] == ']' && (end + 3 == n || IsBlank(line[end + 3]))) {
        p.task = true;
        end = SkipBlanks(line, end + 3);
    }
    p.markerEnd = end;
    return p;
}

bool ContinueOnEnter(std::string_view line, bool whole, size_t caret, TextEdit& edit) {
    const LinePrefix p = ParseLinePrefix(line);
    if (!p.list && !p.quote) return false;
    if (caret < p.markerEnd) return false;
    edit = TextEdit();
    if (whole && !HasText(line.substr(p.markerEnd))) {
        // An empty item ends the list (a quote's own marker stays) or the quote.
        edit.pos = p.list ? p.quoteEnd : 0;
        edit.len = line.size() - edit.pos;
        edit.caret = 0;
        return true;
    }
    std::string next = "\n";
    next.append(line.data(), p.quoteEnd);
    if (p.list) {
        next.append(line.data() + p.quoteEnd, p.indent);
        if (p.ordered) next += std::to_string(p.number + 1);
        next += p.bullet;
        next += ' ';
        if (p.task) next += "[ ] ";
    }
    edit.pos = caret;
    // The blanks after the caret would follow the new marker: they go.
    size_t blanks = caret;
    while (blanks < line.size() && IsBlank(line[blanks])) blanks++;
    edit.len = blanks > caret ? blanks - caret : 0;
    edit.caret = next.size();
    edit.text = std::move(next);
    return true;
}

bool IndentListItem(std::string_view line, size_t caret, bool outdent, TextEdit& edit) {
    const LinePrefix p = ParseLinePrefix(line);
    if (!p.list) return false;
    edit = TextEdit();
    edit.pos = p.quoteEnd;
    const std::string_view indent = line.substr(p.quoteEnd, p.indent);
    const size_t into = caret > p.quoteEnd ? caret - p.quoteEnd : 0;
    if (!outdent) {
        edit.text = indent.find('\t') != std::string_view::npos ? "\t" : "    ";
        edit.caret = into + edit.text.size();
        return true;
    }
    if (indent.empty()) return false;
    size_t removed = 1;
    if (indent[0] == ' ') {
        removed = 0;
        while (removed < indent.size() && removed < 4 && indent[removed] == ' ') removed++;
    }
    edit.len = removed;
    edit.caret = into > removed ? into - removed : 0;
    return true;
}

// ---- Completion ----

Completion CompletionTrigger(std::string_view beforeCaret, bool wikiLinks, size_t typed) {
    const size_t n = beforeCaret.size();
    if (n >= 3 && beforeCaret.substr(n - 3) == "```") {
        const std::string_view head = beforeCaret.substr(0, n - 3);
        const LinePrefix p = ParseLinePrefix(head);
        if (!HasText(head.substr(std::min(p.markerEnd, head.size())))) return Completion::Fence;
    }
    if (n >= 2 && beforeCaret.substr(n - 2) == "[!") {
        const std::string_view head = beforeCaret.substr(0, n - 2);
        const LinePrefix p = ParseLinePrefix(head);
        if (p.quote && !p.list && !HasText(head.substr(p.quoteEnd))) return Completion::Alert;
    }
    if (wikiLinks && n >= 2 && beforeCaret.substr(n - 2) == "[[" && (n == 2 || beforeCaret[n - 3] != '[')) {
        return Completion::WikiLink;
    }
    const size_t sign = beforeCaret.rfind('@');
    if (sign != std::string_view::npos && sign + 1 < n && n - sign - 1 <= typed && FilterValid(Completion::Reference, beforeCaret.substr(sign + 1)) &&
        !engine::WordBefore(beforeCaret, sign, true) && (sign == 0 || beforeCaret[sign - 1] != '\\') && !InCodeSpan(beforeCaret.substr(0, sign))) {
        return Completion::Reference;
    }
    return Completion::None;
}

std::string_view TriggerText(Completion kind) {
    switch (kind) {
    case Completion::Fence: return "```";
    case Completion::Alert: return "[!";
    case Completion::WikiLink: return "[[";
    case Completion::Reference: return "@";
    case Completion::None: break;
    }
    return {};
}

bool FilterValid(Completion kind, std::string_view filter) {
    if (filter.size() > kMaxFilterBytes) return false;
    std::string_view refused;
    switch (kind) {
    case Completion::Fence: refused = std::string_view(" \t`~\n", 5); break;
    case Completion::Alert: refused = std::string_view(" \t[]\n", 5); break;
    case Completion::WikiLink: refused = std::string_view("[]|\n", 4); break;
    case Completion::Reference: refused = std::string_view(" \t`[](){};,\"\n", 13); break;
    case Completion::None: return false;
    }
    return filter.find_first_of(refused) == std::string_view::npos;
}

int MatchRank(std::string_view item, std::string_view filter) {
    if (filter.empty()) return 0;
    if (filter.size() > item.size()) return -1;
    for (size_t i = 0; i + filter.size() <= item.size(); i++) {
        size_t k = 0;
        while (k < filter.size() && Lower(item[i + k]) == Lower(filter[k])) k++;
        if (k == filter.size()) return i > 0 ? 2 : (item.size() == filter.size() ? 0 : 1);
    }
    return -1;
}

const std::vector<std::string>& FenceNames() {
    static const std::vector<std::string> names = {
        "bash", "sh", "shell", "zsh", "console", "powershell", "ps1", "pwsh", "bat", "cmd",
        "javascript", "js", "jsx", "typescript", "ts", "tsx", "python", "py", "pycon", "c",
        "cpp", "c++", "csharp", "cs", "java", "kotlin", "kt", "go", "rust", "rs",
        "swift", "php", "ruby", "rb", "sql", "html", "xml", "svg", "css", "scss",
        "json", "jsonc", "yaml", "yml", "toml", "ini", "dockerfile", "diff", "mermaid", "math",
    };
    return names;
}

const std::vector<std::string>& AlertTypes() {
    static const std::vector<std::string> types = {"NOTE", "TIP", "IMPORTANT", "WARNING", "CAUTION"};
    return types;
}

FenceTracker::Line FenceTracker::Read(std::string_view line) {
    const Line plain = Open() ? Line::Inside : Line::Text;
    if (line.empty() || (line[0] != '`' && line[0] != '~') || (Open() && line[0] != mark_)) return plain;
    size_t run = 0;
    while (run < line.size() && line[run] == line[0]) run++;
    if (run < 3) return plain;
    const std::string_view rest = line.substr(run);
    if (Open()) {
        if (run < length_ || !Trimmed(rest).empty()) return plain;
        length_ = 0;
        return Line::Closes;
    }
    // A backtick fence's info string has no backtick.
    if (line[0] == '`' && rest.find('`') != std::string_view::npos) return plain;
    mark_ = line[0];
    length_ = run;
    return Line::Opens;
}

bool InsideFence(std::string_view before) {
    FenceTracker fence;
    for (size_t s = 0; s < before.size();) {
        size_t e = before.find('\n', s);
        if (e == std::string_view::npos) e = before.size();
        const std::string_view line = before.substr(s, std::min(e - s, kLinePrefixBytes));
        s = e + 1;
        fence.Read(line.substr(SkipBlanks(line, ParseLinePrefix(line).markerEnd)));
    }
    return fence.Open();
}

// ---- Blocks ----

TextEdit PlaceBlock(std::string_view block, size_t caretInBlock, bool caretAfter, const BlockSite& site) {
    TextEdit edit;
    if (site.textBefore) edit.text = "\n\n";
    else if (site.textAbove) edit.text = "\n";
    const size_t start = edit.text.size();
    edit.text.append(block.data(), block.size());
    if (caretAfter) {
        edit.text += "\n\n";
        edit.caret = edit.text.size();
        return edit;
    }
    if (site.textAfter) edit.text += "\n\n";
    else if (site.atEnd || site.textBelow) edit.text += "\n";
    edit.caret = start + std::min(caretInBlock, block.size());
    return edit;
}

// ---- Headings ----

size_t FrontMatterEnd(std::string_view text) {
    size_t end = std::min(text.find('\n'), text.size());
    if (Trimmed(text.substr(0, end)) != "---") return 0;
    while (end < text.size()) {
        const size_t start = end + 1;
        end = std::min(text.find('\n', start), text.size());
        const std::string_view line = Trimmed(text.substr(start, end - start));
        if (line == "---" || line == "...") return end;
    }
    return 0;
}

std::vector<std::string> DocumentHeadings(std::string_view text) {
    std::vector<std::string> headings;
    size_t total = 0;
    FenceTracker fence;
    for (size_t s = FrontMatterEnd(text); s < text.size() && headings.size() < kMaxHeadings;) {
        const size_t e = std::min(text.find('\n', s), text.size());
        size_t i = s;
        while (i < e && i - s < 3 && text[i] == ' ') i++;
        s = e + 1;
        if (fence.Read(text.substr(i, e - i)) != FenceTracker::Line::Text || i >= e || text[i] != '#') continue;
        size_t k = i;
        while (k < e && text[k] == '#') k++;
        if (k - i > 6 || (k < e && !IsBlank(text[k]) && text[k] != '\r')) continue;
        std::string_view title = Trimmed(text.substr(k, e - k));
        // A closing sequence of `#` after a blank (or alone) is not part of the text.
        size_t end = title.size();
        while (end > 0 && title[end - 1] == '#') end--;
        if (end == 0 || IsBlank(title[end - 1])) title = Trimmed(title.substr(0, end));
        if (title.empty()) continue;
        const size_t keep = CutAt(title, kMaxHeadingBytes);
        if (total + keep > kMaxHeadingTotal) break;
        headings.emplace_back(title.substr(0, keep));
        total += keep;
    }
    return headings;
}

} // namespace rgui::ui::markdown
