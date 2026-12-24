// SPDX-License-Identifier: Apache-2.0
#include "doc_testing.h"

#include "common/text_utils.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <unordered_map>
#include <vector>

namespace rgui::test {
namespace {

using namespace rgui::doc;

bool ValidUtf8(std::string_view text) {
    for (size_t at = 0; at < text.size();) {
        uint32_t cp = 0;
        size_t length = 1;
        if (static_cast<unsigned char>(text[at]) >= 0x80 && !RayoMd::Text::DecodeUtf8(text, at, cp, length)) return false;
        at += length;
    }
    return true;
}

bool Finite(float value) { return value - value == 0; }
bool Finite(const Sides& s) { return Finite(s.top) && Finite(s.left) && Finite(s.bottom) && Finite(s.right); }
bool Finite(const Borders& b) {
    for (const Edge* edge : {&b.top, &b.left, &b.bottom, &b.right}) {
        if (!Finite(edge->width) || edge->width < 0) return false;
    }
    return true;
}

struct Checker {
    const Flow& flow;
    const Chunk& chunk;

    bool InText(uint32_t begin, uint32_t end) const { return begin <= end && end <= chunk.text.size(); }
    bool GoodText(uint32_t begin, uint32_t end) const { return InText(begin, end) && ValidUtf8(chunk.Text(begin, end)); }

    const char* CheckParagraph(const Paragraph& p) const {
        if (!GoodText(p.textBegin, p.textEnd)) return "a paragraph's text";
        if (p.runBegin > p.runEnd || p.runEnd > chunk.runs.size()) return "a paragraph's runs";
        if (p.style >= flow.styles->paragraphs.size()) return "a paragraph's style";
        uint32_t at = p.textBegin;
        for (uint32_t r = p.runBegin; r < p.runEnd; r++) {
            const Run& run = chunk.runs[r];
            if (run.begin != at || run.end <= run.begin || run.end > p.textEnd) return "runs do not cover their paragraph";
            at = run.end;
            if (run.style >= flow.styles->chars.size()) return "a run's style";
            if (run.link != kNone && run.link >= chunk.links.size()) return "a run's link";
            const std::string_view text = chunk.Text(run.begin, run.end);
            if (!ValidUtf8(text)) return "a run cuts a character";
            if ((run.kind == Run::Kind::Object) != (run.object != kNone)) return "a run's object";
            switch (run.kind) {
            case Run::Kind::Text:
                if (std::any_of(text.begin(), text.end(), [](char c) { return c >= 0 && c < 0x20; })) return "a control in text";
                break;
            case Run::Kind::Tab:
                if (text != "\t") return "a tab's text";
                break;
            case Run::Kind::Break:
                if (text != "\n") return "a line break's text";
                break;
            case Run::Kind::Object:
                if (text != kObject || run.object >= chunk.objects.size()) return "an object's text or index";
                break;
            }
        }
        if (at != p.textEnd) return "runs end before their paragraph";
        if (p.pieceBegin > p.pieceEnd || p.pieceEnd > chunk.pieces.size()) return "a paragraph's pieces";
        for (uint32_t i = p.pieceBegin; i < p.pieceEnd; i++) {
            const Piece& piece = chunk.pieces[i];
            if (piece.begin < (i > p.pieceBegin ? chunk.pieces[i - 1].end : p.textBegin) || piece.end < piece.begin ||
                piece.end > p.textEnd || piece.sourceEnd < piece.source) {
                return "a piece of the source";
            }
            if (piece.copied && piece.end - piece.begin != piece.sourceEnd - piece.source) return "a copied piece's length";
        }
        if (p.list != kNone) {
            const std::vector<ListDefinition>& lists = chunk.lists.empty() ? flow.lists : chunk.lists;
            if (p.list >= lists.size() || p.listLevel >= lists[p.list].levels.size()) return "a paragraph's list";
        } else if (p.item) {
            return "an item without a list";
        }
        return nullptr;
    }

    // Nodes nest, and each entry of the arrays has one.
    const char* CheckNodes() const {
        std::vector<uint32_t> open;
        std::vector<bool> seen[5] = {std::vector<bool>(chunk.paragraphs.size()), std::vector<bool>(chunk.boxes.size()),
                                     std::vector<bool>(chunk.tables.size()), std::vector<bool>(chunk.rows.size()),
                                     std::vector<bool>(chunk.cells.size())};
        std::vector<uint32_t> columns;   // the next free column of the open rows
        for (uint32_t i = 0; i < chunk.nodes.size(); i++) {
            const Node& node = chunk.nodes[i];
            while (!open.empty() && chunk.nodes[open.back()].end <= i) {
                if (chunk.nodes[open.back()].kind == Node::Kind::Row) columns.pop_back();
                open.pop_back();
            }
            if (node.end <= i || node.end > (open.empty() ? chunk.nodes.size() : chunk.nodes[open.back()].end)) return "a node's end";
            const bool leaf = node.kind == Node::Kind::Paragraph || node.kind == Node::Kind::PageBreak;
            if (leaf && node.end != i + 1) return "content in a paragraph";
            const Node* parent = open.empty() ? nullptr : &chunk.nodes[open.back()];
            if ((node.kind == Node::Kind::Row) != (parent && parent->kind == Node::Kind::Table)) return "a row's place";
            if ((node.kind == Node::Kind::Cell) != (parent && parent->kind == Node::Kind::Row)) return "a cell's place";
            if (node.kind != Node::Kind::PageBreak) {
                std::vector<bool>& of = seen[static_cast<size_t>(node.kind)];
                if (node.index >= of.size() || of[node.index]) return "a node's index";
                of[node.index] = true;
            }
            if (node.kind == Node::Kind::Cell) {
                const Cell& cell = chunk.cells[node.index];
                const Node& table = chunk.nodes[open[open.size() - 2]];
                if (cell.span == 0 || cell.rows == 0 || cell.column < columns.back() ||
                    uint64_t(cell.column) + cell.span > chunk.tables[table.index].columns.size()) {
                    return "a cell's columns";
                }
                columns.back() = cell.column + cell.span;
                if (!Finite(cell.padding) || !Finite(cell.borders) || cell.valign > 2) return "a cell's numbers";
            }
            if (node.kind == Node::Kind::Row) columns.push_back(0);
            if (!leaf) open.push_back(i);
        }
        for (const std::vector<bool>& of : seen) {
            if (std::find(of.begin(), of.end(), false) != of.end()) return "an entry no node names";
        }
        return nullptr;
    }

    const char* Check() const {
        if (chunk.text.size() > 0xFFFFFFFFu) return "too much text";
        for (const Paragraph& p : chunk.paragraphs) {
            if (const char* problem = CheckParagraph(p)) return problem;
        }
        if (const char* problem = CheckNodes()) return problem;
        for (const Object& object : chunk.objects) {
            if (!GoodText(object.textBegin, object.textEnd)) return "an object's text";
            if (object.media != kNone && object.media >= flow.media.size()) return "an object's media";
            for (const float value : {object.width, object.height, object.percent}) {
                if (!Finite(value) || value < 0) return "an object's size";
            }
            if (!Finite(object.drop) || !Finite(object.left) || !Finite(object.right)) return "an object's place";
        }
        for (const Box& box : chunk.boxes) {
            if (!Finite(box.margin) || !Finite(box.padding) || !Finite(box.borders)) return "a box's numbers";
        }
        for (const Table& table : chunk.tables) {
            if (!Finite(table.indent) || !Finite(table.before) || !Finite(table.after)) return "a table's numbers";
            if (!std::all_of(table.columns.begin(), table.columns.end(), [](float w) { return Finite(w) && w >= 0; })) return "a column's width";
        }
        for (const Row& row : chunk.rows) {
            if (!Finite(row.height) || row.height < 0) return "a row's height";
        }
        for (const Link& link : chunk.links) {
            if (!GoodText(link.begin, link.end)) return "a link's address";
        }
        for (const Anchor& anchor : chunk.anchors) {
            if (!GoodText(anchor.begin, anchor.end)) return "an anchor's name";
            if (anchor.paragraph >= std::max<size_t>(chunk.paragraphs.size(), 1)) return "an anchor's paragraph";
        }
        for (const ListDefinition& list : chunk.lists) {
            for (const ListLevel& level : list.levels) {
                if ((level.style >= flow.styles->chars.size() && level.style != kMarkStyle) || !Finite(level.indent)) return "a list's level";
            }
        }
        return nullptr;
    }
};

struct Dumper {
    const Flow& flow;
    std::string out;
    size_t paragraphs = 0;   // before the chunk
    uint32_t counters = 0;
    std::unordered_map<uint32_t, uint32_t> numbers;   // counters in the sheet's order: a chunk's own, or the flow's
    std::string anchors;     // the sheet's, put after its blocks: they do not tell where chunks end

    __attribute__((format(printf, 2, 3))) void Add(const char* format, ...) {
        char buffer[512];
        va_list arguments;
        va_start(arguments, format);
        const int length = std::vsnprintf(buffer, sizeof buffer, format, arguments);
        va_end(arguments);
        out.append(buffer, static_cast<size_t>(std::min<int>(length, sizeof buffer - 1)));
    }
    void AddText(std::string_view text) {
        out += '"';
        out += text;
        out += '"';
    }
    void AddSides(const char* name, const Sides& s) { Add(" %s=%g,%g,%g,%g", name, s.top, s.left, s.bottom, s.right); }
    void AddBorders(const Borders& b) {
        for (const Edge* e : {&b.top, &b.left, &b.bottom, &b.right}) Add(" %g:%08x", e->width, e->color);
    }
    void AddChar(uint16_t index) {
        const CharStyle& s = flow.styles->chars[index];
        Add("[%s %g %d%d%d%d%d%d%d %08x %08x]", flow.styles->families[s.family].c_str(), s.size, s.script, s.bold, s.italic, s.underline,
            s.strike, s.code, s.mark, s.color, s.fill);
    }
    void AddParagraphStyle(uint16_t index) {
        const ParagraphStyle& s = flow.styles->paragraphs[index];
        Add("[%d.%d al%d %d:%g %d%d%d%d%d %g,%g,%g,%g,%g ", int(s.role), s.level, int(s.align), int(s.rule), s.line, s.keepNext,
            s.keepLines, s.widowControl, s.breakBefore, s.preserve, s.left, s.right, s.first, s.before, s.after);
        for (const TabStop& tab : flow.styles->tabs[s.tabs]) Add("t%g:%d ", tab.at, int(tab.kind));
        AddChar(s.mark);
        out += ']';
    }

    // `joined`: the first box goes on from the chunk before.
    void AddChunk(const Chunk& chunk, size_t markup, bool joined = false) {
        if (!chunk.lists.empty()) numbers.clear();
        std::vector<uint32_t> open;
        for (uint32_t i = 0; i < chunk.nodes.size(); i++) {
            const Node& node = chunk.nodes[i];
            while (!open.empty() && chunk.nodes[open.back()].end <= i) open.pop_back();
            if (node.end > i + 1) open.push_back(i);
            if (joined && i == 0 && node.kind == Node::Kind::Box) continue;
            out.append(open.size() - (node.end > i + 1 ? 1 : 0), ' ');
            switch (node.kind) {
            case Node::Kind::PageBreak: out += "break"; break;
            case Node::Kind::Box: {
                const Box& b = chunk.boxes[node.index];
                Add("box %d a%d %d%d %08x", int(b.role), b.alert, b.keepNext, b.keepTogether, b.fill);
                AddSides("m", b.margin);
                AddSides("p", b.padding);
                AddBorders(b.borders);
                break;
            }
            case Node::Kind::Table: {
                const Table& t = chunk.tables[node.index];
                Add("table %g %g %g %d %d", t.indent, t.before, t.after, t.automatic, int(t.align));
                for (const float width : t.columns) Add(" %g", width);
                break;
            }
            case Node::Kind::Row: {
                const Row& r = chunk.rows[node.index];
                Add("row %d %d %g", r.header, r.whole, r.height);
                break;
            }
            case Node::Kind::Cell: {
                const Cell& c = chunk.cells[node.index];
                Add("cell %u+%u %d %u %08x v%d", c.column, c.span, c.merged, c.rows, c.fill, c.valign);
                AddSides("p", c.padding);
                AddBorders(c.borders);
                break;
            }
            case Node::Kind::Paragraph: AddParagraph(chunk, chunk.paragraphs[node.index], markup); break;
            }
            out += '\n';
        }
        for (const Anchor& anchor : chunk.anchors) {
            anchors += "anchor " + std::to_string(paragraphs + anchor.paragraph) + ' ';
            anchors += chunk.Text(anchor.begin, anchor.end);
            anchors += '\n';
        }
        paragraphs += chunk.paragraphs.size();
    }
    void EndSheet() {
        out += anchors;
        anchors.clear();
        paragraphs = 0;
        counters = 0;
        numbers.clear();
    }

    void AddParagraph(const Chunk& chunk, const Paragraph& p, size_t markup) {
        Add("p @%u ", static_cast<unsigned>(markup + p.markup));
        AddParagraphStyle(p.style);
        if (p.list != kNone) {
            const ListDefinition& list = (chunk.lists.empty() ? flow.lists : chunk.lists)[p.list];
            const ListLevel& level = list.levels[p.listLevel];
            const auto counted = numbers.emplace(list.counter, counters);
            counters += counted.second;
            const uint32_t counter = counted.first->second;
            Add(" list c%u r%d l%d i%d t%d o%d s%d f%d %g ", counter, list.restart[std::min<int>(p.listLevel, 8)], p.listLevel, p.item, p.task,
                level.ordered, level.start, level.format, level.indent);
            AddText(level.text);
            if (level.style != kMarkStyle) AddChar(level.style);
        }
        for (uint32_t r = p.runBegin; r < p.runEnd; r++) {
            const Run& run = chunk.runs[r];
            out += "\n  ";
            if (run.kind == Run::Kind::Text) AddText(chunk.Text(run.begin, run.end));
            else Add("kind%d", int(run.kind));
            AddChar(run.style);
            if (run.link != kNone) {
                out += " -> ";
                AddText(chunk.Text(chunk.links[run.link].begin, chunk.links[run.link].end));
            }
            if (run.object == kNone) continue;
            const Object& o = chunk.objects[run.object];
            Add(" object %d %d %u %g %g %g %g ", int(o.kind), o.display, o.id, o.width, o.height, o.percent, o.drop);
            AddText(chunk.Text(o.textBegin, o.textEnd));
            if (o.media != kNone) {
                const Media& media = flow.media[o.media];
                Add(" %016llx ", static_cast<unsigned long long>(media.key));
                out += media.name;
            }
        }
    }
};

} // namespace

std::string CheckFlow(const Flow& flow) {
    if (!flow.styles || flow.styles->tabs.empty()) return "no styles";
    for (const CharStyle& s : flow.styles->chars) {
        if (s.family >= flow.styles->families.size() || !Finite(s.size) || s.size <= 0) return "a character style";
    }
    for (const ParagraphStyle& s : flow.styles->paragraphs) {
        if (s.tabs >= flow.styles->tabs.size() || s.mark >= flow.styles->chars.size()) return "a paragraph style's index";
        for (const float value : {s.line, s.left, s.right, s.first, s.before, s.after}) {
            if (!Finite(value)) return "a paragraph style's number";
        }
    }
    if (flow.chunkMarkup.size() != flow.chunks.size()) return "where chunks start";
    if (flow.paged ? flow.sections.empty() : flow.sheets.empty()) return "no sections or sheets";
    for (size_t i = 0; i < flow.sheets.size(); i++) {
        if (flow.sheets[i] >= flow.chunks.size() || (i == 0 ? flow.sheets[i] != 0 : flow.sheets[i] <= flow.sheets[i - 1])) return "a sheet's chunk";
    }
    for (const Section& section : flow.sections) {
        if (section.chunk > flow.chunks.size()) return "a section's chunk";
        for (const uint32_t band : {section.header, section.footer}) {
            if (band != kNone && band >= flow.bands.size()) return "a section's header or footer";
        }
    }
    const auto check = [&](const std::shared_ptr<const Chunk>& chunk) -> const char* {
        return chunk ? Checker{flow, *chunk}.Check() : "no chunk";
    };
    size_t sheet = 0;
    for (size_t i = 0; i < flow.chunks.size(); i++) {
        if (const char* problem = check(flow.chunks[i])) return "chunk " + std::to_string(i) + ": " + problem;
        while (sheet < flow.sheets.size() && flow.sheets[sheet] < i) sheet++;
        const bool first = i == 0 || (sheet < flow.sheets.size() && flow.sheets[sheet] == i);
        if (!first && flow.chunkMarkup[i] != flow.chunkMarkup[i - 1] + flow.chunks[i - 1]->markup) return "chunks do not follow each other";
        for (const Paragraph& p : flow.chunks[i]->paragraphs) {
            if (p.markup > flow.chunks[i]->markup) return "where a paragraph's markup is";
        }
    }
    for (const auto& band : flow.bands) {
        if (const char* problem = check(band)) return std::string("band: ") + problem;
    }
    for (const auto& note : flow.notes) {
        if (const char* problem = check(note.second)) return "note " + std::to_string(note.first) + ": " + problem;
    }
    return {};
}

std::string DumpFlow(const Flow& flow) {
    Dumper dumper{flow, {}, 0, 0, {}, {}};
    dumper.AddText(flow.title);
    dumper.Add(" paged%d %08x tab%g\n", flow.paged, flow.background, flow.styles->defaultTab);
    size_t sheet = 0;
    for (size_t i = 0; i < flow.chunks.size(); i++) {
        if (sheet < flow.sheets.size() && flow.sheets[sheet] == i) {
            dumper.EndSheet();
            dumper.Add("sheet %u\n", static_cast<unsigned>(sheet++));
        }
        dumper.AddChunk(*flow.chunks[i], flow.chunkMarkup[i], i > 0 && flow.chunks[i - 1]->joins);
    }
    dumper.EndSheet();
    std::vector<uint32_t> ids;
    for (const auto& note : flow.notes) ids.push_back(note.first);
    std::sort(ids.begin(), ids.end());
    for (const uint32_t id : ids) {
        dumper.Add("note %u\n", id);
        dumper.AddChunk(*flow.notes.at(id), 0);
        dumper.EndSheet();
    }
    for (const auto& band : flow.bands) {
        dumper.out += "band\n";
        dumper.AddChunk(*band, 0);
        dumper.EndSheet();
    }
    for (const EmbeddedFont& font : flow.fonts) {
        dumper.Add("font %d%d %016llx ", font.bold, font.italic, static_cast<unsigned long long>(font.key));
        dumper.out += font.family + '\n';
    }
    return std::move(dumper.out);
}

std::string WithOrientation(const std::string& jpeg, int orientation) {
    // Big-endian TIFF: one directory of one entry, tag 0x0112, a short.
    std::string exif("\xFF\xE1\x00\x22" "Exif\0\0" "MM\0*\0\0\0\x08" "\0\x01" "\x01\x12\0\x03\0\0\0\x01\0?\0\0" "\0\0\0\0", 36);
    exif[exif.size() - 7] = static_cast<char>(orientation);
    return jpeg.substr(0, 2) + exif + jpeg.substr(2);
}

} // namespace rgui::test
