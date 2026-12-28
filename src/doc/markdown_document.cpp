// SPDX-License-Identifier: Apache-2.0
#include "doc/markdown.h"

#include "common/exact_math.h"
#include "core/anchors.h"
#include "core/highlight.h"
#include "core/math_parser.h"
#include "core/omml.h"
#include "doc/markdown_inline.h"
#include "doc/pictures.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace rgui::doc {
namespace {

namespace engine = TinyPdf::Internal;
using markdown::InlineOptions;
using markdown::Piece;

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool Blank(std::string_view text) { return std::all_of(text.begin(), text.end(), IsSpace); }
bool IsWord(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

std::string_view Trimmed(std::string_view text) {
    while (!text.empty() && IsSpace(text.front())) text.remove_prefix(1);
    while (!text.empty() && IsSpace(text.back())) text.remove_suffix(1);
    return text;
}

bool EqualsNoCase(std::string_view text, std::string_view lower) {
    if (text.size() != lower.size()) return false;
    for (size_t i = 0; i < text.size(); i++) {
        const char c = text[i] >= 'A' && text[i] <= 'Z' ? static_cast<char>(text[i] + 32) : text[i];
        if (c != lower[i]) return false;
    }
    return true;
}

bool IsMonospaced(std::string_view families) {
    const std::string_view first = families.substr(0, families.find(','));
    for (const char* name :
         {"monospace", "courier new", "courier", "consolas", "menlo", "monaco", "cascadia code", "cascadia mono",
          "lucida console", "source code pro", "roboto mono", "liberation mono", "dejavu sans mono", "noto sans mono",
          "fira code", "fira mono", "jetbrains mono", "ubuntu mono", "inconsolata", "sf mono", "andale mono", "ibm plex mono"}) {
        if (EqualsNoCase(first, name)) return true;
    }
    return false;
}

// Whether a picture's alternative text is the source of a diagram: the first word after its settings and comments
// one the engine draws, and more than a title's line.
bool IsDiagram(std::string_view text) {
    if (text.find('\n') == std::string_view::npos && text.find(';') == std::string_view::npos) return false;
    text = Trimmed(text);
    if (text.substr(0, 4) == "---\n") {
        const size_t end = text.find("\n---", 3);
        if (end == std::string_view::npos) return false;
        text = Trimmed(text.substr(end + 4));
    }
    while (text.substr(0, 2) == "%%") {
        const size_t end = std::min(text.find('\n'), text.size());
        text = Trimmed(text.substr(end));
    }
    size_t end = 0;
    while (end < text.size() && (IsWord(text[end]) || text[end] == '-')) end++;
    const std::string_view word = text.substr(0, end);
    for (const char* type : {"flowchart", "graph", "sequenceDiagram", "pie", "stateDiagram-v2", "stateDiagram", "classDiagram",
                             "erDiagram", "xychart-beta", "xychart", "gantt", "timeline", "quadrantChart", "journey", "kanban",
                             "packet-beta", "packet", "mindmap", "gitGraph"}) {
        if (word == type) return true;
    }
    return false;
}

// Whether a border at the left is all there is: a quote's bar.
bool IsBar(const Borders& b) {
    return b.left.width > 0 && b.top.width <= 0 && b.right.width <= 0 && b.bottom.width <= 0;
}

// The number of a name like "_a12" after `prefix`, or an "m12.svg" before `suffix`: nothing but digits.
bool IsNumbered(std::string_view name, std::string_view prefix, std::string_view suffix = {}) {
    if (name.size() <= prefix.size() + suffix.size() || name.substr(0, prefix.size()) != prefix) return false;
    if (name.substr(name.size() - suffix.size()) != suffix) return false;
    name = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
    return name.find_first_not_of("0123456789") == std::string_view::npos;
}

constexpr const char* kAlerts[] = {"", "NOTE", "TIP", "IMPORTANT", "WARNING", "CAUTION"};
constexpr const char* kAlertNames[] = {"", "note", "tip", "important", "warning", "caution"};
constexpr char kCheckbox[] = "\xE2\x98\x90";   // U+2610; checked ones are U+2611 and U+2612
constexpr size_t kMaxQuotes = 8;               // the engine reads no deeper
constexpr size_t kMaxPrefix = 64;              // nor so many lists in each other that their indents take more
constexpr float kNear = 1;                     // points

class DocumentWriter {
public:
    DocumentWriter(const Flow& flow, std::string_view pictures)
        : flow_(flow), styles_(*flow.styles), pictureName_(pictures) {}
    MarkdownDocument Write();

private:
    // A block's lines stand behind the marks of what it is in: "> " of a quote, the indent of an item.
    struct Item {
        uint8_t level = 0;
        float left = 0;            // its text's left edge
        size_t prefix = 0;         // of prefix_, without its own
    };
    struct Counter {
        int value[9] = {};
        bool started[9] = {};
    };
    struct Target {
        std::string url;
        uint32_t note = kNone;     // notes_
    };
    struct Note {
        const Chunk* chunk = nullptr;
        uint32_t begin = 0;        // its nodes
        uint32_t end = 0;
        uint32_t label = 0;        // its number in the text, 0 until a reference has it
        bool numbered = false;     // its text starts with its number
    };
    // What the text needs to know of a chunk beforehand.
    struct ChunkFacts {
        std::vector<std::pair<uint32_t, std::string>> anchors;   // elements to be put before a paragraph, by its index
        std::vector<uint32_t> notes;                              // notes_ whose nodes lie in it
    };
    struct Saved {
        size_t prefix, items;
        float offset;
        bool quoted;
    };
    enum class Quote : uint8_t { None, Paragraphs, Box };

    const CharStyle& CharOf(const Run& run) const { return styles_.chars[run.style]; }
    const ParagraphStyle& StyleOf(const Paragraph& p) const { return styles_.paragraphs[p.style]; }
    bool Mono(const CharStyle& style) const { return mono_[style.family]; }
    const std::vector<ListDefinition>& ListsOf(const Chunk& chunk) const { return chunk.lists.empty() ? flow_.lists : chunk.lists; }
    static bool IsFormula(const Object& object) { return object.kind == ObjectKind::Formula; }

    // ---- before writing
    void Survey();
    void FindNotes(const Chunk& chunk);
    void SurveyHeadings(const Chunk& chunk);
    void SurveyAnchors(const Chunk& chunk, uint32_t whole);
    std::string PlainText(const Chunk& chunk, const Paragraph& p) const;
    std::string UniqueId(std::string_view name);

    // ---- lines
    void BeginBlock(bool tight = false);
    void StartLine();
    void EndLine() { out_ += '\n'; }
    void WriteLines(std::string_view text);
    void PageBreak();
    void SetAlign(uint8_t align);

    // ---- containers
    void PopItems(size_t count);
    void Continue(float left, uint32_t list, uint8_t level);
    void EnterItem(uint8_t level, float left, const std::string& marker);
    Saved OpenQuote();
    Saved OpenQuoteOf(const Chunk& chunk, uint32_t& begin, uint32_t end, uint8_t alert, bool more);
    void CloseContainer(const Saved& saved);
    void CloseLooseQuote();

    // ---- blocks
    void WriteBody();
    void WriteNodes(const Chunk& chunk, uint32_t begin, uint32_t end);
    void WriteNode(const Chunk& chunk, uint32_t node);
    void WriteBox(const Chunk& chunk, uint32_t node);
    void WriteQuote(const Chunk& chunk, uint32_t begin, uint32_t end, uint8_t alert);
    void WriteParagraph(const Chunk& chunk, const Paragraph& p);
    template <typename Fn>
    void TakeAnchors(const Chunk& chunk, uint32_t paragraph, const Fn& fn);
    void WriteAnchors(const Chunk& chunk, uint32_t paragraph);
    bool WritePictures(const Chunk& chunk, const Paragraph& p);
    void WriteTable(const Chunk& chunk, uint32_t node);
    void WriteCell(const Chunk& chunk, uint32_t begin, uint32_t end, bool header, bool& any);
    void AddCodeLine(const Chunk& chunk, const Paragraph& p);
    void FlushCode();
    const char* LanguageOf(std::string_view code);
    void WriteNotes();
    void WriteFrontMatter();

    // ---- inline
    void WriteInline(const Chunk& chunk, const Paragraph& p, InlinePlace place, size_t skip, bool plain,
                     std::string_view lead = {});
    void Chunked(const Chunk& chunk);
    Target Resolve(std::string_view link);
    std::string FormulaMarkdown(std::string_view tex, bool display, bool beforeDigit, bool cell) const;
    bool ShowsSource(std::string_view code);
    std::string PictureMarkdown(const Chunk& chunk, const Object& object, std::string_view link, bool cell, bool sized,
                                float left);
    const std::string& PicturePath(uint32_t media);
    std::string NextMarker(const Chunk& chunk, const Paragraph& p, bool& ordered);
    std::string NoteLabel(uint32_t note);

    const Paragraph* FirstParagraph(const Chunk& chunk, uint32_t begin, uint32_t end) const {
        for (uint32_t i = begin; i < end; i++) {
            if (chunk.nodes[i].kind == Node::Kind::Paragraph) return &chunk.paragraphs[chunk.nodes[i].index];
        }
        return nullptr;
    }
    bool Empty(const Chunk& chunk, const Paragraph& p) const;
    bool IsCode(const Chunk& chunk, const Paragraph& p) const;

    const Flow& flow_;
    const Styles& styles_;
    const std::string_view pictureName_;     // what the pictures' names start with
    MarkdownDocument document_;
    std::string& out_ = document_.text;
    std::vector<bool> mono_;                 // by Styles::families
    std::vector<float> codeAfter_;           // the least space after a code paragraph, by ParagraphStyle::name

    std::string prefix_;
    std::string marker_;                     // the next line's start instead of prefix_: an item's or note's mark
    bool needBlank_ = false;
    std::vector<Item> items_;
    size_t firstItem_ = 0;                   // of items_, of the container being written
    float offset_ = 0;                       // of the box being written in its container
    size_t quotes_ = 0;
    bool quoted_ = false;                    // the paragraphs are a quote's already
    Quote looseQuote_ = Quote::None;         // a quote that goes on as long as such paragraphs follow
    Saved looseSaved_{};
    uint8_t align_ = 0;                      // of the <div> being written: 0 none, 1 left, 2 center, 3 right
    bool pendingBreak_ = false;
    bool contents_ = false;                  // the table of contents was written
    bool inNote_ = false;
    bool numbered_ = false;                  // the next paragraph starts with its note's number
    bool afterItem_ = false;                 // the last block was an item's text: another item needs no space before it

    std::unordered_map<uint32_t, Counter> counters_;
    std::unordered_set<uint32_t> begun_;

    // The code block being put together.
    bool code_ = false;
    bool codeMath_ = false;
    bool codeEnds_ = false;                  // its last line has space after it: another line is another block
    std::string codeText_;
    std::string codeColors_;                 // of each byte, the engine's index
    bool codeColored_ = false;
    std::vector<uint8_t> classes_;
    const char* language_ = nullptr;         // the last one found

    const Chunk* chunk_ = nullptr;           // whose links_ are resolved
    std::vector<Target> links_;
    std::unordered_map<const Chunk*, ChunkFacts> facts_;
    std::unordered_map<std::string, Target> targets_;
    std::unordered_set<std::string> ids_;    // slugs and elements'
    std::unordered_map<std::string, int> repeats_;
    std::unordered_map<const Paragraph*, std::string> slugs_;
    std::unordered_set<std::string_view> wanted_;   // places links go to
    std::vector<Note> notes_;
    std::unordered_map<uint32_t, uint32_t> noteOfId_;
    std::vector<uint32_t> noteOrder_;
    bool titled_ = false;                    // a heading says the title

    std::vector<std::string> pictures_;      // paths by media, empty before they are used

    markdown::InlineWriter inline_;
    std::vector<Piece> pieces_;
    std::deque<std::string> made_;           // what pieces_ view that was made for them
    engine::MathParseResult math_;
    std::string omml_;
};

// ---- before writing: headings' anchors, links' targets, notes ----------------------------------------------

std::string DocumentWriter::PlainText(const Chunk& chunk, const Paragraph& p) const {
    std::string text;
    for (uint32_t r = p.runBegin; r < p.runEnd; r++) {
        const Run& run = chunk.runs[r];
        if (run.kind == Run::Kind::Text) {
            text += chunk.Text(run.begin, run.end);
        } else if (run.kind != Run::Kind::Object) {
            text += ' ';
        } else if (IsFormula(chunk.objects[run.object])) {
            text += chunk.Text(chunk.objects[run.object].textBegin, chunk.objects[run.object].textEnd);
        }
    }
    return std::string(Trimmed(text));
}

bool DocumentWriter::Empty(const Chunk& chunk, const Paragraph& p) const {
    for (uint32_t r = p.runBegin; r < p.runEnd; r++) {
        const Run& run = chunk.runs[r];
        if (run.kind == Run::Kind::Text && !Blank(chunk.Text(run.begin, run.end))) return false;
        if (run.kind != Run::Kind::Object) continue;
        const ObjectKind kind = chunk.objects[run.object].kind;
        if (kind == ObjectKind::Picture || kind == ObjectKind::Formula || kind == ObjectKind::NoteMark) return false;
    }
    return true;
}

// Notes that stand in the text or behind another's: a paragraph in the notes' style that starts with its raised
// number, a bookmark on it, as RayoMD writes a note no reference of the text has.
void DocumentWriter::FindNotes(const Chunk& chunk) {
    size_t anchor = 0;
    for (uint32_t i = 0; i < chunk.nodes.size(); i = chunk.nodes[i].end) {
        const Node& node = chunk.nodes[i];
        if (node.kind != Node::Kind::Paragraph) continue;
        const Paragraph& p = chunk.paragraphs[node.index];
        if (StyleOf(p).role != Role::Note || p.runBegin == p.runEnd) continue;
        const Run& first = chunk.runs[p.runBegin];
        if (first.kind != Run::Kind::Text || CharOf(first).script <= 0) continue;
        while (anchor < chunk.anchors.size() && chunk.anchors[anchor].paragraph < node.index) anchor++;
        bool marked = false;
        for (size_t a = anchor; a < chunk.anchors.size() && chunk.anchors[a].paragraph == node.index; a++) {
            marked = marked || chunk.Text(chunk.anchors[a].begin, chunk.anchors[a].end).substr(0, 2) == "_n";
        }
        if (!marked) continue;
        ChunkFacts& facts = facts_[&chunk];
        if (!facts.notes.empty()) notes_[facts.notes.back()].end = i;
        facts.notes.push_back(static_cast<uint32_t>(notes_.size()));
        notes_.push_back({&chunk, i, static_cast<uint32_t>(chunk.nodes.size()), 0, true});
    }
}

// GitHub's anchors as the engine gives them: a repeated one numbered, skipping those another heading has.
void DocumentWriter::SurveyHeadings(const Chunk& chunk) {
    for (const Paragraph& p : chunk.paragraphs) {
        const Role role = StyleOf(p).role;
        if (role != Role::Heading && role != Role::Title) continue;
        const std::string text = PlainText(chunk, p);
        if (text.empty()) continue;
        titled_ = titled_ || text == Trimmed(flow_.title);
        std::string slug = engine::HeadingSlug(text);
        if (ids_.count(slug) != 0) {
            int& repeat = repeats_[slug];
            std::string numbered;
            do {
                numbered = slug + '-' + std::to_string(++repeat);
            } while (ids_.count(numbered) != 0);
            slug = std::move(numbered);
        }
        ids_.insert(slug);
        slugs_.emplace(&p, std::move(slug));
    }
}

std::string DocumentWriter::UniqueId(std::string_view name) {
    std::string id;
    for (const char c : name.substr(0, 64)) id += IsWord(c) || c == '-' || c == '_' ? c : '-';
    if (id.empty()) id = "a";
    std::string unique = id;
    while (!ids_.insert(unique).second) unique = id + '-' + std::to_string(++repeats_[id]);
    return unique;
}

// Where links go: a heading's anchor, else an element put before the paragraph. RayoMD's own bookmarks
// tell what they are: "_h3" a heading, "_a3" an HTML element, "_n3" a note, "_f0" the text's start.
// `whole` is the note a chunk of the notes is, kNone for the text's.
void DocumentWriter::SurveyAnchors(const Chunk& chunk, uint32_t whole) {
    const bool body = whole == kNone;
    for (const Anchor& anchor : chunk.anchors) {
        const std::string_view name = chunk.Text(anchor.begin, anchor.end);
        const bool element = flow_.paged && IsNumbered(name, "_a");
        if (!element && wanted_.count(name) == 0) continue;
        std::string key(name);
        if (targets_.count(key) != 0) continue;
        Target target;
        const Paragraph* const p = anchor.paragraph < chunk.paragraphs.size() ? &chunk.paragraphs[anchor.paragraph] : nullptr;
        if (flow_.paged && name.substr(0, 2) == "_f" && body) {
            target.url = "#top";
        } else if (flow_.paged && name.substr(0, 2) == "_n") {
            // The last of the chunk's notes that starts at or before it, else the one the chunk is.
            const std::vector<uint32_t>& own = facts_[&chunk].notes;
            const auto after = std::upper_bound(own.begin(), own.end(), anchor.paragraph, [&](uint32_t paragraph, uint32_t note) {
                return paragraph < chunk.nodes[notes_[note].begin].index;
            });
            if (after != own.begin()) target.note = after[-1];
            else if (!body) target.note = whole;
        }
        if (target.url.empty() && target.note == kNone && p) {
            const auto slug = slugs_.find(p);
            if (slug != slugs_.end() && !element) {
                target.url = "#" + slug->second;
            } else {
                const size_t hash = name.rfind('#');
                const size_t from = element ? 1 : hash == std::string_view::npos ? name.rfind('/') + 1 : hash + 1;
                const std::string id = UniqueId(name.substr(from));
                target.url = "#" + id;
                facts_[&chunk].anchors.emplace_back(anchor.paragraph, id);
            }
        }
        targets_.emplace(std::move(key), std::move(target));
    }
    const auto facts = facts_.find(&chunk);
    if (facts == facts_.end()) return;
    std::stable_sort(facts->second.anchors.begin(), facts->second.anchors.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
}

void DocumentWriter::Survey() {
    mono_.reserve(styles_.families.size());
    for (const std::string& family : styles_.families) mono_.push_back(IsMonospaced(family));
    for (const ParagraphStyle& style : styles_.paragraphs) {
        if (style.role != Role::Code && style.role != Role::MathSource) continue;
        if (codeAfter_.size() <= style.name) codeAfter_.resize(style.name + 1, 1e9f);
        codeAfter_[style.name] = std::min(codeAfter_[style.name], style.after);
    }
    std::vector<uint32_t> ids;
    for (const auto& note : flow_.notes) ids.push_back(note.first);
    std::sort(ids.begin(), ids.end());
    for (const uint32_t id : ids) {
        const Chunk& chunk = *flow_.notes.at(id);
        const uint32_t index = static_cast<uint32_t>(notes_.size());
        noteOfId_.emplace(id, index);
        notes_.push_back({&chunk, 0, static_cast<uint32_t>(chunk.nodes.size()), 0, false});
        FindNotes(chunk);
        if (notes_.size() > index + 1) notes_[index].end = notes_[index + 1].begin;
    }
    const auto each = [&](const auto& fn) {
        for (const auto& chunk : flow_.chunks) fn(*chunk, kNone);
        for (const uint32_t id : ids) fn(*flow_.notes.at(id), noteOfId_.at(id));
    };
    for (const auto& chunk : flow_.chunks) FindNotes(*chunk);
    each([&](const Chunk& chunk, uint32_t) {
        SurveyHeadings(chunk);
        for (const Link& link : chunk.links) {
            const std::string_view target = chunk.Text(link.begin, link.end);
            if (target.size() > 1 && target[0] == '#') wanted_.insert(target.substr(1));
        }
    });
    each([&](const Chunk& chunk, uint32_t whole) { SurveyAnchors(chunk, whole); });
}

DocumentWriter::Target DocumentWriter::Resolve(std::string_view link) {
    Target target;
    if (link.empty()) return target;
    if (link[0] != '#') {
        target.url = link;
        return target;
    }
    const auto found = targets_.find(std::string(link.substr(1)));
    return found != targets_.end() ? found->second : target;
}

// Resolves the links of the chunk about to be written, and starts its lists' numbers anew where it has its own.
void DocumentWriter::Chunked(const Chunk& chunk) {
    if (chunk_ == &chunk) return;
    chunk_ = &chunk;
    links_.clear();
    links_.reserve(chunk.links.size());
    for (const Link& link : chunk.links) links_.push_back(Resolve(chunk.Text(link.begin, link.end)));
    if (chunk.lists.empty()) return;
    counters_.clear();
    begun_.clear();
}

// ---- lines ------------------------------------------------------------------------------------------------

void DocumentWriter::StartLine() {
    if (marker_.empty()) {
        out_ += prefix_;
    } else {
        out_ += marker_;
        marker_.clear();
    }
}

// Before a block's first line: an empty line after the block before it, unless `tight`.
void DocumentWriter::BeginBlock(bool tight) {
    FlushCode();
    if (pendingBreak_ && prefix_.empty() && marker_.empty()) {
        pendingBreak_ = false;
        SetAlign(0);
        BeginBlock();
        out_ += "\\pagebreak\n";
    }
    if (needBlank_ && !tight) {
        std::string_view line = prefix_;
        while (!line.empty() && line.back() == ' ') line.remove_suffix(1);
        out_ += line;
        out_ += '\n';
    }
    needBlank_ = true;
    afterItem_ = false;
}

// `text`'s lines, each behind the prefix.
void DocumentWriter::WriteLines(std::string_view text) {
    for (;;) {
        const size_t end = text.find('\n');
        const std::string_view line = text.substr(0, end);
        StartLine();
        if (line.empty()) {
            while (!out_.empty() && out_.back() == ' ') out_.pop_back();
        }
        out_ += line;
        out_ += '\n';
        if (end == std::string_view::npos) return;
        text.remove_prefix(end + 1);
    }
}

void DocumentWriter::PageBreak() {
    if (inNote_ || quotes_ > 0) return;
    CloseLooseQuote();
    FlushCode();
    PopItems(0);
    if (needBlank_) pendingBreak_ = true;
}

// Blocks of one alignment in a <div>, the only way the engine and GitHub align Markdown.
void DocumentWriter::SetAlign(uint8_t align) {
    if (!prefix_.empty() || !marker_.empty()) return;
    if (align == align_) return;
    FlushCode();
    if (align_ != 0) {
        align_ = 0;
        BeginBlock();
        out_ += "</div>\n";
    }
    if (align == 0) return;
    BeginBlock();
    align_ = align;
    out_ += align == 1 ? "<div align=\"left\">\n" : align == 2 ? "<div align=\"center\">\n" : "<div align=\"right\">\n";
}

// ---- containers ---------------------------------------------------------------------------------------------

void DocumentWriter::PopItems(size_t count) {
    count = std::max(count, firstItem_);
    if (items_.size() <= count) return;
    FlushCode();
    if (!marker_.empty()) {
        // An item without anything.
        out_ += marker_;
        out_ += '\n';
        marker_.clear();
        needBlank_ = afterItem_ = true;
    }
    prefix_.resize(items_[count].prefix);
    items_.resize(count);
}

// Ends the items a block does not belong to: a DOCX's by where the block stands, an EPUB's by the list it is in.
void DocumentWriter::Continue(float left, uint32_t list, uint8_t level) {
    size_t count = items_.size();
    if (flow_.paged) {
        while (count > firstItem_ && !(items_[count - 1].left > 4 && left >= items_[count - 1].left - kNear)) count--;
    } else if (list == kNone) {
        count = firstItem_;
    } else {
        while (count > firstItem_ && items_[count - 1].level > level) count--;
    }
    PopItems(count);
}

void DocumentWriter::EnterItem(uint8_t level, float left, const std::string& marker) {
    const bool inList = items_.size() > firstItem_;
    size_t count = items_.size();
    while (count > firstItem_ && items_[count - 1].level >= level) count--;
    PopItems(count);
    SetAlign(0);
    BeginBlock(inList && afterItem_);
    Item item;
    item.level = level;
    item.left = left;
    item.prefix = prefix_.size();
    items_.push_back(item);
    marker_ = (marker_.empty() ? prefix_ : marker_) + marker;
    if (prefix_.size() < kMaxPrefix) prefix_.append(marker.size(), ' ');
    needBlank_ = false;
}

DocumentWriter::Saved DocumentWriter::OpenQuote() {
    SetAlign(0);
    BeginBlock();
    const Saved saved{prefix_.size(), firstItem_, offset_, quoted_};
    if (quotes_ < kMaxQuotes) {
        prefix_ += "> ";
        if (!marker_.empty()) marker_ += "> ";
    }
    quotes_++;
    quoted_ = true;
    firstItem_ = items_.size();
    offset_ = 0;
    needBlank_ = false;
    return saved;
}

void DocumentWriter::CloseContainer(const Saved& saved) {
    PopItems(0);
    FlushCode();
    if (!marker_.empty()) {
        out_ += marker_;
        out_ += '\n';
        marker_.clear();
    }
    prefix_.resize(saved.prefix);
    firstItem_ = saved.items;
    offset_ = saved.offset;
    quoted_ = saved.quoted;
    quotes_--;
    needBlank_ = true;
}

void DocumentWriter::CloseLooseQuote() {
    if (looseQuote_ == Quote::None) return;
    looseQuote_ = Quote::None;
    CloseContainer(looseSaved_);
}

// ---- lists ----------------------------------------------------------------------------------------------------

// The marker of an item, its number counted as the layout counts it.
std::string DocumentWriter::NextMarker(const Chunk& chunk, const Paragraph& p, bool& ordered) {
    const std::vector<ListDefinition>& lists = ListsOf(chunk);
    const ListDefinition& list = lists[p.list];
    const size_t at = std::min<size_t>(p.listLevel, 8);
    const ListLevel& level = list.levels[at];
    Counter& counter = counters_[list.counter];
    if (begun_.insert(p.list).second) {
        for (size_t i = 0; i < 9; i++) {
            if (list.restart[i]) counter.started[i] = false;
        }
    }
    counter.value[at] = counter.started[at] ? counter.value[at] + 1 : level.start;
    counter.started[at] = true;
    for (size_t deeper = at + 1; deeper < 9; deeper++) counter.started[deeper] = false;
    ordered = level.ordered;
    return level.ordered ? std::to_string(std::max(counter.value[at], 0)) + ". " : std::string("- ");
}

// ---- blocks ---------------------------------------------------------------------------------------------------

// Takes the ids of the elements to be put before `paragraph`: fn(id) for each.
template <typename Fn>
void DocumentWriter::TakeAnchors(const Chunk& chunk, uint32_t paragraph, const Fn& fn) {
    const auto found = facts_.find(&chunk);
    if (found == facts_.end()) return;
    std::vector<std::pair<uint32_t, std::string>>& anchors = found->second.anchors;
    auto anchor = std::lower_bound(anchors.begin(), anchors.end(), paragraph, [](const auto& a, uint32_t p) { return a.first < p; });
    for (; anchor != anchors.end() && anchor->first == paragraph; ++anchor) {
        if (!anchor->second.empty()) fn(anchor->second);
        anchor->second.clear();
    }
}

void DocumentWriter::WriteAnchors(const Chunk& chunk, uint32_t paragraph) {
    TakeAnchors(chunk, paragraph, [&](const std::string& id) {
        BeginBlock();
        StartLine();
        out_ += "<a id=\"" + id + "\"></a>\n";
    });
}

bool DocumentWriter::IsCode(const Chunk& chunk, const Paragraph& p) const {
    const Role role = StyleOf(p).role;
    if (role == Role::Code || role == Role::MathSource) return true;
    if (!flow_.paged || role == Role::Heading || role == Role::Title || p.item || p.task) return false;
    if (Empty(chunk, p)) return code_ && Mono(styles_.chars[StyleOf(p).mark]);
    // Text in a typewriter font all through, but not in the character style of inline code.
    for (uint32_t r = p.runBegin; r < p.runEnd; r++) {
        const Run& run = chunk.runs[r];
        if (run.kind == Run::Kind::Object || run.link != kNone) return false;
        const CharStyle& style = CharOf(run);
        if (run.kind == Run::Kind::Text && (style.code || !Mono(style)) && !Blank(chunk.Text(run.begin, run.end))) return false;
    }
    return true;
}

void DocumentWriter::WriteNodes(const Chunk& chunk, uint32_t begin, uint32_t end) {
    for (uint32_t i = begin; i < end; i = chunk.nodes[i].end) WriteNode(chunk, i);
}

void DocumentWriter::WriteNode(const Chunk& chunk, uint32_t index) {
    const Node& node = chunk.nodes[index];
    if (node.kind == Node::Kind::PageBreak) {
        PageBreak();
        return;
    }
    if (node.kind == Node::Kind::Paragraph) {
        WriteParagraph(chunk, chunk.paragraphs[node.index]);
        return;
    }
    if (node.kind == Node::Kind::Box) {
        WriteBox(chunk, index);
        return;
    }
    if (node.kind != Node::Kind::Table) return;
    // A quote's box, one cell whose left border is the bar; other tables of one column are only a frame.
    const Table& table = chunk.tables[node.index];
    const Paragraph* const first = FirstParagraph(chunk, index, node.end);
    CloseLooseQuote();
    const uint32_t list = first ? first->list : kNone;
    if (table.columns.size() < 2) {
        const bool single = index + 2 < node.end && chunk.nodes[index + 2].kind == Node::Kind::Cell &&
                            chunk.nodes[index + 2].end == node.end;
        if (single && IsBar(chunk.cells[chunk.nodes[index + 2].index].borders)) {
            Continue(offset_ + table.indent, list, first ? first->listLevel : 0);
            if (first) WriteAnchors(chunk, static_cast<uint32_t>(first - chunk.paragraphs.data()));
            WriteQuote(chunk, index + 3, node.end, 0);
            return;
        }
        const float offset = offset_;
        offset_ += table.indent;
        for (uint32_t row = index + 1; row < node.end; row = chunk.nodes[row].end) {
            for (uint32_t c = row + 1; c < chunk.nodes[row].end; c = chunk.nodes[c].end) {
                WriteNodes(chunk, c + 1, chunk.nodes[c].end);
            }
        }
        offset_ = offset;
        return;
    }
    Continue(offset_ + table.indent, list, first ? first->listLevel : 0);
    if (first) WriteAnchors(chunk, static_cast<uint32_t>(first - chunk.paragraphs.data()));
    WriteTable(chunk, index);
}

void DocumentWriter::WriteBox(const Chunk& chunk, uint32_t index) {
    const Node& node = chunk.nodes[index];
    const Box& box = chunk.boxes[node.index];
    const Paragraph* const first = FirstParagraph(chunk, index, node.end);
    const uint32_t paragraph = first ? static_cast<uint32_t>(first - chunk.paragraphs.data()) : 0;
    const float left = offset_ + box.margin.left + (flow_.paged ? box.padding.left + box.borders.left.width : 0);
    // An item that starts with the box: its text's edge does not have the list's indent.
    const auto begin = [&] {
        if (first && StyleOf(*first).breakBefore) PageBreak();
        const bool itemOfBox = !flow_.paged && first && first->item && first->list != kNone &&
                               StyleOf(*first).left < ListsOf(chunk)[first->list].levels[first->listLevel].indent - kNear;
        if (itemOfBox) {
            bool ordered = false;
            const std::string marker = NextMarker(chunk, *first, ordered);
            EnterItem(first->listLevel, left, marker);
        } else {
            Continue(left, first ? first->list : kNone, first ? first->listLevel : 0);
            if (first) WriteAnchors(chunk, paragraph);
        }
        return itemOfBox;
    };
    const Borders& b = box.borders;
    const bool lines = (b.top.width > 0 || b.bottom.width > 0) && b.left.width <= 0 && b.right.width <= 0;
    if (box.role == Role::Rule || (lines && first && Empty(chunk, *first) && node.end == index + 2)) {
        CloseLooseQuote();
        begin();
        SetAlign(0);
        BeginBlock();
        StartLine();
        out_ += "---\n";
        return;
    }
    if (box.role == Role::Code) {
        if (!flow_.paged) FlushCode();
        CloseLooseQuote();
        if (!code_) begin();
        for (uint32_t i = index + 1; i < node.end; i++) {
            if (chunk.nodes[i].kind != Node::Kind::Paragraph) continue;
            const Paragraph& p = chunk.paragraphs[chunk.nodes[i].index];
            if (i > index + 1 && StyleOf(p).breakBefore) PageBreak();
            AddCodeLine(chunk, p);
        }
        if (!flow_.paged) FlushCode();
        return;
    }
    if (box.role == Role::Quote || (flow_.paged && IsBar(b) && box.role != Role::Heading)) {
        // A box the chunk before may have begun goes on, as this one may in the next.
        const bool goesOn = looseQuote_ == Quote::Box && index == 0;
        const bool joins = node.end == chunk.nodes.size() && chunk.joins && quotes_ == (goesOn ? 1 : 0) && !inNote_;
        if (!goesOn) {
            if (looseQuote_ != Quote::Box) CloseLooseQuote();
            begin();
            if (!joins) {
                WriteQuote(chunk, index + 1, node.end, box.alert);
                return;
            }
            uint32_t content = index + 1;
            looseSaved_ = OpenQuoteOf(chunk, content, node.end, box.alert, true);
            looseQuote_ = Quote::Box;
            WriteNodes(chunk, content, node.end);
            return;
        }
        WriteNodes(chunk, index + 1, node.end);
        if (!joins) CloseLooseQuote();
        return;
    }
    // Any other box leaves no trace of its own.
    const float offset = offset_;
    if (flow_.paged) offset_ = left;
    WriteNodes(chunk, index + 1, node.end);
    offset_ = offset;
}

// Opens the quote of the blocks [begin, end) and, with `more`, those after them: an alert's when its first
// paragraph is the bold, coloured name of one, which `begin` then passes. The engine reads alerts at the top alone.
DocumentWriter::Saved DocumentWriter::OpenQuoteOf(const Chunk& chunk, uint32_t& begin, uint32_t end, uint8_t alert,
                                                  bool more) {
    uint8_t kind = 0;
    const bool top = quotes_ == 0 && items_.size() == firstItem_ && !inNote_ && (flow_.paged || alert != 0);
    if (top && begin < end && chunk.nodes[begin].kind == Node::Kind::Paragraph) {
        const Paragraph& title = chunk.paragraphs[chunk.nodes[begin].index];
        const auto runs = chunk.runs.begin();
        const bool named = std::all_of(runs + title.runBegin, runs + title.runEnd, [&](const Run& run) {
            return run.kind == Run::Kind::Text && CharOf(run).bold && CharOf(run).color != kBlack;
        });
        const std::string text = named ? PlainText(chunk, title) : std::string();
        for (uint8_t k = 1; k <= 5; k++) {
            if (EqualsNoCase(text, kAlertNames[k]) && (alert == 0 || alert == k)) kind = k;
        }
        // One without any text is none for the engine.
        bool body = more;
        for (uint32_t i = begin + 1; i < end && !body; i++) {
            body = chunk.nodes[i].kind == Node::Kind::Paragraph && !Empty(chunk, chunk.paragraphs[chunk.nodes[i].index]);
        }
        if (!body) kind = 0;
    }
    const Saved saved = OpenQuote();
    if (kind != 0) {
        StartLine();
        out_ += "[!";
        out_ += kAlerts[kind];
        out_ += "]\n";
        begin++;
    }
    return saved;
}

void DocumentWriter::WriteQuote(const Chunk& chunk, uint32_t begin, uint32_t end, uint8_t alert) {
    const Saved saved = OpenQuoteOf(chunk, begin, end, alert, false);
    WriteNodes(chunk, begin, end);
    CloseContainer(saved);
}

void DocumentWriter::WriteParagraph(const Chunk& chunk, const Paragraph& p) {
    const ParagraphStyle& style = StyleOf(p);
    const uint32_t index = static_cast<uint32_t>(&p - chunk.paragraphs.data());
    const float left = offset_ + style.left;
    if (style.breakBefore) PageBreak();
    if (style.role == Role::Contents) {
        CloseLooseQuote();
        PopItems(0);
        if (contents_ || quotes_ > 0 || inNote_) return;
        contents_ = true;
        SetAlign(0);
        BeginBlock();
        out_ += "[TOC]\n";
        return;
    }
    if (IsCode(chunk, p)) {
        CloseLooseQuote();
        if (!code_) Continue(left, p.list, p.listLevel);
        if (!code_) WriteAnchors(chunk, index);
        AddCodeLine(chunk, p);
        return;
    }
    const bool quote = style.role == Role::Quote && !quoted_ && flow_.paged;
    if (looseQuote_ == Quote::Paragraphs && !quote) CloseLooseQuote();
    if (looseQuote_ == Quote::Box && quotes_ == 1 && !quoted_) CloseLooseQuote();

    // An item's own mark, or a box before its text.
    const bool heading = style.role == Role::Heading || style.role == Role::Title;
    const std::vector<ListDefinition>& lists = ListsOf(chunk);
    const bool listed = p.item && !heading && p.list < lists.size() && p.listLevel < lists[p.list].levels.size();
    std::string_view text = chunk.Text(p);
    // A box that is an object stands for its text.
    const Run* const start = p.runBegin < p.runEnd ? &chunk.runs[p.runBegin] : nullptr;
    const Object* const label = start && start->object != kNone && chunk.objects[start->object].kind == ObjectKind::Label ? &chunk.objects[start->object] : nullptr;
    if (label) text = chunk.Text(label->textBegin, label->textEnd);
    const bool boxed = text.size() > 2 && text.substr(0, 2) == std::string_view(kCheckbox, 2) && text[2] >= '\x90' && text[2] <= '\x92';
    const ListLevel* const listLevel = listed ? &lists[p.list].levels[p.listLevel] : nullptr;
    const bool unmarked = listLevel && !listLevel->ordered && listLevel->text.empty();
    const bool task = p.task || (listed && unmarked && boxed);
    const bool item = task || (listed && !(unmarked && flow_.paged));
    // The box that starts with the item is written, and its mark with it.
    const bool marked = !flow_.paged && item && !marker_.empty() && items_.size() > 0 && firstItem_ == items_.size();
    const bool empty = Empty(chunk, p);
    if (empty && !item) {
        if (code_) FlushCode();
        // It parts what stands around it, but not an item from its blocks.
        if (items_.size() == firstItem_ && looseQuote_ == Quote::Paragraphs) CloseLooseQuote();
        return;
    }
    size_t skip = 0;
    if (item && !marked) {
        FlushCode();
        CloseLooseQuote();
        uint8_t level = p.listLevel;
        if (task && p.list == kNone) {
            // Where it stands tells how deep it is.
            size_t count = items_.size();
            while (count > firstItem_ && items_[count - 1].left >= left - kNear) count--;
            level = count > firstItem_ ? static_cast<uint8_t>(items_[count - 1].level + 1) : 0;
        }
        bool ordered = false;
        std::string marker = p.list != kNone && !task ? NextMarker(chunk, p, ordered) : std::string("- ");
        const auto anchored = facts_.find(&chunk);
        if (anchored != facts_.end() && !anchored->second.anchors.empty()) {
            size_t count = items_.size();
            while (count > firstItem_ && items_[count - 1].level >= level) count--;
            PopItems(count);
            WriteAnchors(chunk, index);
        }
        EnterItem(level, left, marker);
        if (task) {
            marker_ += text[2] == '\x90' ? "[ ] " : "[x] ";
            skip = 3;
            while (skip < text.size() && text[skip] == ' ') skip++;
        }
        if (empty) return;   // its blocks take the mark, or nothing does
    } else if (!marked) {
        Continue(left, p.list, p.listLevel);
        WriteAnchors(chunk, index);
    }
    if (numbered_ && p.runBegin < p.runEnd) {
        numbered_ = false;
        skip = chunk.runs[p.runBegin].end - p.textBegin;
        while (skip < text.size() && text[skip] == ' ') skip++;
    }
    if (quote && looseQuote_ == Quote::None) {
        looseSaved_ = OpenQuote();
        looseQuote_ = Quote::Paragraphs;
        quoted_ = false;
    }

    const Run* const only = p.runEnd - p.runBegin == 1 ? &chunk.runs[p.runBegin] : nullptr;
    const Object* const alone = only && only->kind == Run::Kind::Object ? &chunk.objects[only->object] : nullptr;
    if (alone && IsFormula(*alone) && alone->display) {
        const Object& object = *alone;
        std::string tex;
        for (std::string_view rest = Trimmed(chunk.Text(object.textBegin, object.textEnd)); !rest.empty();) {
            const size_t end = std::min(rest.find('\n'), rest.size());
            const std::string_view line = Trimmed(rest.substr(0, end));
            if (!line.empty()) {
                if (!tex.empty()) tex += '\n';
                tex += line;
            }
            rest.remove_prefix(std::min(end + 1, rest.size()));
        }
        if (tex.empty()) return;
        const bool fence = tex.find("$$") != std::string::npos;
        SetAlign(0);
        BeginBlock();
        WriteLines((fence ? "```math\n" : "$$\n") + tex + (fence ? "\n```" : "\n$$"));
        return;
    }
    if (!heading && !item && WritePictures(chunk, p)) return;
    const bool centred = style.role == Role::Title || style.role == Role::Figure || (!flow_.paged && alone);
    SetAlign(item || items_.size() > firstItem_ || style.role == Role::Rule ? 0
          : style.align == Align::Center                                ? (centred ? 0 : 2)
          : style.align == Align::Right                                 ? 3
          : style.role == Role::Figure                                  ? 1
                                                                        : 0);
    if (!item) BeginBlock();
    StartLine();
    if (heading) {
        out_.append(std::clamp<size_t>(style.role == Role::Title ? 1 : style.level, 1, 6), '#');
        out_ += ' ';
    }
    WriteInline(chunk, p, heading ? InlinePlace::Heading : InlinePlace::Line, skip, heading);
    while (!out_.empty() && out_.back() == ' ') out_.pop_back();
    EndLine();
    needBlank_ = true;
    afterItem_ = item;
}

// ---- code ------------------------------------------------------------------------------------------------------

namespace {

// The colours of the engine's tokens in its light style (export_shared.cpp's MakeColors), by their index.
constexpr Color kTokenColors[] = {0xFF1F1F1F, 0xFF59636E, 0xFF0A3069, 0xFF0550AE, 0xFFCF222E,
                                  0xFF6639BA, 0xFF953800, 0xFF116329, 0xFF82071E, 0xFF8250DF};

} // namespace

void DocumentWriter::AddCodeLine(const Chunk& chunk, const Paragraph& p) {
    const ParagraphStyle& style = StyleOf(p);
    const bool math = style.role == Role::MathSource;
    if (code_ && (codeEnds_ || math != codeMath_)) FlushCode();
    if (!code_) {
        SetAlign(0);
        BeginBlock();
        code_ = true;
        codeMath_ = math;
        codeText_.clear();
        codeColors_.clear();
        codeColored_ = false;
    } else {
        codeText_ += '\n';
        codeColors_ += '\0';
    }
    for (uint32_t r = p.runBegin; r < p.runEnd; r++) {
        const Run& run = chunk.runs[r];
        if (run.kind == Run::Kind::Object) continue;
        codeText_ += chunk.Text(run.begin, run.end);
        const Color color = CharOf(run).color;
        char index = '\xFF';
        for (size_t k = 0; k < std::size(kTokenColors); k++) {
            if (kTokenColors[k] == color) index = static_cast<char>(k);
        }
        codeColored_ = codeColored_ || (index > 0);
        codeColors_.append(run.end - run.begin, index);
    }
    // RayoMD's blocks end with space after their last line; a style that has it after every line does not.
    codeEnds_ = (style.role == Role::Code || math) && style.name < codeAfter_.size() && style.after > codeAfter_[style.name] + 3;
}

// The language whose tokens the engine colours as the code is coloured, the likeliest of several first; none for
// code in one colour.
const char* DocumentWriter::LanguageOf(std::string_view code) {
    static constexpr const char* kLanguages[] = {"bash", "json", "python", "javascript", "typescript", "c", "cpp", "go",
                                                 "rust", "java", "csharp", "html", "xml", "css", "scss", "yaml", "toml", "ini",
                                                 "sql", "diff", "ruby", "php", "kotlin", "swift", "powershell", "bat",
                                                 "dockerfile", "console", "pycon"};
    if (codeColors_.find('\xFF') != std::string::npos) return nullptr;
    const auto matches = [&](const char* name, size_t size, size_t compared) {
        classes_.resize(size);
        engine::ClassifyCode(engine::CodeLanguage(name), code.substr(0, size), classes_.data());
        uint8_t color = 0;
        for (size_t i = 0; i < compared; i++) {
            if (code[i] == '\n') continue;
            // A character has the colour of its first byte.
            if ((static_cast<unsigned char>(code[i]) & 0xC0) != 0x80) color = engine::kCodeColorOfClass[classes_[i] & 15];
            if (color != static_cast<uint8_t>(codeColors_[i])) return false;
        }
        return true;
    };
    // The first lines tell most languages apart; the last of them may read otherwise with what follows.
    size_t head = std::min(code.find('\n', std::min<size_t>(400, code.size())), code.size());
    const size_t sure = head == code.size() ? head : code.rfind('\n', head - 1) + 1;
    const auto fits = [&](const char* name) {
        return matches(name, head, sure) && (head == code.size() || matches(name, code.size(), code.size()));
    };
    if (language_ && fits(language_)) return language_;
    for (const char* name : kLanguages) {
        if (name != language_ && fits(name)) return language_ = name;
    }
    return nullptr;
}

void DocumentWriter::FlushCode() {
    if (!code_) return;
    code_ = false;
    std::string_view code = codeText_;
    // A fence longer than any in it.
    size_t longest = 0;
    for (size_t i = code.find("```"); i != std::string_view::npos;) {
        size_t end = i;
        while (end < code.size() && code[end] == '`') end++;
        longest = std::max(longest, end - i);
        i = code.find("```", end);
    }
    std::string fence(std::max<size_t>(3, longest + 1), '`');
    const bool dollars = codeMath_ && !Blank(code) && code.find("$$") == std::string_view::npos &&
                         code.find("\n\n") == std::string_view::npos;
    if (dollars) fence = "$$";
    StartLine();
    out_ += fence;
    if (codeMath_ && !dollars) out_ += "math";
    else if (const char* const language = codeColored_ && !codeMath_ ? LanguageOf(code) : nullptr) out_ += language;
    out_ += '\n';
    if (!code.empty()) WriteLines(code);
    StartLine();
    out_ += fence;
    out_ += '\n';
    needBlank_ = true;
}

// ---- pictures ---------------------------------------------------------------------------------------------------

const std::string& DocumentWriter::PicturePath(uint32_t index) {
    static const std::string kNothing;
    if (index >= flow_.media.size()) return kNothing;
    const Media& media = flow_.media[index];
    const std::shared_ptr<const std::string>& bytes = media.svg ? media.svg : media.bytes;
    if (!bytes) return kNothing;
    pictures_.resize(flow_.media.size());
    std::string& path = pictures_[index];
    if (!path.empty()) return path;
    std::string extension;
    switch (TypeOf(*bytes)) {
    case PictureType::Svg: extension = ".svg"; break;
    case PictureType::Png: extension = ".png"; break;
    case PictureType::Jpeg: extension = ".jpg"; break;
    case PictureType::Gif: extension = ".gif"; break;
    case PictureType::Webp: extension = ".webp"; break;
    default: {
        // What the file says it is.
        const size_t dot = media.name.rfind('.');
        if (dot != std::string::npos && media.name.size() - dot <= 6) extension = media.name.substr(dot);
        if (std::any_of(extension.begin(), extension.end(), [](char c) { return !IsWord(c) && c != '.'; })) extension.clear();
        break;
    }
    }
    path = std::string(pictureName_) + std::to_string(document_.pictures.size() + 1) + extension;
    document_.pictures.push_back({path, bytes});
    return path;
}

namespace {

void AppendAttribute(std::string& out, std::string_view text) {
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '"') out += "&quot;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
    }
}

// Points as an <img>'s pixels, at most three places.
std::string Pixels(float points) {
    const long long thousandths = RayoMd::ExactMath::LlRound(static_cast<double>(points) / 0.75 * 1000);
    std::string text = std::to_string(thousandths / 1000);
    if (thousandths % 1000 == 0) return text;
    std::string places = std::to_string(1000 + thousandths % 1000).substr(1);
    while (places.back() == '0') places.pop_back();
    return text + "." + places;
}

} // namespace

// A picture as Markdown, or as an <img> when `sized` and it is not shown at its own size; its alternative text
// when there is no file for it.
std::string DocumentWriter::PictureMarkdown(const Chunk& chunk, const Object& object, std::string_view link, bool cell,
                                            bool sized, float left) {
    const std::string_view alt = chunk.Text(object.textBegin, object.textEnd);
    const std::string& path = PicturePath(object.media);
    std::string out;
    if (path.empty()) return out;
    float width = 0, height = 0;
    if (sized && (object.width > 0 || object.percent > 0)) {
        const Media& media = flow_.media[object.media];
        // The Markdown's picture stands upright. A DOCX has the size of its photo as the file is.
        const uint8_t turn = media.bytes ? PictureTurn(*media.bytes) : 1;
        float shownWidth = object.width, shownHeight = object.height;
        if (flow_.paged && SwapsSides(turn) && shownHeight > 0) std::swap(shownWidth, shownHeight);
        int w = 0, h = 0;
        if (object.percent > 0) {
            width = object.percent;
        } else if (media.bytes && PictureSize(*media.bytes, w, h, turn) && w > 0 && h > 0) {
            // What the engine would show: 96 pixels to the inch, an SVG's PNG two a point, no wider than the text.
            const float scale = media.svg ? 0.5f : 0.75f;
            const float ownWidth = static_cast<float>(w) * scale, ownHeight = static_cast<float>(h) * scale;
            float room = 1e9f, tall = 1e9f;
            if (!flow_.sections.empty()) {
                const Section& section = flow_.sections[0];
                room = std::max(36.0f, section.width - section.margin.left - section.margin.right - left);
                tall = section.height - section.margin.top - section.margin.bottom;
            }
            const float fit = std::min({1.0f, room / ownWidth, tall / ownHeight});
            const auto far = [](float a, float b) { return a > b * 1.02f + 1 || b > a * 1.02f + 1; };
            if (far(shownWidth, ownWidth * fit) || (shownHeight > 0 && far(shownHeight, ownHeight * fit))) {
                width = shownWidth;
                if (shownHeight > 0 && far(shownHeight, shownWidth * ownHeight / ownWidth)) height = shownHeight;
            }
        } else if (!media.bytes && !flow_.paged) {
            width = object.width;
        }
    }
    if (width > 0) {
        if (!link.empty()) {
            out += "<a href=\"";
            AppendAttribute(out, link);
            out += "\">";
        }
        out += "<img src=\"";
        AppendAttribute(out, path);
        out += "\" alt=\"";
        AppendAttribute(out, alt);
        out += "\" width=\"" + (object.percent > 0 ? std::to_string(static_cast<int>(width + 0.5f)) + "%" : Pixels(width)) + "\"";
        if (height > 0) out += " height=\"" + Pixels(height) + "\"";
        out += ">";
        if (!link.empty()) out += "</a>";
        return out;
    }
    if (!link.empty()) out += '[';
    out += "![";
    markdown::AppendAlternative(out, alt, cell);
    out += "](";
    markdown::AppendDestination(out, path, cell, false);
    out += ')';
    if (!link.empty()) {
        out += "](";
        markdown::AppendDestination(out, link, cell, false);
        out += ')';
    }
    return out;
}

// A paragraph of nothing but pictures, on a line of its own; a diagram as its source.
bool DocumentWriter::WritePictures(const Chunk& chunk, const Paragraph& p) {
    size_t count = 0;
    const Object* diagram = nullptr;
    for (uint32_t r = p.runBegin; r < p.runEnd; r++) {
        const Run& run = chunk.runs[r];
        if (run.kind == Run::Kind::Text && !Blank(chunk.Text(run.begin, run.end))) return false;
        if (run.kind != Run::Kind::Object) continue;
        const Object& object = chunk.objects[run.object];
        if (object.kind != ObjectKind::Picture || IsFormula(object)) return false;
        if (IsDiagram(chunk.Text(object.textBegin, object.textEnd))) diagram = &object;
        else if (PicturePath(object.media).empty()) return false;
        count++;
    }
    if (count == 0 || (diagram && count > 1)) return false;
    const ParagraphStyle& style = StyleOf(p);
    if (diagram) {
        SetAlign(0);
        BeginBlock();
        std::string_view source = chunk.Text(diagram->textBegin, diagram->textEnd);
        std::string fence = "```";
        while (source.find(fence) != std::string_view::npos) fence += '`';
        WriteLines(fence + "mermaid\n" + std::string(source) + "\n" + fence);
        return true;
    }
    const bool own = style.role == Role::Figure || !flow_.paged;   // centred by itself
    SetAlign(items_.size() > firstItem_ || !own || style.align == Align::Center ? 0
             : style.align == Align::Right                                      ? 3
             : flow_.paged                                                      ? 1
                                                                                : 0);
    BeginBlock();
    StartLine();
    bool first = true;
    for (uint32_t r = p.runBegin; r < p.runEnd; r++) {
        const Run& run = chunk.runs[r];
        if (run.kind != Run::Kind::Object) continue;
        if (!first) out_ += ' ';
        first = false;
        const std::string_view link = run.link != kNone ? std::string_view(links_[run.link].url) : std::string_view();
        out_ += PictureMarkdown(chunk, chunk.objects[run.object], link, false, true, offset_ + style.left);
    }
    EndLine();
    return true;
}

// ---- inline -----------------------------------------------------------------------------------------------------

std::string DocumentWriter::NoteLabel(uint32_t note) {
    Note& entry = notes_[note];
    if (entry.label == 0) {
        noteOrder_.push_back(note);
        entry.label = static_cast<uint32_t>(noteOrder_.size());
    }
    return "[^" + std::to_string(entry.label) + "]";
}

std::string DocumentWriter::FormulaMarkdown(std::string_view tex, bool display, bool beforeDigit, bool cell) const {
    std::string body;
    tex = Trimmed(tex);
    for (size_t i = 0; i < tex.size(); i++) {
        if (tex[i] == '\\' && i + 1 < tex.size()) {
            // "\|" would lose its backslash in a cell.
            if (cell && tex[i + 1] == '|') body += "\\Vert ";
            else body.append(tex, i, 2);
            i++;
        } else {
            body += static_cast<unsigned char>(tex[i]) < 0x20 ? ' ' : tex[i];
        }
    }
    if (body.empty()) return body;
    if (display) return "$$" + body + "$$";
    return beforeDigit ? "\\( " + body + " \\)" : "$" + body + "$";
}

// Whether inline code is what the engine shows for a formula it cannot set: "$...$" as it was written.
bool DocumentWriter::ShowsSource(std::string_view code) {
    const bool display = code.size() > 4 && code.substr(0, 2) == "$$" && code.substr(code.size() - 2) == "$$";
    if (!display && (code.size() < 3 || code.front() != '$' || code.back() != '$')) return false;
    const std::string_view tex = display ? code.substr(2, code.size() - 4) : code.substr(1, code.size() - 2);
    if (IsSpace(tex.front()) || IsSpace(tex.back()) || tex.find('$') != std::string_view::npos || tex.back() == '\\') return false;
    // The fonts of an EPUB's formulas have few letters beyond ASCII ("\\text{...}" in another language).
    const bool foreign = std::any_of(tex.begin(), tex.end(), [](char c) { return static_cast<unsigned char>(c) >= 0x80; });
    if (!flow_.paged && foreign && tex.find('\\') != std::string_view::npos) return true;
    omml_.clear();
    return !engine::AppendOmml(omml_, tex, display, math_);
}

// The paragraph's runs from byte `skip` of its text on. `plain`: bold or italic all through is the style of what
// it is, a heading or a table's header. `lead` goes before it.
void DocumentWriter::WriteInline(const Chunk& chunk, const Paragraph& p, InlinePlace place, size_t skip, bool plain,
                                 std::string_view lead) {
    pieces_.clear();
    made_.clear();
    const bool cell = place == InlinePlace::Cell;
    bool allBold = plain, allItalic = plain;
    bool formula = false;
    for (uint32_t r = p.runBegin; r < p.runEnd; r++) {
        const Run& run = chunk.runs[r];
        if (run.kind == Run::Kind::Object) formula = formula || IsFormula(chunk.objects[run.object]);
        if (run.kind != Run::Kind::Text || Blank(chunk.Text(run.begin, run.end))) continue;
        allBold = allBold && CharOf(run).bold;
        allItalic = allItalic && CharOf(run).italic;
    }
    const auto raw = [&](std::string text, std::string_view link = {}) {
        if (text.empty()) return;
        made_.push_back(std::move(text));
        Piece piece;
        piece.text = made_.back();
        piece.link = link;
        piece.raw = true;
        pieces_.push_back(piece);
    };
    if (!lead.empty()) {
        Piece piece;
        piece.text = lead;
        pieces_.push_back(piece);
    }
    const size_t first = pieces_.size();
    bool afterNumber = false;
    for (uint32_t r = p.runBegin; r < p.runEnd; r++) {
        const Run& run = chunk.runs[r];
        const Target* const target = run.link != kNone ? &links_[run.link] : nullptr;
        const std::string_view link = target ? std::string_view(target->url) : std::string_view();
        if (run.kind == Run::Kind::Object) {
            const Object& object = chunk.objects[run.object];
            switch (IsFormula(object) ? ObjectKind::Formula : object.kind) {
            case ObjectKind::Picture: {
                std::string picture = PictureMarkdown(chunk, object, link, cell, false, 0);
                if (!picture.empty()) {
                    raw(std::move(picture));
                } else if (object.textEnd > object.textBegin) {
                    Piece piece;
                    piece.text = chunk.Text(object.textBegin, object.textEnd);
                    piece.link = link;
                    pieces_.push_back(piece);
                }
                break;
            }
            case ObjectKind::Formula: {
                const char next = r + 1 < p.runEnd ? chunk.text[chunk.runs[r + 1].begin] : ' ';
                const bool display = object.display && !cell && place != InlinePlace::Heading;
                if (display && pieces_.size() > first && !IsSpace(pieces_.back().text.back())) raw(" ");
                raw(FormulaMarkdown(chunk.Text(object.textBegin, object.textEnd), display, next >= '0' && next <= '9', cell));
                if (display && std::string_view(" .,;:!?)").find(next) == std::string_view::npos) raw(" ");
                break;
            }
            case ObjectKind::NoteMark: {
                const auto note = noteOfId_.find(object.id);
                if (note != noteOfId_.end()) raw(NoteLabel(note->second));
                break;
            }
            case ObjectKind::NoteNumber: afterNumber = true; break;
            default: break;
            }
            continue;
        }
        if (run.end - p.textBegin <= skip) continue;
        std::string_view text = chunk.Text(std::max<uint32_t>(run.begin, p.textBegin + static_cast<uint32_t>(skip)), run.end);
        const CharStyle& style = CharOf(run);
        if (run.kind == Run::Kind::Break) {
            raw(place == InlinePlace::Heading ? " " : "<br>");
            continue;
        }
        Piece piece;
        piece.link = link;
        if (run.kind == Run::Kind::Tab) text = " ";
        if (afterNumber) {
            while (!text.empty() && IsSpace(text.front())) text.remove_prefix(1);
            if (text.empty()) continue;
            afterNumber = false;
        }
        // A reference to a note that is a link: its number, raised.
        if (target && target->note != kNone && style.script > 0) {
            raw(NoteLabel(target->note));
            continue;
        }
        // RayoMD's mark that a paragraph's formulas are inline.
        if (formula && text == "\xE2\x80\x8B") continue;
        const bool code = style.code || Mono(style);
        if (code && link.empty() && ShowsSource(text)) {
            raw(std::string(text));
            continue;
        }
        const bool marked = style.mark && !code && style.fill != 0 && style.fill != 0xFFFFFFFFu;
        piece.text = text;
        piece.style = static_cast<uint8_t>((style.bold && !allBold ? markdown::kBold : 0) |
                                           (style.italic && !allItalic ? markdown::kItalic : 0) |
                                           (style.strike ? markdown::kStrike : 0) |
                                           (style.underline && run.link == kNone ? markdown::kUnderline : 0) |
                                           (marked ? markdown::kMark : 0) | (code ? markdown::kCode : 0) |
                                           (style.script > 0 ? markdown::kSuper : style.script < 0 ? markdown::kSub : 0));
        pieces_.push_back(piece);
    }
    // No white space or line breaks at the paragraph's ends.
    const auto blank = [](const Piece& piece) { return piece.raw ? piece.text == "<br>" || piece.text == " " : Blank(piece.text); };
    while (pieces_.size() > first && blank(pieces_.back())) pieces_.pop_back();
    size_t from = first;
    while (from < pieces_.size() && blank(pieces_[from])) from++;
    pieces_.erase(pieces_.begin() + static_cast<std::ptrdiff_t>(first), pieces_.begin() + static_cast<std::ptrdiff_t>(from));
    if (pieces_.size() > first && !pieces_[first].raw) {
        std::string_view& text = pieces_[first].text;
        while (!text.empty() && IsSpace(text.front())) text.remove_prefix(1);
    }
    if (pieces_.size() > first && !pieces_.back().raw) {
        std::string_view& text = pieces_.back().text;
        while (!text.empty() && IsSpace(text.back())) text.remove_suffix(1);
    }
    InlineOptions options;
    options.place = place;
    options.addresses = true;
    inline_.Write(out_, pieces_.data(), pieces_.size(), options);
}

// ---- tables ------------------------------------------------------------------------------------------------------

// What a cell holds on one line, its paragraphs a line break apart.
void DocumentWriter::WriteCell(const Chunk& chunk, uint32_t begin, uint32_t end, bool header, bool& any) {
    for (uint32_t i = begin; i < end; i++) {
        if (chunk.nodes[i].kind != Node::Kind::Paragraph) continue;
        const Paragraph& p = chunk.paragraphs[chunk.nodes[i].index];
        if (Empty(chunk, p)) continue;
        if (any) out_ += "<br>";
        any = true;
        std::string lead;
        const std::vector<ListDefinition>& lists = ListsOf(chunk);
        if (p.item && p.list < lists.size() && p.listLevel < lists[p.list].levels.size()) {
            bool ordered = false;
            lead = NextMarker(chunk, p, ordered);
            if (!ordered) lead = lists[p.list].levels[p.listLevel].text.empty() ? "" : "\xE2\x80\xA2 ";
        }
        TakeAnchors(chunk, chunk.nodes[i].index, [&](const std::string& id) { out_ += "<a id=\"" + id + "\"></a>"; });
        WriteInline(chunk, p, InlinePlace::Cell, 0, header, lead);
    }
}

void DocumentWriter::WriteTable(const Chunk& chunk, uint32_t index) {
    const Node& node = chunk.nodes[index];
    const uint32_t columns = static_cast<uint32_t>(chunk.tables[node.index].columns.size());
    if (index + 1 == node.end) return;
    // A column is aligned as its second cell is: headers may have an alignment of their own.
    std::vector<Align> aligns(columns, Align::Left);
    const uint32_t second = chunk.nodes[index + 1].end;
    const uint32_t row = second < node.end ? second : index + 1;
    for (uint32_t c = row + 1; c < chunk.nodes[row].end; c = chunk.nodes[c].end) {
        const Cell& cell = chunk.cells[chunk.nodes[c].index];
        const Paragraph* const p = FirstParagraph(chunk, c, chunk.nodes[c].end);
        if (p && cell.column < columns) aligns[cell.column] = StyleOf(*p).align;
    }
    SetAlign(0);
    BeginBlock();
    for (uint32_t r = index + 1; r < node.end; r = chunk.nodes[r].end) {
        StartLine();
        out_ += '|';
        uint32_t column = 0;
        const auto empty = [&](uint32_t until) {
            for (; column < until; column++) out_ += "  |";
        };
        for (uint32_t c = r + 1; c < chunk.nodes[r].end; c = chunk.nodes[c].end) {
            const Cell& cell = chunk.cells[chunk.nodes[c].index];
            empty(cell.column);
            if (!cell.merged) {
                out_ += ' ';
                bool any = false;
                WriteCell(chunk, c + 1, chunk.nodes[c].end, r == index + 1, any);
                out_ += " |";
                column++;
            }
            empty(cell.column + cell.span);
        }
        empty(columns);
        out_ += '\n';
        if (r != index + 1) continue;
        StartLine();
        out_ += '|';
        for (const Align align : aligns) out_ += align == Align::Center ? " :-: |" : align == Align::Right ? " --: |" : " --- |";
        out_ += '\n';
    }
}

// ---- the document -------------------------------------------------------------------------------------------------

void DocumentWriter::WriteFrontMatter() {
    const std::string_view title = Trimmed(flow_.title);
    if (title.empty() || titled_ || title == "Untitled") return;
    out_ += "---\ntitle: \"";
    for (const char c : title) {
        if (c == '"' || c == '\\') out_ += '\\';
        out_ += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
    }
    out_ += "\"\n---\n";
    needBlank_ = true;
}

void DocumentWriter::WriteBody() {
    size_t sheet = 1, section = 1;
    for (uint32_t c = 0; c < flow_.chunks.size(); c++) {
        const Chunk& chunk = *flow_.chunks[c];
        Chunked(chunk);
        if (sheet < flow_.sheets.size() && flow_.sheets[sheet] == c) {
            PageBreak();
            sheet++;
        }
        const auto facts = facts_.find(&chunk);
        size_t note = 0;
        for (uint32_t i = 0; i < chunk.nodes.size();) {
            while (section < flow_.sections.size() &&
                   (flow_.sections[section].chunk < c || (flow_.sections[section].chunk == c && flow_.sections[section].node <= i))) {
                if (!flow_.sections[section].continuous) PageBreak();
                section++;
            }
            if (facts != facts_.end() && note < facts->second.notes.size() && notes_[facts->second.notes[note]].begin == i) {
                i = notes_[facts->second.notes[note++]].end;
                continue;
            }
            WriteNode(chunk, i);
            i = chunk.nodes[i].end;
        }
    }
    CloseLooseQuote();
    PopItems(0);
    FlushCode();
    SetAlign(0);
}

// The notes' definitions in the order of their references, those only a note refers to after it.
void DocumentWriter::WriteNotes() {
    inNote_ = true;
    pendingBreak_ = false;
    for (uint32_t i = 0, rest = 0;; i++) {
        while (i == noteOrder_.size() && rest < notes_.size()) {
            if (notes_[rest].label == 0) NoteLabel(rest);
            rest++;
        }
        if (i == noteOrder_.size()) return;
        const Note note = notes_[noteOrder_[i]];
        chunk_ = nullptr;
        Chunked(*note.chunk);
        BeginBlock();
        marker_ = "[^" + std::to_string(note.label) + "]: ";
        prefix_ = "    ";
        needBlank_ = false;
        numbered_ = note.numbered;
        WriteNodes(*note.chunk, note.begin, note.end);
        numbered_ = false;
        CloseLooseQuote();
        PopItems(0);
        FlushCode();
        if (!marker_.empty()) out_ += marker_ + "\n";
        marker_.clear();
        prefix_.clear();
        needBlank_ = true;
    }
}

MarkdownDocument DocumentWriter::Write() {
    Survey();
    size_t size = 0;
    for (const auto& chunk : flow_.chunks) size += chunk->text.size() + chunk->paragraphs.size() * 4;
    out_.reserve(size + size / 8 + 64);
    WriteFrontMatter();
    WriteBody();
    WriteNotes();
    return std::move(document_);
}

} // namespace

MarkdownDocument ToMarkdown(const Flow& flow, std::string_view pictures) {
    if (!flow.styles) return {};
    return DocumentWriter(flow, pictures).Write();
}

} // namespace rgui::doc
