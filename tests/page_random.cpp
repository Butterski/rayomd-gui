// SPDX-License-Identifier: Apache-2.0
#include "page_random.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace rgui::test {
namespace {

class Writer {
public:
    Writer(Random& random, bool obsidian) : random_(random), obsidian_(obsidian) {
        for (const char* kind : {"fig:", "tbl:", "eq:", "lst:", "sec:"}) {
            for (int i = 0; i < 2; i++) names_.push_back(kind + Token());
        }
    }

    std::string Document() {
        std::string out;
        if (random_(8) == 0) out = "---\ntitle: " + Token() + "\nfigPrefix: [Abb., Abbn.]\nfigureTitle: Bild\n---\n\n";
        for (size_t blocks = 2 + random_(5); blocks > 0; blocks--) out += Block(0) + (random_(8) ? "\n\n" : "\n\n\n");
        out += notes_;
        if (random_(3) == 0) out.resize(out.find_last_not_of('\n') + 1);
        return out;
    }

private:
    enum Kind { Figure, Table, Equation, Listing, Section };
    std::string Name(Kind kind) { return names_[static_cast<size_t>(kind) * 2 + random_(2)]; }

    // A word that nothing shows: "q", four letters, "q".
    std::string Token() {
        std::string token = "q";
        for (int i = 0; i < 4; i++) token += static_cast<char>('a' + random_(26));
        return token + "q";
    }

    std::string Word() {
        static const char* const kWords[] = {"alpha", "be", "cat", "Dog", "e", "f1", "Gh", "is", "7", "no",
                                             "\xC5\xBC\xC3\xB3\xC5\x82w", "\xE4\xB8\xAD\xE6\x96\x87",
                                             "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D", "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7",
                                             "\xF0\x9F\x98\x80", "e.g.", "x-y", "don't",
                                             "(par)", "a_b", "1.", "2)", "-", "+", "a:b", "50%", "\"q\"", "me@x.y"};
        return random_(kWords);
    }

    std::string Reference() {
        static constexpr Kind kKinds[] = {Figure, Figure, Table, Equation, Listing, Section};
        const std::string name = Name(kKinds[random_(std::size(kKinds))]);
        std::string capital = name;
        capital[0] = static_cast<char>(capital[0] - 'a' + 'A');
        switch (random_(20)) {
        case 0: case 1: case 2: case 3: return "@" + name;
        case 4: return "@" + capital;
        case 5: case 6: return "[@" + name + "]";
        case 7: return "[@" + name + "; @" + Name(kKinds[random_(std::size(kKinds))]) + "]";
        case 8: return "[-@" + name + "]";
        case 9: return "-@" + name;
        case 10: return "[see @" + name + ", p. 3]";
        case 11: return "*@" + name + "*";
        case 12: return "**[@" + name + "]**";
        case 13: return "(@" + name + ")";
        case 14: return "[w @" + name + "](" + Address() + ")";
        case 15: return "\\@" + name;
        case 16: return "@fig:none";
        case 17: return "@" + name + "'s";
        case 18: return "@" + name + (random_(2) ? "." : ",");
        default: return "[a [@" + name + "] b]";
        }
    }

    // `flat`: in a line that has to stay one, a heading's or a cell's.
    std::string Piece(bool flat) {
        switch (random_(flat ? 14 : 30)) {
        case 0: case 1: case 2: case 3: return Word();
        case 4: case 5: case 6: case 7: return Reference();
        case 8: return "*" + Word() + "*";
        case 9: return "**" + Word() + " " + Word() + "**";
        case 10: return random_(3) ? "`co`" : "`@fig:x`";
        case 11: return "\\*";
        case 12: return "$x$";
        case 13: return "&amp;";
        case 14: return "~~" + Word() + "~~";
        case 15: return "<u>" + Word() + "</u>";
        case 16: return "[" + Word() + "](" + Address() + ")";
        case 17: return "<!-- " + Token() + " -->";
        case 18: return "<span title=\"" + Token() + "\">" + Word() + "</span>";
        case 19: return Note();
        case 20: return "![pic " + Word() + "](g" + Token() + ".png)";
        case 21: return random_(2) ? "![](gray.jpg \"" + Token() + "\")" : "![](g" + Token() + ".png)";
        case 22: return "***" + Word() + "***";
        case 23: return !obsidian_ ? std::string("[w]") : random_(2) ? std::string("[[note]]") : "[[" + Token() + "|" + Word() + "]]";
        case 24: return obsidian_ ? "==hi==" : "_" + Word() + "_";
        case 25: return "\\[" + Word();
        case 26: return Image();
        case 27: return Badge();
        case 28: return "<a href=\"" + Address() + "\">" + Word() + " " + Image() + "</a>";
        default: return "[" + Word() + " " + Image() + " " + Word() + "](" + Address() + ")";
        }
    }

    std::string Address() { return "https://e.com/" + Token(); }
    std::string Image() {
        const std::string alt = random_(2) ? "alt=\"" + PlainWord() + "\" " : "";
        return "<img " + alt + "src=\"" + File() + "\">";
    }
    // A picture that is a link.
    std::string Badge() {
        if (random_(2)) return "<a href=\"" + Address() + "\">" + Image() + "</a>";
        return "[![" + Word() + "](" + File() + ")](" + Address() + ")";
    }

    std::string Note() {
        if (count_ == 3) return Word();
        const std::string mark = "[^f" + std::to_string(++count_) + "]";
        notes_ += "\n" + mark + ": note " + Word() + " " + Reference() + "\n";
        return mark;
    }

    std::string Text(bool flat = false, bool breaks = true) {
        std::string out;
        for (size_t left = 1 + random_(6); left > 0; left--) {
            out += Piece(flat);
            if (left == 1) break;
            const size_t gap = random_(20);
            if (gap >= 16 && !flat && breaks) out += gap < 18 ? "\n" : "  \n";
            else if (gap != 13 && gap != 14) out += gap == 15 ? "  " : " ";
        }
        return out;
    }

    // Words of a caption; `closed`: with its brackets in pairs.
    std::string Words(bool closed) {
        std::string words;
        for (size_t left = 1 + random_(4); left > 0; left--) words += (random_(3) ? Word() : Piece(false)) + (left > 1 ? " " : "");
        if (!closed) return words;
        std::string out;
        size_t depth = 0;
        for (const char c : words) {
            if (c == ']' && depth == 0) continue;
            depth += c == '[' ? 1 : c == ']' ? size_t(-1) : 0;
            out += c;
        }
        return out + std::string(depth, ']');
    }
    std::string PlainWord() {
        std::string word = Word();
        word.erase(std::remove(word.begin(), word.end(), '"'), word.end());
        return word;
    }

    std::string Rows() {
        std::string out = "| " + Cell() + " | " + Cell() + " |\n|---|" + (random_(2) ? "---" : ":-:") + "|";
        for (size_t left = 1 + random_(2); left > 0; left--) out += "\n| " + Cell() + " | " + Cell() + " |";
        return out;
    }
    std::string Cell() {
        std::string out;
        for (size_t left = random_(3); left > 0; left--) out += Piece(true) + (left > 1 ? " " : "");
        return out + (random_(8) == 0 ? " \\| b" : "");
    }

    static std::string In(std::string_view block, std::string first, const std::string& others) {
        std::string out;
        for (size_t at = 0; at <= block.size();) {
            const size_t end = std::min(block.find('\n', at), block.size());
            if (end == at) first.resize(first.find_last_not_of(' ') + 1);
            out += first + std::string(block.substr(at, end - at)) + (end < block.size() ? "\n" : "");
            first = others;
            at = end + 1;
        }
        return out;
    }
    std::string List() {
        std::string out;
        const bool numbers = random_(3) == 0, tasks = !numbers && random_(3) == 0;
        for (size_t i = 0, items = 1 + random_(3); i < items; i++) {
            std::string block = random_(3) ? Text() : Block(1);
            // The engine places nothing of one on the marker's line.
            if (block[0] == '|' || block[0] == '`') block = Word() + "\n\n" + block;
            if (random_(4) == 0) block += "\n\n" + Block(1);
            const std::string marker = numbers ? std::to_string(i + 1) + ". " : tasks ? (random_(2) ? "- [ ] " : "- [x] ") : "- ";
            out += (i == 0 ? "" : random_(3) ? "\n" : "\n\n") + In(block, marker, std::string(numbers ? 3 : 2, ' '));
        }
        return out;
    }

    std::string File() { return random_(2) ? "gray.jpg" : "g" + Token() + ".png"; }

    std::string Heading() {
        std::string out = std::string(1 + random_(3), '#') + " " + Text(true);
        if (random_(3)) out += " {#" + Name(Section) + (random_(4) ? "}" : " .unnumbered}");
        return out + (random_(5) ? "" : " ##");
    }

    std::string TableCaption() { return (random_(2) ? ": " : "Table: ") + Words(false) + " {#" + Name(Table) + "}"; }

    std::string Block(int depth) {
        switch (random_(depth ? 18 : 25)) {
        case 3:
            return Heading();
        case 4:
            return "![" + Words(true) + "](" + File() + "){#" + Name(Figure) + (random_(3) ? "}" : random_(2) ? " width=50%}" : " .wide}");
        case 5: return "[![" + Word() + "](gray.jpg)](" + Address() + "){#" + Name(Figure) + "}";
        case 6: return TableCaption() + "\n\n" + Rows();
        case 7: return Rows() + "\n\n" + TableCaption();
        case 8: return "```{#" + Name(Listing) + " .c caption=\"Cap " + PlainWord() + " *it*\"}\nint x;\n\n\tret @fig:x;\n```";
        case 9: return "```python {#" + Name(Listing) + " caption=\"" + PlainWord() + "\"}\nx\n```";
        case 10: {
            const std::string words = "Listing: " + Words(false) + " {#" + Name(Listing) + "}", code = "```c\ny\n```";
            return random_(2) ? words + "\n\n" + code : code + "\n\n" + words;
        }
        case 11: return "$$ x^" + std::to_string(random_(9)) + " $$ {#" + Name(Equation) + "}";
        case 12:
            if (obsidian_) return "$$ x $$ {#" + Name(Equation) + "}";   // whose end Obsidian's rewriting does not see
            return "$$\nx\nz\n$$ {#" + Name(Equation) + "}";
        case 13: return Text(false, false) + " $$ y $$ {#" + Name(Equation) + "} " + Text(false, false);
        case 14: return "```{#" + Name(Listing) + "}\nz\n```" + (random_(2) ? "\n\n: " + Words(false) : "");
        case 15: return "```\nplain\n```";
        case 16: return Rows();
        case 17: return random_(2) ? Badge() : Image();
        case 18: return In(Block(1) + (random_(2) ? "\n\n" + Block(1) : ""), "> ", "> ");
        case 19: case 20: return List();
        case 21: return "<!-- " + Token() + " -->";
        case 22: return random_(2) ? "\\pagebreak" : "---";
        case 23:
            if (!obsidian_) return "<div align=\"center\">\n\n" + Text() + "\n\n</div>";
            return random_(2) ? "![[note]]" : "> [!NOTE] T " + Word() + "\n" + In(Text(), "> ", "> ");
        case 24: return Text(true) + "\n" + (random_(2) ? "====" : "----");
        default: return Text();
        }
    }

    Random& random_;
    const bool obsidian_;
    std::vector<std::string> names_;   // two of each Kind
    std::string notes_;
    int count_ = 0;
};

bool Starts(std::string_view text, std::string_view with) { return text.substr(0, with.size()) == with; }

// Whether what is written so is one thing on the page, not a character or the space between two lines.
bool IsThing(std::string_view source) {
    if (source.size() < 2) return false;
    for (const std::string_view sign : {"@", "$", "`$", "![", "[![", "[^", "<img"}) {
        if (Starts(source, sign)) return true;
    }
    if (Starts(source, "<a") && source.find("<img") != std::string_view::npos) return true;
    if (source.size() > 3 && (Starts(source, "\\(") || Starts(source, "\\["))) return true;
    return source[0] == '[' && source.find('@') != std::string_view::npos;
}

PageLine LineOf(const PageRig& rig, const std::string& markdown, uint32_t part, uint32_t index, PageView& view) {
    const doc::PageMap& map = *rig.page.Map();
    const doc::Layout& layout = map.Of();
    const doc::Chunk& chunk = *layout.parts[part]->chunk;
    const doc::Paragraph& p = chunk.paragraphs[index];
    const doc::ParagraphStyle& style = layout.flow->styles->paragraphs[p.style];
    PageLine line;
    line.kind = std::to_string(static_cast<int>(style.role)) + "." + std::to_string(style.level);
    line.kind += std::string(p.item ? " item" : "") + (p.task ? " task" : "");
    line.placed = map.ParagraphRange({part, index, p.textBegin}, line.begin, line.end);
    line.code = style.role == doc::Role::Code || style.role == doc::Role::MathSource;
    line.rule = style.role == doc::Role::Rule;
    TextPosition from, to;
    const bool selected = rig.page.Selection(from, to);
    const auto note = [&](uint32_t at) {
        const TextPosition here{part, index, at};
        const PagePlace place{view.lines.size(), line.text.size()};
        if (here == rig.page.Caret()) view.caret = place;
        if (selected && here == from) view.from = place;
        if (selected && here == to) view.to = place;
    };
    size_t last = std::string::npos;   // where the thing before is written
    uint32_t piece = p.pieceBegin;
    bool any = false;
    for (uint32_t at = p.textBegin; at < p.textEnd;) {
        while (piece < p.pieceEnd && chunk.pieces[piece].end <= at) piece++;
        const bool placed = piece < p.pieceEnd && chunk.pieces[piece].begin <= at;
        size_t begin = 0, end = 0;
        if (placed) map.SourceRange({part, index, at}, chunk.pieces[piece].copied ? at + 1 : chunk.pieces[piece].end, begin, end);
        if (placed && !chunk.pieces[piece].copied && IsThing(std::string_view(markdown).substr(begin, end - begin))) {
            any = true;
            if (begin != last) {
                note(at);
                line.text += kThing + markdown.substr(begin, end - begin) + kThingEnd;
                line.source.resize(line.text.size(), begin);
                last = begin;
            }
            at = chunk.pieces[piece].end;
            continue;
        }
        if (!placed && last != std::string::npos && markdown[last] == '!') {
            at++;   // the rest of a missing picture's words
            continue;
        }
        last = std::string::npos;
        note(at);
        if (chunk.text.compare(at, PageEditor::kGhost.size(), PageEditor::kGhost) == 0) {
            at += static_cast<uint32_t>(PageEditor::kGhost.size());
            continue;
        }
        any = any || placed;
        if (any) {
            if (!placed) line.text += kLoose;
            line.text += chunk.text[at] == '\n' ? ' ' : chunk.text[at];
            line.source.resize(line.text.size(), placed ? begin : line.source.empty() ? line.begin : line.source.back());
        } else {
            line.made += chunk.text[at];
        }
        at++;
    }
    note(p.textEnd);
    line.source.push_back(line.end);
    return line;
}

} // namespace

std::string RandomDocument(Random& random, bool obsidian) { return Writer(random, obsidian).Document(); }

PageView ViewOf(const PageRig& rig) {
    PageView view;
    const doc::Layout& layout = rig.page.Map()->Of();
    const std::string markdown = rig.Markdown();
    view.named = rig.page.Map()->References() != nullptr;
    for (uint32_t part = 0; part < layout.parts.size(); part++) {
        const doc::Chunk& chunk = *layout.parts[part]->chunk;
        for (uint32_t i = 0; i < chunk.paragraphs.size(); i++) {
            const doc::Paragraph& p = chunk.paragraphs[i];
            if (!p.sourced && p.textBegin == p.textEnd) continue;   // behind a last table
            view.lines.push_back(LineOf(rig, markdown, part, i, view));
        }
    }
    view.selected = view.from.Valid() && view.to.Valid();
    return view;
}

std::string CheckPlaces(const PageRig& rig) {
    const doc::PageMap& map = *rig.page.Map();
    const doc::Layout& layout = map.Of();
    const std::string markdown = rig.Markdown();
    std::vector<std::pair<size_t, size_t>> copied;
    for (uint32_t part = 0; part < layout.parts.size(); part++) {
        const doc::Chunk& chunk = *layout.parts[part]->chunk;
        for (uint32_t i = 0; i < chunk.paragraphs.size(); i++) {
            const doc::Paragraph& p = chunk.paragraphs[i];
            size_t from = 0, to = 0;
            if (!map.ParagraphRange({part, i, p.textBegin}, from, to)) continue;
            if (to < from || to > markdown.size()) return "a paragraph's range";
            size_t last = from;
            for (uint32_t k = p.pieceBegin; k < p.pieceEnd; k++) {
                const doc::Piece& piece = chunk.pieces[k];
                size_t begin = 0, end = 0;
                if (!map.SourceRange({part, i, piece.begin}, piece.end, begin, end)) return "a piece without a range";
                const std::string source = markdown.substr(std::min(begin, markdown.size()), end - std::min(begin, end));
                if (begin < from || end > to) return "a piece outside its paragraph: " + source;
                const doc::Piece* const before = k > p.pieceBegin ? &chunk.pieces[k - 1] : nullptr;
                const bool same = before && !piece.copied && !before->copied && before->source == piece.source;
                if (begin < last && !same) return "pieces out of order: " + source;
                last = begin;
                std::string text(chunk.Text(piece.begin, piece.end));
                for (size_t ghost = 0; (ghost = text.find(PageEditor::kGhost, ghost)) != std::string::npos;) {
                    text.erase(ghost, PageEditor::kGhost.size());
                }
                if (!piece.copied) {
                    const bool made = text.find("\xC2\xA0") != std::string::npos;
                    if (made && source.find('@') == std::string::npos) return "the engine's text is placed at " + source;
                    continue;
                }
                if (text != source) return "copied text is not what is written: " + text + " is " + source;
                if (end > begin) copied.emplace_back(begin, end);
            }
        }
    }
    std::sort(copied.begin(), copied.end());
    for (size_t i = 1; i < copied.size(); i++) {
        const auto [begin, end] = copied[i];
        if (begin < copied[i - 1].second) return "two texts are written at " + markdown.substr(begin, end - begin);
    }
    return {};
}

} // namespace rgui::test
