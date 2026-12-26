// SPDX-License-Identifier: Apache-2.0
#include "doc/docx_reader.h"

#include "common/text_utils.h"
#include "doc/docx_styles.h"
#include "doc/formula.h"
#include "doc/hash.h"
#include "doc/xml.h"
#include "text/unicode.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <unordered_map>
#include <utility>

namespace rgui::doc {
namespace {

constexpr size_t kNpos = std::string_view::npos;
constexpr float kEmuPerPoint = 12700.0f;
constexpr uint32_t kMaxColumns = 63;        // Word's
constexpr size_t kMaxFields = 64;
constexpr size_t kMaxNested = 64;           // tables in cells, and what is read of a paragraph inside one

float Points(std::string_view twips) { return static_cast<float>(ToInt(twips)) / 20.0f; }

struct Relationship {
    std::string target;        // a part's name, or an address
    bool external = false;
    bool operator==(const Relationship& o) const { return external == o.external && target == o.target; }
};
using Relationships = std::unordered_map<std::string, Relationship>;

// "word/document.xml" gives "word/_rels/document.xml.rels".
std::string RelationshipsPart(std::string_view part) {
    const size_t slash = part.rfind('/');
    const size_t name = slash == kNpos ? 0 : slash + 1;
    std::string out(part.substr(0, name));
    out += "_rels/";
    out += part.substr(name);
    out += ".rels";
    return out;
}

// Of `part`; `types` gets the target of the first of each type, by the last word of the type's address.
Relationships ReadRelationships(std::string_view xml, std::string_view part, std::map<std::string, std::string>& types) {
    Relationships out;
    XmlReader reader(xml);
    if (!reader.ToStart()) return out;
    ForEachChild(reader, [&] {
        if (reader.LocalName() != "Relationship" || out.size() >= 1u << 20) return;
        Relationship relationship;
        relationship.external = reader.Attribute("TargetMode") == "External";
        relationship.target = Decoded(reader.Attribute("Target"));
        if (!relationship.external) relationship.target = ResolvePart(part, relationship.target);
        const std::string_view type = reader.Attribute("Type");
        types.emplace(std::string(type.substr(type.rfind('/') + 1)), relationship.target);
        out.emplace(Decoded(reader.Attribute("Id")), std::move(relationship));
    });
    return out;
}

// A run's properties once resolved.
struct RunEntry {
    uint16_t style = 0;
    bool caps = false;
    bool hidden = false;
};

// The text properties a paragraph's runs start from, and what each w:rPr markup met gives over them.
struct RunBase {
    RunProps props;
    RunEntry plain;
    std::vector<std::unique_ptr<std::string>> keys;
    std::unordered_map<std::string_view, RunEntry> entries;
};

// What a w:pPr's markup gives.
struct ParagraphEntry {
    uint16_t style = 0;
    uint32_t base = 0;         // Reader::bases
    uint32_t list = kNone;
    uint8_t level = 0;
    uint32_t box = 0;          // equal for paragraphs that share a box, 0 for none
    bool foot = false;
    bool taskStyle = false;    // of a list, but without a marker: a task item, when its text starts with a box
    bool tight = false;        // no space after it, though its style has some
    size_t section = kNpos;    // of its w:sectPr in the markup
    Box shape;
};

// What a w:tcPr's markup gives.
struct CellEntry {
    CellProps props;
    uint32_t span = 1;
    bool continues = false;    // w:vMerge without "restart"
    bool starts = false;
};

} // namespace

// What a reader keeps from read to read.
struct DocxState {
    // A chunk of the last read, with what its markup named outside itself.
    struct Kept {
        std::shared_ptr<const Chunk> chunk;
        size_t begin = 0;
        std::vector<std::pair<std::string, Relationship>> used;
    };
    struct Part {
        std::string name;
        std::shared_ptr<const std::string> xml;
        std::shared_ptr<const std::string> relationshipsXml;
        Relationships relationships;
        std::map<std::string, std::string> types;   // the first target of each type of relationship
    };
    struct KeptNote {
        size_t begin = 0;
        size_t end = 0;
        Kept kept;
    };
    struct NotesPart {
        Part part;
        std::unordered_map<uint32_t, KeptNote> notes;
    };
    struct Band {
        Part part;
        std::shared_ptr<const Chunk> chunk;
    };

    DocxStyles styles;
    std::shared_ptr<const std::string> stylesXml, themeXml, settingsXml, numberingXml;
    std::vector<std::unique_ptr<RunBase>> bases;
    std::vector<std::unique_ptr<std::string>> paragraphKeys;
    std::unordered_map<std::string_view, uint32_t> paragraphIndex;
    std::vector<std::unique_ptr<ParagraphEntry>> paragraphs;
    bool undefinedList = false;                    // a paragraph names a list numbering.xml did not have
    std::unordered_map<std::string, uint32_t> boxKeys;
    std::unordered_map<std::string, uint16_t> styleNames;
    std::map<std::pair<const NamedStyle*, uint32_t>, uint32_t> contexts;   // a table style and which of its parts apply
    std::vector<std::unique_ptr<std::string>> cellKeys;
    std::unordered_map<std::string_view, CellEntry> cells;

    Part body;
    std::vector<Kept> chunks;
    std::shared_ptr<const std::string> lastBody;   // the document part `chunks` were read from
    size_t lastEnd = 0;                            // where its body ends
    NotesPart footnotes, endnotes;
    std::map<std::string, Band> bands;
    std::vector<Media> media;
    std::vector<std::pair<std::string, std::string>> mediaParts;   // of media: a raster picture's part, a vector one's
    std::map<std::pair<std::string, std::string>, uint32_t> mediaIndex;

    void Forget();
    void ReadShared(Package& package);
    bool ReadPart(Package& package, const std::string& name, Part& part);
    uint32_t MediaIndex(const std::string& raster, const std::string& vector);
    void FillMedia(Package& package);
    void ReadSections(Package& package, Flow& flow);
    Section ReadSection(Package& package, size_t at, const Section* before, Flow& flow, std::vector<std::string>& bandNames);
    uint32_t NextBox(const XmlReader& at);
    const CellEntry& CellOf(std::string_view markup);
    std::shared_ptr<const Chunk> ReadBand(Package& package, const std::string& name);
    void ReadNotes(Package& package, const std::string& name, NotesPart& notes, uint32_t firstId, Flow& flow,
                   const std::atomic<bool>* cancel);
    bool ReadBody(const std::atomic<bool>* cancel);
    const ParagraphEntry& EntryOf(std::string_view markup, uint32_t context, const RunProps* tableRun, const ParagraphProps* tableParagraph);
};

namespace {

// Reads blocks of a part into one chunk.
class ChunkReader {
public:
    ChunkReader(DocxState& reader, const DocxState::Part& part, XmlReader& xml, DocxState::Kept& out)
        : r_(reader), part_(part), x_(xml), out_(out), chunk_(new Chunk), c_(*chunk_), begin_(xml.At()) {}

    // Reads the block whose start tag `x_` just read, at the top level of the part.
    void ReadBlock() { Block(top_, nullptr); }
    // Whether the chunk may end here: no field reaches over its end, and no sentence.
    bool AtRest() const { return fields_.empty() && !(entry_ && entry_->tight && (LastDisplay() || DisplayNext())); }
    size_t Size() const { return x_.At() - begin_; }
    // The box the last block is in, 0 for none.
    uint32_t OpenBox() const { return top_.key; }

    std::shared_ptr<const Chunk> Finish(bool joins) {
        CloseBox(top_);
        c_.markup = x_.At() - begin_;
        c_.joins = joins;
        const uint32_t shift = static_cast<uint32_t>(c_.text.size());
        c_.text += aux_;
        for (Object& object : c_.objects) {
            object.textBegin += shift;
            object.textEnd += shift;
        }
        for (Link& link : c_.links) {
            link.begin += shift;
            link.end += shift;
        }
        for (Anchor& anchor : c_.anchors) {
            anchor.begin += shift;
            anchor.end += shift;
            if (anchor.paragraph >= c_.paragraphs.size() && !c_.paragraphs.empty()) {
                anchor.paragraph = static_cast<uint32_t>(c_.paragraphs.size() - 1);
            }
        }
        return chunk_;
    }

private:
    struct BoxState {
        uint32_t node = 0;
        uint32_t key = 0;
    };
    // The table a paragraph is in, as far as its properties depend on it.
    struct TableContext {
        uint32_t id = 0;       // equal contexts, equal ids; 0 outside any
        RunProps run;
        ParagraphProps paragraph;
    };
    struct Field {
        enum class Kind : uint8_t { Other, Page, Pages, Link };
        Kind kind = Kind::Other;
        bool result = false;   // past its separator
        bool shown = false;    // its Page or Pages object is there
        std::string instruction;
        uint32_t link = kNone;
    };

    uint32_t Aux(std::string_view text) {
        const uint32_t at = static_cast<uint32_t>(aux_.size());
        aux_ += text;
        return at;
    }

    const Relationship* Related(std::string_view id) {
        if (id.empty()) return nullptr;
        const std::string key = Decoded(id);
        const auto found = part_.relationships.find(key);
        const Relationship none;
        out_.used.emplace_back(key, found == part_.relationships.end() ? none : found->second);
        return found == part_.relationships.end() ? nullptr : &found->second;
    }

    // ---- nodes ----

    uint32_t AddNode(Node::Kind kind, uint32_t index) {
        c_.nodes.push_back({kind, index, static_cast<uint32_t>(c_.nodes.size() + 1)});
        return static_cast<uint32_t>(c_.nodes.size() - 1);
    }
    void EndNode(uint32_t node) { c_.nodes[node].end = static_cast<uint32_t>(c_.nodes.size()); }

    void CloseBox(BoxState& state) {
        if (state.key != 0) EndNode(state.node);
        state.key = 0;
    }
    void EnterBox(BoxState& state, const ParagraphEntry& entry) {
        if (state.key == entry.box) return;
        CloseBox(state);
        if (entry.box == 0) return;
        c_.boxes.push_back(entry.shape);
        state.node = AddNode(Node::Kind::Box, static_cast<uint32_t>(c_.boxes.size() - 1));
        state.key = entry.box;
    }

    // ---- blocks ----

    void Block(BoxState& state, const TableContext* table) {
        const std::string_view name = x_.Name();
        if (name == "w:p") {
            ReadParagraph(state, table);
        } else if (name == "w:tbl") {
            CloseBox(state);
            if (depth_ < kMaxNested) ReadTable();
        } else if (name == "w:sdt" || name == "w:sdtContent" || name == "w:customXml" || name == "w:ins" || name == "w:moveTo" ||
                   name == "w:smartTag") {
            ForEachChild(x_, [&] { Block(state, table); });
        } else if (name == "w:bookmarkStart") {
            AddAnchor();
        } else if (name == "m:oMathPara") {
            // A formula between paragraphs, as some writers put it.
            const size_t at = x_.TokenAt();
            StartParagraph(state, r_.EntryOf({}, table ? table->id : 0, table ? &table->run : nullptr, table ? &table->paragraph : nullptr), at);
            Formula(true);
            EndParagraph();
        }
    }

    void AddAnchor() {
        const std::string name = Decoded(x_.Attribute("w:name"));
        if (name.empty() || name == "_GoBack") return;
        const uint32_t at = Aux(name);
        c_.anchors.push_back({at, at + static_cast<uint32_t>(name.size()), static_cast<uint32_t>(c_.paragraphs.size() - (inParagraph_ ? 1 : 0))});
    }

    void StartParagraph(BoxState& state, const ParagraphEntry& entry, size_t markupAt) {
        EnterBox(state, entry);
        entry_ = &entry;
        base_ = r_.bases[entry.base].get();
        Paragraph p;
        p.textBegin = p.textEnd = static_cast<uint32_t>(c_.text.size());
        p.runBegin = p.runEnd = static_cast<uint32_t>(c_.runs.size());
        p.pieceBegin = p.pieceEnd = static_cast<uint32_t>(c_.pieces.size());
        p.style = entry.style;
        p.markup = static_cast<uint32_t>(markupAt - begin_);
        if (entry.list != kNone) {
            p.list = entry.list;
            p.listLevel = entry.level;
            p.item = true;
        }
        if (sourced_) {
            p.sourced = true;
            p.source = source_;
            p.sourceEnd = sourceEnd_;
        }
        c_.paragraphs.push_back(p);
        AddNode(Node::Kind::Paragraph, static_cast<uint32_t>(c_.paragraphs.size() - 1));
        inParagraph_ = true;
        breakAfter_ = false;
    }

    void EndParagraph() {
        Paragraph& p = c_.paragraphs.back();
        p.textEnd = static_cast<uint32_t>(c_.text.size());
        p.runEnd = static_cast<uint32_t>(c_.runs.size());
        p.pieceEnd = static_cast<uint32_t>(c_.pieces.size());
        // The engine writes a task's box as the first text of a list paragraph without a marker.
        if (entry_->taskStyle && p.runEnd > p.runBegin && c_.runs[p.runBegin].kind == Run::Kind::Text) {
            const std::string_view text = c_.Text(p);
            p.task = text.substr(0, 3) == "\xE2\x98\x90" || text.substr(0, 3) == "\xE2\x98\x91";
        }
        // A picture that is not there shows its words, which the engine gives no place: they stand for all of it.
        const uint32_t words = p.textBegin + (p.task ? static_cast<uint32_t>(sizeof("\xE2\x98\x90 ") - 1) : 0);
        if (p.sourced && p.source < p.sourceEnd && p.pieceBegin == p.pieceEnd && words < p.textEnd) {
            AddPiece(words, p.textEnd, p.source, p.sourceEnd, false);
            p.pieceEnd++;
        }
        inParagraph_ = false;
    }

    static bool Display(const Chunk& c, const Run& run) {
        return run.object != kNone && c.objects[run.object].kind == ObjectKind::Formula && c.objects[run.object].display;
    }
    // Whether the last paragraph ends with a display formula.
    bool LastDisplay() const {
        return !c_.paragraphs.empty() && c_.paragraphs.back().runEnd > c_.paragraphs.back().runBegin && Display(c_, c_.runs[c_.paragraphs.back().runEnd - 1]);
    }
    // Whether the next block is a paragraph that begins with one.
    bool DisplayNext() const {
        XmlReader next = x_;
        if (!next.ToStart() || next.Name() != "w:p") return false;
        while (next.ToStart()) {
            if (next.Name() == "m:oMathPara") return true;
            if (next.Name() != "w:pPr" && next.Name() != "w:src" && next.Name() != "w:bookmarkStart" && next.Name() != "w:bookmarkEnd") return false;
            if (!next.Skip()) return false;
        }
        return false;
    }

    // RayoMD sets a display formula in the middle of a sentence as Word does, in a paragraph of its own between those
    // of the text before and after it, without the space their style has after a paragraph: here they are one again,
    // the formula on a line of its own in it. The paragraph just read, behind such a one, joins it.
    void JoinSentence() {
        const size_t count = c_.paragraphs.size(), nodes = c_.nodes.size();
        if (count < 2 || nodes < 2 || c_.nodes[nodes - 2].kind != Node::Kind::Paragraph || c_.nodes[nodes - 2].index != count - 2) return;
        Paragraph& first = c_.paragraphs[count - 2];
        const Paragraph& next = c_.paragraphs[count - 1];
        if (next.item || next.task || next.runBegin == next.runEnd || first.runBegin == first.runEnd) return;
        const bool formula = next.runEnd - next.runBegin == 1 && Display(c_, c_.runs[next.runBegin]);
        if (formula == Display(c_, c_.runs[first.runEnd - 1])) return;
        ParagraphStyle style = r_.styles.Table().paragraphs[first.style];
        const ParagraphStyle& last = r_.styles.Table().paragraphs[next.style];
        if (style.name != last.name || last.before != 0) return;
        style.after = last.after;
        style.keepNext = last.keepNext;
        first.style = r_.styles.ParagraphIndex(style);
        first.textEnd = next.textEnd;
        first.runEnd = next.runEnd;
        first.pieceEnd = next.pieceEnd;
        for (size_t i = c_.anchors.size(); i-- > 0 && c_.anchors[i].paragraph == count - 1;) c_.anchors[i].paragraph--;
        c_.paragraphs.pop_back();
        c_.nodes.pop_back();
    }

    // Ends the paragraph at a page break in it; one without anything before the break goes.
    void EndAtBreak() {
        const bool empty = c_.paragraphs.back().runBegin == c_.runs.size();
        EndParagraph();
        if (empty) {
            c_.paragraphs.pop_back();
            c_.nodes.pop_back();
        }
        AddNode(Node::Kind::PageBreak, 0);
        breakAfter_ = false;
    }
    // Before anything is added: what follows a page break is a paragraph of its own.
    void EnsureParagraph() {
        if (!breakAfter_) return;
        Paragraph p = c_.paragraphs.back();
        if (p.runBegin != c_.runs.size()) p.item = false;
        EndAtBreak();
        p.textBegin = static_cast<uint32_t>(c_.text.size());
        p.runBegin = static_cast<uint32_t>(c_.runs.size());
        p.pieceBegin = static_cast<uint32_t>(c_.pieces.size());
        c_.paragraphs.push_back(p);
        AddNode(Node::Kind::Paragraph, static_cast<uint32_t>(c_.paragraphs.size() - 1));
        inParagraph_ = true;
    }

    void ReadParagraph(BoxState& state, const TableContext* table) {
        const size_t markupAt = x_.TokenAt();
        sourced_ = x_.HasAttribute("s") && x_.HasAttribute("e");
        if (sourced_) {
            source_ = static_cast<uint32_t>(ToInt(x_.Attribute("s")));
            sourceEnd_ = static_cast<uint32_t>(ToInt(x_.Attribute("e")));
        }
        const uint32_t context = table ? table->id : 0;
        const RunProps* const run = table ? &table->run : nullptr;
        const ParagraphProps* const paragraph = table ? &table->paragraph : nullptr;
        const size_t depth = x_.Depth();
        XmlReader::Token token = x_.Next();
        while (token == XmlReader::Token::Text) token = x_.Next();
        const ParagraphEntry* entry;
        size_t sectionAt = kNpos;
        if (token == XmlReader::Token::Start && x_.Name() == "w:pPr") {
            const size_t from = x_.TokenAt();
            x_.Skip();
            entry = &r_.EntryOf(Markup(from), context, run, paragraph);
            if (entry->section != kNpos) sectionAt = from + entry->section;
            token = x_.Next();
        } else {
            entry = &r_.EntryOf({}, context, run, paragraph);
        }
        std::vector<std::pair<size_t, size_t>> textBoxes;
        std::vector<std::pair<size_t, size_t>>* const outer = textBoxes_;
        textBoxes_ = &textBoxes;
        const ParagraphEntry* const before = entry_;
        StartParagraph(state, *entry, markupAt);
        for (;; token = x_.Next()) {
            if (token == XmlReader::Token::Start) {
                Inline(kNone);
                while (x_.Depth() > depth) {
                    if (!x_.Skip()) break;
                }
            } else if (token != XmlReader::Token::Text) {
                break;   // its end tag, or an error, after which every Next gives one
            }
        }
        if (breakAfter_) {
            EndAtBreak();   // the next block starts the page
        } else {
            EndParagraph();
            if (before && before->tight) JoinSentence();
        }
        if (sectionAt != kNpos && &state == &top_) {
            CloseBox(state);
            c_.sectionEnds.push_back({static_cast<uint32_t>(c_.nodes.size() - 1), static_cast<uint32_t>(sectionAt - begin_)});
        }
        textBoxes_ = outer;
        // The text of the text boxes anchored in it, as paragraphs after it.
        if (!textBoxes.empty() && depth_ < kMaxNested) {
            depth_++;
            for (const auto& box : textBoxes) {
                const XmlReader resume = x_;
                x_ = XmlReader(std::string_view(*part_.xml).substr(0, box.second), box.first);
                while (x_.ToStart()) {
                    Block(state, table);
                    while (x_.Depth() > 0) {
                        if (!x_.Skip()) break;
                    }
                }
                x_ = resume;
            }
            depth_--;
        }
    }

    std::string_view Markup(size_t from) const { return std::string_view(*part_.xml).substr(from, x_.At() - from); }

    // ---- inside a paragraph ----

    // One child of a w:p, or of an element around some of its runs.
    void Inline(uint32_t link) {
        const std::string_view name = x_.Name();
        if (name == "w:r") {
            ReadRun(link);
        } else if (name == "w:hyperlink") {
            uint32_t target = kNone;
            if (const Relationship* const relationship = Related(x_.Attribute("r:id"))) {
                std::string address = relationship->target;
                if (x_.HasAttribute("w:anchor")) address += "#" + Decoded(x_.Attribute("w:anchor"));
                target = AddLink(address);
            } else if (x_.HasAttribute("w:anchor")) {
                target = AddLink("#" + Decoded(x_.Attribute("w:anchor")));
            }
            ForEachChild(x_, [&] { Inline(target != kNone ? target : link); });
        } else if (name == "w:src") {
            mark_ = true;
            markBegin_ = static_cast<uint32_t>(ToInt(x_.Attribute("s")));
            markEnd_ = static_cast<uint32_t>(ToInt(x_.Attribute("e")));
        } else if (name == "w:bookmarkStart") {
            AddAnchor();
        } else if (name == "m:oMathPara") {
            Formula(true);
        } else if (name == "m:oMath") {
            Formula(false);
        } else if (name == "w:fldSimple") {
            Field field;
            field.instruction = Decoded(x_.Attribute("w:instr"));
            StartResult(field);
            if (fields_.size() < kMaxFields) {
                fields_.push_back(std::move(field));
                ForEachChild(x_, [&] { Inline(link); });
                fields_.pop_back();
            }
        } else if (name == "w:ins" || name == "w:moveTo" || name == "w:smartTag" || name == "w:sdt" || name == "w:sdtContent" ||
                   name == "w:customXml" || name == "w:dir" || name == "w:bdo") {
            ForEachChild(x_, [&] { Inline(link); });
        }
    }

    uint32_t AddLink(std::string_view target) {
        if (target.empty() || target == "#") return kNone;
        const uint32_t at = Aux(target);
        c_.links.push_back({at, at + static_cast<uint32_t>(target.size())});
        return static_cast<uint32_t>(c_.links.size() - 1);
    }

    const RunEntry& RunOf(std::string_view markup) {
        const auto found = base_->entries.find(markup);
        if (found != base_->entries.end()) return found->second;
        RunProps props = base_->props;
        XmlReader xml(markup);
        if (xml.ToStart()) r_.styles.ReadRun(xml, props);
        base_->keys.emplace_back(new std::string(markup));
        return base_->entries.emplace(*base_->keys.back(), RunEntry{r_.styles.CharIndex(props), props.caps, props.hidden}).first->second;
    }

    void ReadRun(uint32_t link) {
        const RunEntry* run = &base_->plain;
        ForEachChild(x_, [&] {
            const std::string_view name = x_.Name();
            if (name == "w:t") {
                ReadText(*run, link);
            } else if (name == "w:rPr") {
                const size_t from = x_.TokenAt();
                x_.Skip();
                run = &RunOf(Markup(from));
            } else {
                RunContent(*run, link, name);
            }
        });
        mark_ = false;
    }

    // A field whose result is not to be shown as text: its own object is.
    bool InPageField() const {
        for (const Field& field : fields_) {
            if (field.kind == Field::Kind::Page || field.kind == Field::Kind::Pages) return true;
        }
        return false;
    }
    bool InInstruction() const { return !fields_.empty() && !fields_.back().result; }
    uint32_t LinkOf(uint32_t link) const {
        for (size_t i = fields_.size(); i-- > 0;) {
            if (fields_[i].link != kNone) return fields_[i].link;
        }
        return link;
    }

    void ReadText(const RunEntry& run, uint32_t link) {
        const bool keep = x_.Attribute("xml:space") == "preserve";
        const bool copied = x_.HasAttribute("s"), one = x_.HasAttribute("e");
        const uint32_t source = static_cast<uint32_t>(ToInt(x_.Attribute("s"))), sourceEnd = static_cast<uint32_t>(ToInt(x_.Attribute("e")));
        const size_t depth = x_.Depth();
        const bool shown = !run.hidden && !InPageField() && !InInstruction();
        if (shown) EnsureParagraph();
        const uint32_t begin = static_cast<uint32_t>(c_.text.size());
        for (;;) {
            const XmlReader::Token token = x_.Next();
            if (token == XmlReader::Token::Text) {
                if (!shown) {
                    if (InPageField()) ShowPage(run, link);
                    continue;
                }
                if (x_.Cdata()) c_.text += x_.Text();
                else AppendDecoded(c_.text, x_.Text());
            } else if (token != XmlReader::Token::Start) {
                break;
            }
            while (x_.Depth() > depth) {
                if (!x_.Skip()) break;
            }
        }
        if (!shown) return;
        if (!keep) Trim(begin);
        for (size_t i = begin; i < c_.text.size(); i++) {
            // Line ends in text are spaces; a tab character is not a tab.
            if (static_cast<unsigned char>(c_.text[i]) < 0x20) c_.text[i] = ' ';
        }
        if (run.caps) Capitals(begin);
        const uint32_t end = static_cast<uint32_t>(c_.text.size());
        if (end == begin) return;
        AddRun(Run::Kind::Text, begin, end, run.style, LinkOf(link), kNone);
        if (copied && !run.caps) {
            AddPiece(begin, end, source, one ? sourceEnd : source + (end - begin), !one);
        }
    }

    void Trim(uint32_t begin) {
        size_t from = begin;
        while (from < c_.text.size() && (c_.text[from] == ' ' || c_.text[from] == '\n' || c_.text[from] == '\t' || c_.text[from] == '\r')) from++;
        c_.text.erase(begin, from - begin);
        while (c_.text.size() > begin && (c_.text.back() == ' ' || c_.text.back() == '\n' || c_.text.back() == '\t' || c_.text.back() == '\r')) {
            c_.text.pop_back();
        }
    }

    void Capitals(uint32_t begin) {
        std::string upper;
        for (size_t i = begin; i < c_.text.size();) {
            uint32_t cp = static_cast<unsigned char>(c_.text[i]);
            size_t length = 1;
            if (cp >= 0x80 && !RayoMd::Text::DecodeUtf8(c_.text, i, cp, length)) cp = 0xFFFD;
            AppendUtf8(upper, text::ToUpper(cp));
            i += length;
        }
        c_.text.replace(begin, std::string::npos, upper);
    }

    void AddPiece(uint32_t begin, uint32_t end, uint32_t source, uint32_t sourceEnd, bool copied) {
        if (copied && c_.pieces.size() > c_.paragraphs.back().pieceBegin) {
            Piece& last = c_.pieces.back();
            if (last.copied && last.end == begin && last.sourceEnd == source) {
                last.end = end;
                last.sourceEnd = sourceEnd;
                return;
            }
        }
        c_.pieces.push_back({begin, end, source, sourceEnd, copied});
    }

    void AddRun(Run::Kind kind, uint32_t begin, uint32_t end, uint16_t style, uint32_t link, uint32_t object) {
        if (kind == Run::Kind::Text && c_.runs.size() > c_.paragraphs.back().runBegin) {
            Run& last = c_.runs.back();
            if (last.kind == kind && last.style == style && last.link == link && last.end == begin) {
                last.end = end;
                return;
            }
        }
        Run run;
        run.begin = begin;
        run.end = end;
        run.style = style;
        run.kind = kind;
        run.link = link;
        run.object = object;
        c_.runs.push_back(run);
    }

    // A tab, a line break or an object: one character of text, from the source of its own attributes or
    // of the w:src before it.
    void AddOne(Run::Kind kind, std::string_view text, uint16_t style, uint32_t link, uint32_t object) {
        EnsureParagraph();
        const uint32_t begin = static_cast<uint32_t>(c_.text.size());
        c_.text += text;
        const uint32_t end = static_cast<uint32_t>(c_.text.size());
        AddRun(kind, begin, end, style, LinkOf(link), object);
        if (kind != Run::Kind::Object && x_.HasAttribute("s") && x_.HasAttribute("e")) {
            AddPiece(begin, end, static_cast<uint32_t>(ToInt(x_.Attribute("s"))), static_cast<uint32_t>(ToInt(x_.Attribute("e"))), false);
        } else if (mark_) {
            AddPiece(begin, end, markBegin_, markEnd_, false);
            mark_ = false;
        }
    }

    void AddObject(const Object& object, uint16_t style, uint32_t link) {
        c_.objects.push_back(object);
        AddOne(Run::Kind::Object, std::string_view(kObject, kObjectBytes), style, link, static_cast<uint32_t>(c_.objects.size() - 1));
    }

    // The number a PAGE or NUMPAGES field stands for, once a field, where its result was.
    void ShowPage(const RunEntry& run, uint32_t link) {
        for (Field& field : fields_) {
            if (field.shown || !field.result || (field.kind != Field::Kind::Page && field.kind != Field::Kind::Pages)) continue;
            field.shown = true;
            Object object;
            object.kind = field.kind == Field::Kind::Page ? ObjectKind::Page : ObjectKind::Pages;
            AddObject(object, run.style, link);
        }
    }

    void StartResult(Field& field) {
        field.result = true;
        const std::string_view text = field.instruction;
        size_t at = 0;
        while (at < text.size() && text[at] == ' ') at++;
        size_t end = at;
        while (end < text.size() && text[end] != ' ' && text[end] != '\\') end++;
        const std::string_view word = text.substr(at, end - at);
        if (word == "PAGE") field.kind = Field::Kind::Page;
        else if (word == "NUMPAGES" || word == "SECTIONPAGES") field.kind = Field::Kind::Pages;
        else if (word == "HYPERLINK") {
            std::string address;
            bool local = false;
            for (size_t i = end; i < text.size(); i++) {
                if (text[i] == '\\' && i + 1 < text.size()) {
                    local = text[i + 1] == 'l';
                    i++;
                } else if (text[i] == '"') {
                    const size_t close = std::min(text.find('"', i + 1), text.size());
                    const std::string_view quoted = text.substr(i + 1, close - i - 1);
                    if (local) address += "#";
                    if (local || address.empty()) address += quoted;
                    local = false;
                    i = close;
                }
            }
            field.link = AddLink(address);
        }
    }

    void RunContent(const RunEntry& run, uint32_t link, std::string_view name) {
        if (name == "w:tab") {
            if (!Silent(run)) AddOne(Run::Kind::Tab, "\t", run.style, link, kNone);
        } else if (name == "w:br" || name == "w:cr") {
            const std::string_view type = x_.Attribute("w:type");
            if (Silent(run)) return;
            if (type == "page" || type == "column") {
                EnsureParagraph();
                breakAfter_ = depth_ == 0;
            } else {
                AddOne(Run::Kind::Break, "\n", run.style, link, kNone);
            }
        } else if (name == "w:noBreakHyphen") {
            AddCharacter(run, link, "\xE2\x80\x91");
        } else if (name == "w:softHyphen") {
            AddCharacter(run, link, "\xC2\xAD");
        } else if (name == "w:sym") {
            uint32_t code = 0;
            for (const char c : x_.Attribute("w:char").substr(0, 4)) {
                code = code << 4 | static_cast<uint32_t>(c <= '9' ? c - '0' : (c | 32) - 'a' + 10) % 16;
            }
            std::string text;
            AppendUtf8(text, code >= 0xF000 && code < 0xF100 ? 0x2022 : code ? code : 0x2022);
            AddCharacter(run, link, text);
        } else if (name == "w:footnoteReference" || name == "w:endnoteReference") {
            if (Silent(run)) return;
            Object object;
            object.kind = ObjectKind::NoteMark;
            object.id = static_cast<uint32_t>(std::max(0, ToInt(x_.Attribute("w:id")))) % kEndnotes + (name == "w:endnoteReference" ? kEndnotes : 0);
            AddObject(object, run.style, link);
        } else if (name == "w:footnoteRef" || name == "w:endnoteRef") {
            Object object;
            object.kind = ObjectKind::NoteNumber;
            AddObject(object, run.style, link);
        } else if (name == "w:drawing" || name == "w:pict" || name == "w:object") {
            Drawing(run, link);
        } else if (name == "mc:AlternateContent") {
            ForEachChild(x_, [&] {
                if (x_.Name() != "mc:Choice") return;
                ForEachChild(x_, [&] { RunContent(run, link, x_.Name()); });
            });
        } else if (name == "w:fldChar") {
            const std::string_view type = x_.Attribute("w:fldCharType");
            if (type == "begin") {
                if (fields_.size() < kMaxFields) fields_.emplace_back();
            } else if (type == "separate") {
                if (!fields_.empty()) StartResult(fields_.back());
            } else if (type == "end" && !fields_.empty()) {
                if (!fields_.back().result) StartResult(fields_.back());
                ShowPage(run, link);
                fields_.pop_back();
            }
        } else if (name == "w:instrText") {
            const size_t depth = x_.Depth();
            for (;;) {
                const XmlReader::Token token = x_.Next();
                if (token == XmlReader::Token::Text) {
                    if (!fields_.empty() && fields_.back().instruction.size() < 4096) AppendDecoded(fields_.back().instruction, x_.Text());
                } else if (token != XmlReader::Token::Start) {
                    break;
                }
                while (x_.Depth() > depth) {
                    if (!x_.Skip()) break;
                }
            }
        }
    }

    bool Silent(const RunEntry& run) const { return run.hidden || InPageField() || InInstruction(); }

    void AddCharacter(const RunEntry& run, uint32_t link, std::string_view text) {
        if (Silent(run)) return;
        EnsureParagraph();
        const uint32_t begin = static_cast<uint32_t>(c_.text.size());
        c_.text += text;
        AddRun(Run::Kind::Text, begin, static_cast<uint32_t>(c_.text.size()), run.style, LinkOf(link), kNone);
    }

    void Formula(bool display) {
        const size_t from = x_.TokenAt();
        x_.Skip();
        const std::string tex = OmmlToTex(Markup(from));
        if (tex.empty()) return;
        Object object;
        object.kind = ObjectKind::Formula;
        object.display = display;
        object.textBegin = Aux(tex);
        object.textEnd = object.textBegin + static_cast<uint32_t>(tex.size());
        AddObject(object, base_->plain.style, kNone);
    }

    // A w:drawing or w:pict: its pictures, and the text of its text boxes for after the paragraph.
    void Drawing(const RunEntry& run, uint32_t link) {
        Object object;
        const Relationship* picture = nullptr;
        const Relationship* vector = nullptr;
        std::string alt;
        const size_t depth = x_.Depth();
        const auto add = [&] {
            if ((!picture && !vector) || Silent(run)) return;
            object.media = r_.MediaIndex(picture ? picture->target : std::string(), vector ? vector->target : std::string());
            object.textBegin = Aux(alt);
            object.textEnd = object.textBegin + static_cast<uint32_t>(alt.size());
            AddObject(object, run.style, link);
            picture = vector = nullptr;
        };
        for (;;) {
            const XmlReader::Token token = x_.Next();
            if (token == XmlReader::Token::End) {
                if (x_.Depth() < depth) break;
                if (x_.LocalName() == "blip" || x_.LocalName() == "imagedata") add();
                continue;
            }
            if (token == XmlReader::Token::Text) continue;
            if (token != XmlReader::Token::Start) return;
            const std::string_view name = x_.LocalName();
            if (name == "extent" && x_.Name() == "wp:extent") {
                object.width = std::clamp(static_cast<float>(ToDouble(x_.Attribute("cx"))) / kEmuPerPoint, 0.0f, 10000.0f);
                object.height = std::clamp(static_cast<float>(ToDouble(x_.Attribute("cy"))) / kEmuPerPoint, 0.0f, 10000.0f);
            } else if (name == "docPr") {
                alt = Decoded(x_.HasAttribute("descr") ? x_.Attribute("descr") : x_.Attribute("title"));
            } else if (name == "hlinkClick") {
                if (const Relationship* const relationship = Related(x_.Attribute("r:id"))) link = AddLink(relationship->target);
            } else if (name == "blip") {
                picture = Related(x_.Attribute("r:embed"));
                if (picture && picture->external) picture = nullptr;
            } else if (name == "svgBlip") {
                vector = Related(x_.Attribute("r:embed"));
                if (vector && vector->external) vector = nullptr;
            } else if (name == "shape" && x_.HasAttribute("style")) {
                const std::string_view style = x_.Attribute("style");
                for (const bool wide : {true, false}) {
                    const std::string_view word = wide ? "width:" : "height:";
                    const size_t at = style.find(word);
                    if (at == kNpos) continue;
                    size_t length = 0;
                    const float value = static_cast<float>(ToDouble(style.substr(at + word.size()), &length));
                    const std::string_view unit = style.substr(at + word.size() + length, 2);
                    (wide ? object.width : object.height) = std::clamp(value * (unit == "in" ? 72.0f : unit == "px" ? 0.75f : 1.0f), 0.0f, 10000.0f);
                }
            } else if (name == "imagedata") {
                if (alt.empty()) alt = Decoded(x_.Attribute("o:title"));
                picture = Related(x_.Attribute("r:id"));
                if (picture && picture->external) picture = nullptr;
            } else if (name == "txbxContent") {
                const size_t from = x_.At();
                x_.Skip();
                if (textBoxes_ && textBoxes_->size() < 256) textBoxes_->push_back({from, x_.TokenAt()});
            }
        }
    }

    // ---- tables ----

    struct CellRead {
        uint32_t node = 0;
        uint32_t row = 0;
        const CellEntry* entry = nullptr;
    };

    static float Width(const XmlReader& xml, float whole) {
        const float value = static_cast<float>(ToDouble(xml.Attribute("w:w")));
        const std::string_view type = xml.Attribute("w:type");
        if (type == "pct") return whole * value / 5000.0f;
        return type == "auto" || type == "nil" ? 0 : value / 20.0f;
    }

    void ReadTable() {
        const uint32_t tableIndex = static_cast<uint32_t>(c_.tables.size());
        c_.tables.emplace_back();
        const uint32_t tableNode = AddNode(Node::Kind::Table, tableIndex);
        const NamedStyle* named = nullptr;
        CellProps whole;
        whole.margin = {0, 5.4f, 0, 5.4f};
        uint32_t look = 0x04A0;    // first row and column, bands of rows
        float width = 0;
        Table table;
        bool indented = false;
        std::vector<CellRead> cells;
        std::vector<uint32_t> rowNodes;
        depth_++;
        ForEachChild(x_, [&] {
            const std::string_view name = x_.Name();
            if (name == "w:tblPr") {
                XmlReader properties = x_;
                ForEachChild(x_, [&] {
                    const std::string_view child = x_.Name();
                    if (child == "w:tblStyle") named = r_.styles.TableStyle(Decoded(x_.Attribute("w:val")));
                    else if (child == "w:tblW") width = Width(x_, 0);
                    else if (child == "w:tblInd") {
                        table.indent = Width(x_, 0);
                        indented = true;
                    } else if (child == "w:jc") {
                        const std::string_view value = x_.Attribute("w:val");
                        table.align = value == "center" ? Align::Center : value == "right" || value == "end" ? Align::Right : Align::Left;
                    } else if (child == "w:tblLook") {
                        look = 0;
                        if (x_.HasAttribute("w:val")) {
                            for (const char c : x_.Attribute("w:val").substr(0, 4)) {
                                look = look << 4 | static_cast<uint32_t>(c <= '9' ? c - '0' : (c | 32) - 'a' + 10) % 16;
                            }
                        }
                        const auto part = [&](std::string_view attribute, uint32_t bit) {
                            if (x_.HasAttribute(attribute)) look = x_.Attribute(attribute) == "1" ? look | bit : look & ~bit;
                        };
                        part("w:firstRow", 0x20);
                        part("w:lastRow", 0x40);
                        part("w:firstColumn", 0x80);
                        part("w:lastColumn", 0x100);
                        part("w:noHBand", 0x200);
                        part("w:noVBand", 0x400);
                    }
                });
                if (!named) named = r_.styles.TableStyle("TableNormal");
                if (named) {
                    whole.Merge(named->cell);
                    if (!indented) table.indent = named->indent;
                }
                r_.styles.ReadCell(properties, whole);
                if (r_.styles.CompatibilityMode() < 15 && table.align == Align::Left) table.indent -= whole.margin.left;
            } else if (name == "w:tblGrid") {
                ForEachChild(x_, [&] {
                    if (x_.Name() == "w:gridCol" && table.columns.size() < kMaxColumns) {
                        table.columns.push_back(std::clamp(Points(x_.Attribute("w:w")), 0.0f, 1584.0f));
                    }
                });
            } else if (name == "w:tr") {
                ReadRow(table, named, look, cells, rowNodes);
            } else if (name == "w:sdt" || name == "w:sdtContent") {
                TableContent(table, named, look, cells, rowNodes);
            }
        });
        depth_--;
        FinishTable(table, whole, named, look, width, cells, rowNodes);
        c_.tables[tableIndex] = std::move(table);
        EndNode(tableNode);
    }

    void TableContent(Table& table, const NamedStyle* named, uint32_t look, std::vector<CellRead>& cells, std::vector<uint32_t>& rowNodes) {
        ForEachChild(x_, [&] {
            if (x_.Name() == "w:tr") ReadRow(table, named, look, cells, rowNodes);
            else if (x_.Name() == "w:sdtContent") TableContent(table, named, look, cells, rowNodes);
        });
    }

    void ReadRow(Table& table, const NamedStyle* named, uint32_t look, std::vector<CellRead>& cells, std::vector<uint32_t>& rowNodes) {
        const uint32_t rowIndex = static_cast<uint32_t>(rowNodes.size());
        c_.rows.emplace_back();
        Row row;
        const uint32_t rowSlot = static_cast<uint32_t>(c_.rows.size() - 1);
        const uint32_t rowNode = AddNode(Node::Kind::Row, rowSlot);
        rowNodes.push_back(rowNode);
        uint32_t column = 0;
        const auto readCell = [&] {
            CellRead cell;
            cell.row = rowIndex;
            cell.entry = &r_.CellOf({});
            Cell shape;
            c_.cells.emplace_back();
            const uint32_t slot = static_cast<uint32_t>(c_.cells.size() - 1);
            cell.node = AddNode(Node::Kind::Cell, slot);
            shape.column = column;
            BoxState state;
            TableContext context;
            bool ready = false;
            const auto prepare = [&] {
                if (ready) return;
                ready = true;
                if (named) {
                    context.run = named->run;
                    context.paragraph = named->paragraph;
                    // The last row and column are not known yet: only their fills and borders count (FinishTable).
                    uint32_t parts = 0;
                    const auto part = [&](NamedStyle::Part which, bool applies) {
                        if (!applies || named->parts.empty() || !named->parts[which].given) return;
                        context.run.Merge(named->parts[which].run);
                        context.paragraph.Merge(named->parts[which].paragraph);
                        parts |= 1u << which;
                    };
                    part((rowIndex - ((look & 0x20) ? 1 : 0)) % 2 == 0 ? NamedStyle::Band1Row : NamedStyle::Band2Row,
                         (look & 0x200) == 0 && !((look & 0x20) && rowIndex == 0));
                    part(NamedStyle::FirstColumn, (look & 0x80) && shape.column == 0);
                    part(NamedStyle::FirstRow, (look & 0x20) && rowIndex == 0);
                    context.id = r_.contexts.emplace(std::make_pair(named, parts), static_cast<uint32_t>(r_.contexts.size() + 1)).first->second;
                } else {
                    context.id = r_.contexts.emplace(std::make_pair(nullptr, 0), static_cast<uint32_t>(r_.contexts.size() + 1)).first->second;
                }
            };
            ForEachChild(x_, [&] {
                if (x_.Name() == "w:tcPr") {
                    const size_t from = x_.TokenAt();
                    x_.Skip();
                    cell.entry = &r_.CellOf(Markup(from));
                    shape.span = cell.entry->span;
                } else {
                    prepare();
                    Block(state, &context);
                }
            });
            CloseBox(state);
            shape.span = std::min(shape.span, kMaxColumns - std::min(column, kMaxColumns - 1));
            shape.merged = cell.entry->continues;
            column = std::min(column + shape.span, kMaxColumns);
            while (table.columns.size() < column) table.columns.push_back(0);
            EndNode(cell.node);
            c_.cells[slot] = shape;
            cells.push_back(cell);
        };
        ForEachChild(x_, [&] {
            const std::string_view name = x_.Name();
            if (name == "w:trPr") {
                ForEachChild(x_, [&] {
                    if (x_.Name() == "w:tblHeader") row.header = DocxStyles::On(x_);
                    else if (x_.Name() == "w:cantSplit") row.whole = DocxStyles::On(x_);
                    else if (x_.Name() == "w:trHeight") row.height = std::clamp(Points(x_.Attribute("w:val")), 0.0f, 1584.0f);
                    else if (x_.Name() == "w:gridBefore") {
                        column = static_cast<uint32_t>(std::clamp(ToInt(x_.Attribute("w:val")), 0, static_cast<int>(kMaxColumns) - 1));
                    }
                });
            } else if (name == "w:tc") {
                if (column < kMaxColumns) readCell();
            } else if (name == "w:sdt") {
                ForEachChild(x_, [&] {
                    if (x_.Name() != "w:sdtContent") return;
                    ForEachChild(x_, [&] {
                        if (x_.Name() == "w:tc" && column < kMaxColumns) readCell();
                    });
                });
            }
        });
        c_.rows[rowSlot] = row;
        EndNode(rowNode);
    }

    // The cells' fills, margins, merged rows and the edges between them, once all rows are read.
    void FinishTable(Table& table, const CellProps& whole, const NamedStyle* named, uint32_t look, float width, std::vector<CellRead>& cells,
                     const std::vector<uint32_t>& rowNodes) {
        if (table.columns.empty()) table.columns.push_back(width);
        float sum = 0;
        for (const float column : table.columns) sum += column;
        if (sum <= 0) {
            // No grid: columns of one width.
            for (float& column : table.columns) column = (width > 0 ? width : 468.0f) / static_cast<float>(table.columns.size());
        }
        const size_t rows = rowNodes.size(), columns = table.columns.size();
        if (rows == 0) return;
        // Which cell is at each place of the grid.
        std::vector<uint32_t> grid(rows * columns, kNone);
        const auto shapeOf = [&](size_t i) -> Cell& { return c_.cells[c_.nodes[cells[i].node].index]; };
        for (size_t i = 0; i < cells.size(); i++) {
            Cell& shape = shapeOf(i);
            for (uint32_t k = shape.column; k < std::min<size_t>(shape.column + shape.span, columns); k++) {
                grid[cells[i].row * columns + k] = static_cast<uint32_t>(i);
            }
            if (shape.merged && cells[i].row > 0) {
                const uint32_t above = grid[(cells[i].row - 1) * columns + shape.column];
                if (above == kNone || (!cells[above].entry->starts && !cells[above].entry->continues)) shape.merged = false;
            } else {
                shape.merged = false;
            }
            CellProps props = whole;
            const bool firstRow = (look & 0x20) && cells[i].row == 0, lastRow = (look & 0x40) && cells[i].row + 1 == rows;
            const bool firstColumn = (look & 0x80) && shape.column == 0, lastColumn = (look & 0x100) && shape.column + shape.span >= columns;
            if (named && !named->parts.empty()) {
                const auto part = [&](NamedStyle::Part which, bool applies) {
                    if (applies && named->parts[which].given) props.Merge(named->parts[which].cell);
                };
                part(((shape.column - ((look & 0x80) ? 1 : 0)) & 1) == 0 ? NamedStyle::Band1Column : NamedStyle::Band2Column,
                     (look & 0x400) == 0 && !firstColumn);
                part(((cells[i].row - ((look & 0x20) ? 1 : 0)) & 1) == 0 ? NamedStyle::Band1Row : NamedStyle::Band2Row,
                     (look & 0x200) == 0 && !firstRow);
                part(NamedStyle::FirstColumn, firstColumn);
                part(NamedStyle::LastColumn, lastColumn);
                part(NamedStyle::FirstRow, firstRow);
                part(NamedStyle::LastRow, lastRow);
            }
            // The table's outer and inner edges for this cell, then its own.
            const bool top = cells[i].row == 0, bottom = cells[i].row + 1 == rows;
            const bool left = shape.column == 0, right = shape.column + shape.span >= columns;
            const auto given = [](const Edge& edge) { return edge.width >= 0 ? edge : Edge{0, 0}; };
            shape.borders.top = given(top ? props.top : props.insideH);
            shape.borders.bottom = given(bottom ? props.bottom : props.insideH);
            shape.borders.left = given(left ? props.left : props.insideV);
            shape.borders.right = given(right ? props.right : props.insideV);
            const CellProps& own = cells[i].entry->props;
            if (own.top.width >= 0) shape.borders.top = own.top;
            if (own.bottom.width >= 0) shape.borders.bottom = own.bottom;
            if (own.left.width >= 0) shape.borders.left = own.left;
            if (own.right.width >= 0) shape.borders.right = own.right;
            props.Merge(own);
            shape.fill = props.fill;
            shape.valign = props.valign;
            shape.padding = {std::max(0.0f, props.margin.top), std::max(0.0f, props.margin.left), std::max(0.0f, props.margin.bottom),
                             std::max(0.0f, props.margin.right)};
        }
        // Where two cells meet, the wider edge; none inside a merged cell.
        for (size_t i = 0; i < cells.size(); i++) {
            Cell& shape = shapeOf(i);
            const size_t row = cells[i].row;
            const size_t beside = shape.column + shape.span;
            if (beside < columns && grid[row * columns + beside] != kNone) {
                Cell& next = shapeOf(grid[row * columns + beside]);
                const Edge edge = next.borders.left.width >= shape.borders.right.width ? next.borders.left : shape.borders.right;
                next.borders.left = shape.borders.right = edge;
            }
            if (shape.merged) {
                // The cell it goes on from, up to its first row.
                size_t up = row - 1;
                uint32_t above = grid[up * columns + shape.column];
                while (up > 0 && above != kNone && shapeOf(above).merged) above = grid[--up * columns + shape.column];
                if (above != kNone) {
                    shapeOf(above).rows = static_cast<uint32_t>(row - up + 1);
                    shape.fill = shapeOf(above).fill;
                }
                shape.borders.top = {0, 0};
            }
            if (row > 0) {
                Edge edge = shape.borders.top;
                for (size_t k = shape.column; k < std::min<size_t>(beside, columns); k++) {
                    const uint32_t above = grid[(row - 1) * columns + k];
                    if (above == kNone) continue;
                    if (shape.merged) shapeOf(above).borders.bottom = {0, 0};
                    else if (shapeOf(above).borders.bottom.width > edge.width) edge = shapeOf(above).borders.bottom;
                }
                shape.borders.top = edge;
            }
        }
    }

    DocxState& r_;
    const DocxState::Part& part_;
    XmlReader& x_;
    DocxState::Kept& out_;
    std::shared_ptr<Chunk> chunk_;
    Chunk& c_;
    const size_t begin_;
    std::string aux_;
    BoxState top_;
    size_t depth_ = 0;
    std::vector<Field> fields_;
    const ParagraphEntry* entry_ = nullptr;
    RunBase* base_ = nullptr;
    bool inParagraph_ = false;
    bool breakAfter_ = false;
    bool sourced_ = false;
    uint32_t source_ = 0;
    uint32_t sourceEnd_ = 0;
    bool mark_ = false;            // a w:src before the object to come
    uint32_t markBegin_ = 0;
    uint32_t markEnd_ = 0;
    std::vector<std::pair<size_t, size_t>>* textBoxes_ = nullptr;
};

size_t CommonPrefix(std::string_view a, std::string_view b) {
    const size_t limit = std::min(a.size(), b.size());
    size_t i = 0;
    while (i + 4096 <= limit && std::memcmp(a.data() + i, b.data() + i, 4096) == 0) i += 4096;
    while (i < limit && a[i] == b[i]) i++;
    return i;
}

size_t CommonSuffix(std::string_view a, std::string_view b, size_t limit) {
    size_t i = 0;
    const char* const ea = a.data() + a.size();
    const char* const eb = b.data() + b.size();
    while (i + 4096 <= limit && std::memcmp(ea - i - 4096, eb - i - 4096, 4096) == 0) i += 4096;
    while (i < limit && ea[-1 - static_cast<std::ptrdiff_t>(i)] == eb[-1 - static_cast<std::ptrdiff_t>(i)]) i++;
    return i;
}

bool Same(const std::shared_ptr<const std::string>& a, const std::shared_ptr<const std::string>& b) {
    if (a == b) return true;
    return a && b && *a == *b;
}

} // namespace

// ---- the reader ---------------------------------------------------------------------------------------

DocxReader::DocxReader() : impl_(new DocxState) {}
DocxReader::~DocxReader() = default;

void DocxState::Forget() {
    bases.clear();
    paragraphKeys.clear();
    paragraphIndex.clear();
    paragraphs.clear();
    undefinedList = false;
    contexts.clear();
    cellKeys.clear();
    cells.clear();
    chunks.clear();
    footnotes = NotesPart();
    endnotes = NotesPart();
    bands.clear();
}

uint32_t DocxState::MediaIndex(const std::string& raster, const std::string& vector) {
    const auto added = mediaIndex.emplace(std::make_pair(raster, vector), static_cast<uint32_t>(media.size()));
    if (added.second) {
        media.emplace_back();
        media.back().name = raster.empty() ? vector : raster;
        mediaParts.emplace_back(raster, vector);
    }
    return added.first->second;
}

// The pictures' bytes; a picture whose bytes are the last read's keeps them and its key.
void DocxState::FillMedia(Package& package) {
    for (size_t i = 0; i < media.size(); i++) {
        Media& picture = media[i];
        std::shared_ptr<const std::string> bytes = mediaParts[i].first.empty() ? nullptr : package.Part(mediaParts[i].first);
        std::shared_ptr<const std::string> svg = mediaParts[i].second.empty() ? nullptr : package.Part(mediaParts[i].second);
        if (Same(bytes, picture.bytes) && Same(svg, picture.svg)) continue;
        const std::shared_ptr<const std::string>& shown = svg ? svg : bytes;
        picture.key = shown ? HashBytes(*shown) : 0;
        picture.bytes = std::move(bytes);
        picture.svg = std::move(svg);
    }
}

const CellEntry& DocxState::CellOf(std::string_view markup) {
    const auto found = cells.find(markup);
    if (found != cells.end()) return found->second;
    CellEntry entry;
    XmlReader xml(markup);
    if (xml.ToStart()) {
        styles.ReadCell(xml, entry.props);
        XmlReader again(markup);
        again.Next();
        ForEachChild(again, [&] {
            if (again.Name() == "w:gridSpan") {
                entry.span = static_cast<uint32_t>(std::clamp(ToInt(again.Attribute("w:val"), 1), 1, static_cast<int>(kMaxColumns)));
            } else if (again.Name() == "w:vMerge") {
                entry.starts = again.Attribute("w:val") == "restart";
                entry.continues = !entry.starts;
            }
        });
    }
    cellKeys.emplace_back(new std::string(markup));
    return cells.emplace(*cellKeys.back(), entry).first->second;
}

const ParagraphEntry& DocxState::EntryOf(std::string_view markup, uint32_t context, const RunProps* tableRun,
                                                const ParagraphProps* tableParagraph) {
    std::string key(reinterpret_cast<const char*>(&context), sizeof(context));
    key += markup;
    const auto found = paragraphIndex.find(key);
    if (found != paragraphIndex.end()) return *paragraphs[found->second];

    ParagraphProps direct;
    RunProps mark;
    std::string_view styleId;
    if (!markup.empty()) {
        XmlReader xml(markup);
        if (xml.ToStart()) styles.ReadParagraph(xml, direct, &styleId, &mark);
    }
    const NamedStyle* const named = styles.Paragraph(Decoded(styleId));
    ParagraphProps props = styles.DefaultParagraph();
    RunProps run = styles.DefaultRun();
    if (tableParagraph) props.Merge(*tableParagraph);
    if (tableRun) run.Merge(*tableRun);
    if (named) {
        props.Merge(named->paragraph);
        run.Merge(named->run);
    }
    const bool ownList = (direct.has & ParagraphProps::kList) != 0;
    const uint32_t list = ownList ? direct.list : props.list;
    const uint8_t level = (direct.has & ParagraphProps::kLevel) ? direct.level : ownList ? 0 : props.level;
    const ParagraphProps* const indent = list != 0 ? styles.ListIndent(list, level) : nullptr;
    if (indent) {
        // The list level's indents go before the style's when the paragraph names the list itself.
        ParagraphProps own = *indent;
        if (!ownList && named) {
            constexpr uint32_t kIndents = ParagraphProps::kLeft | ParagraphProps::kRight | ParagraphProps::kFirst;
            own.has &= ~(named->paragraph.has & kIndents);
        }
        props.Merge(own);
    }
    props.Merge(direct);
    props.section = direct.section;

    std::unique_ptr<ParagraphEntry> entry(new ParagraphEntry);
    ParagraphStyle style;
    style.role = named ? named->role : Role::Body;
    style.level = named ? named->level : 0;
    if (style.role == Role::Body && props.outline < 9) {
        style.role = Role::Heading;
        style.level = static_cast<uint8_t>(std::min(props.outline + 1, 6));
    }
    if (style.role == Role::Body && context != 0) style.role = Role::Cell;
    style.align = props.align;
    style.rule = props.rule;
    style.line = props.line;
    style.keepNext = props.keepNext;
    style.keepLines = props.keepLines;
    style.widowControl = props.widow;
    style.breakBefore = props.breakBefore && context == 0;
    style.contextual = props.contextual;
    style.left = props.left;
    style.right = props.right;
    style.first = props.first;
    style.before = props.before;
    style.after = props.after;
    style.tabs = styles.TabsIndex(props.tabs);
    const std::string name = named ? named->id : std::string();
    style.name = styleNames.emplace(name, static_cast<uint16_t>(std::min<size_t>(styleNames.size(), 0xFFFF))).first->second;

    const Borders& b = props.borders;
    const bool bordered = b.top.width > 0 || b.left.width > 0 || b.bottom.width > 0 || b.right.width > 0;
    if (bordered || props.fill != 0) {
        Box& box = entry->shape;
        box.borders = b;
        box.fill = props.fill;
        box.padding = props.space;
        box.margin.left = props.left - props.space.left - b.left.width;
        box.margin.right = props.right - props.space.right - b.right.width;
        box.role = style.role;
        box.foot = props.foot;
        style.left = style.right = 0;
        std::string shape(reinterpret_cast<const char*>(&context), sizeof(context));
        for (const float value : {b.top.width, b.left.width, b.bottom.width, b.right.width, props.space.top, props.space.left, props.space.bottom,
                                  props.space.right, props.left, props.right}) {
            shape.append(reinterpret_cast<const char*>(&value), sizeof(value));
        }
        for (const Color value : {b.top.color, b.left.color, b.bottom.color, b.right.color, props.fill, static_cast<Color>(props.foot)}) {
            shape.append(reinterpret_cast<const char*>(&value), sizeof(value));
        }
        entry->box = boxKeys.emplace(std::move(shape), static_cast<uint32_t>(boxKeys.size() + 1)).first->second;
    } else if (props.foot) {
        entry->shape.foot = true;
        entry->box = boxKeys.emplace("foot", static_cast<uint32_t>(boxKeys.size() + 1)).first->second;
    }
    // The mark's own properties decide an empty paragraph's height and a marker's look.
    RunProps markRun = run;
    markRun.Merge(mark);
    style.mark = styles.CharIndex(markRun);
    entry->style = styles.ParagraphIndex(style);
    entry->section = props.section;
    if (list != 0) {
        const std::vector<ListDefinition>& lists = styles.Lists();
        if (list < lists.size() && level < lists[list].levels.size()) {
            entry->list = list;
            entry->level = level;
        } else {
            undefinedList = true;
        }
    }
    entry->taskStyle = list == 0 && props.first < 0;
    entry->tight = (direct.has & ParagraphProps::kAfter) != 0 && direct.after == 0 && (named ? named->paragraph.after : 0) > 0;

    uint32_t base = 0;
    const uint16_t plain = styles.CharIndex(run);
    while (base < bases.size() && !(bases[base]->plain.style == plain && bases[base]->props.caps == run.caps && bases[base]->props.hidden == run.hidden)) {
        base++;
    }
    if (base == bases.size()) {
        bases.emplace_back(new RunBase);
        bases.back()->props = run;
        bases.back()->plain = {plain, run.caps, run.hidden};
    }
    entry->base = base;
    paragraphKeys.emplace_back(new std::string(std::move(key)));
    paragraphIndex.emplace(*paragraphKeys.back(), static_cast<uint32_t>(paragraphs.size()));
    paragraphs.push_back(std::move(entry));
    return *paragraphs.back();
}

bool DocxState::ReadPart(Package& package, const std::string& name, Part& part) {
    std::shared_ptr<const std::string> xml = package.Part(name);
    if (!xml) return false;
    std::shared_ptr<const std::string> relationships = package.Part(RelationshipsPart(name));
    if (name != part.name || !Same(relationships, part.relationshipsXml)) {
        part.types.clear();
        part.relationships = relationships ? ReadRelationships(*relationships, name, part.types) : Relationships();
    }
    part.name = name;
    part.xml = std::move(xml);
    part.relationshipsXml = std::move(relationships);
    return true;
}

// The styles, theme, settings and numbering; everything read before is forgotten when they change
// what it was read with.
void DocxState::ReadShared(Package& package) {
    const auto part = [&](const char* type, const char* usual) {
        const auto found = body.types.find(type);
        return package.Part(found != body.types.end() ? std::string_view(found->second) : std::string_view(usual));
    };
    std::shared_ptr<const std::string> newStyles = part("styles", "word/styles.xml"), newTheme = part("theme", "word/theme/theme1.xml"),
                                       newSettings = part("settings", "word/settings.xml"),
                                       newNumbering = part("numbering", "word/numbering.xml");
    const auto view = [](const std::shared_ptr<const std::string>& bytes) { return bytes ? std::string_view(*bytes) : std::string_view(); };
    bool forget = false;
    if (!Same(newStyles, stylesXml) || !Same(newTheme, themeXml) || !Same(newSettings, settingsXml) || !stylesXml) {
        styles.Read(view(newStyles), view(newTheme), view(newSettings));
        numberingXml.reset();
        forget = true;
    }
    if (!Same(newNumbering, numberingXml) || forget) forget = styles.ReadNumbering(view(newNumbering)) || forget || undefinedList;
    if (forget) Forget();
    stylesXml = std::move(newStyles);
    themeXml = std::move(newTheme);
    settingsXml = std::move(newSettings);
    numberingXml = std::move(newNumbering);
}

// The body in chunks: those of the last read whose markup is the same at its start and its end, and
// what lies between them read now.
bool DocxState::ReadBody(const std::atomic<bool>* cancel) {
    const std::string_view xml = *body.xml;
    size_t begin = xml.find("<w:body>");
    size_t end = xml.rfind("</w:body>");
    if (begin == kNpos || end == kNpos || end < begin) return false;
    begin += 8;
    const std::string_view text = xml.substr(0, end);

    std::vector<Kept> old = std::move(chunks);
    chunks.clear();
    const auto usable = [&](const Kept& kept) {
        for (const auto& used : kept.used) {
            const auto found = body.relationships.find(used.first);
            if (!((found == body.relationships.end() ? Relationship() : found->second) == used.second)) return false;
        }
        return true;
    };
    size_t head = 0;            // chunks of `old` kept at the start
    size_t tail = old.size();   // and from here on at the end
    std::ptrdiff_t shift = 0;
    if (!old.empty() && old[0].begin == begin && lastBody) {
        const std::string_view before = std::string_view(*lastBody).substr(0, lastEnd);
        const size_t prefix = CommonPrefix(before, text);
        if (prefix == before.size() && prefix == text.size()) {
            head = old.size();
        } else {
            while (head < old.size() && old[head].begin + old[head].chunk->markup <= prefix) head++;
            // The last of them may join what now follows it, or be too short to stand alone.
            if (head > 0) head--;
            const size_t suffix = CommonSuffix(before, text, std::min(before.size(), text.size()) - prefix);
            shift = static_cast<std::ptrdiff_t>(text.size()) - static_cast<std::ptrdiff_t>(before.size());
            while (tail > head && old[tail - 1].begin >= before.size() - suffix) tail--;
        }
        for (size_t i = 0; i < head; i++) {
            if (!usable(old[i])) head = i;
        }
        for (size_t i = old.size(); i > tail; i--) {
            if (!usable(old[i - 1])) {
                tail = i;
                break;
            }
        }
        if (head == old.size()) tail = old.size();
    }
    lastEnd = end;
    size_t at = begin;
    for (size_t i = 0; i < head; i++) {
        at = old[i].begin + old[i].chunk->markup;
        chunks.push_back(std::move(old[i]));
    }
    const auto startOf = [&](size_t i) { return static_cast<size_t>(static_cast<std::ptrdiff_t>(old[i].begin) + shift); };
    bool wellFormed = true;
    while (at < end) {
        while (tail < old.size() && startOf(tail) < at) tail++;
        if (tail < old.size() && startOf(tail) == at) {
            for (; tail < old.size(); tail++) {
                old[tail].begin = startOf(tail);
                chunks.push_back(std::move(old[tail]));
            }
            break;
        }
        const size_t stop = tail < old.size() ? startOf(tail) : end;
        if (cancel && cancel->load(std::memory_order_relaxed)) return false;
        Kept kept;
        kept.begin = at;
        XmlReader reader(text, at);
        ChunkReader chunk(*this, body, reader, kept);
        bool joins = false;
        for (;;) {
            const XmlReader::Token token = reader.Next();
            if (token == XmlReader::Token::Done) break;
            if (token == XmlReader::Token::Text) continue;
            if (token != XmlReader::Token::Start) {
                wellFormed = false;
                break;
            }
            if (reader.Name() == "w:sectPr") {
                reader.Skip();
                continue;
            }
            chunk.ReadBlock();
            while (wellFormed && reader.Depth() > 0) wellFormed = reader.Skip();
            if (!wellFormed) break;
            if (!chunk.AtRest()) continue;
            if (reader.At() >= stop && stop != end) {
                joins = chunk.OpenBox() != 0 && NextBox(reader) == chunk.OpenBox();
                break;
            }
            if (chunk.Size() >= DocxReader::kChunkMarkup && stop - std::min(stop, reader.At()) >= DocxReader::kChunkMarkup / 4) {
                joins = chunk.OpenBox() != 0 && NextBox(reader) == chunk.OpenBox();
                break;
            }
        }
        if (reader.At() == at) break;   // nothing read: the markup ends in an error
        kept.chunk = chunk.Finish(joins);
        at = reader.At();
        chunks.push_back(std::move(kept));
        if (!wellFormed) break;
    }
    return wellFormed;
}

// The box of the paragraph that starts after `at`, 0 for none.
uint32_t DocxState::NextBox(const XmlReader& at) {
    XmlReader next = at;
    if (!next.ToStart() || next.Name() != "w:p") return 0;
    if (!next.ToStart() || next.Name() != "w:pPr") return EntryOf({}, 0, nullptr, nullptr).box;
    const size_t from = next.TokenAt();
    next.Skip();
    return EntryOf(std::string_view(*body.xml).substr(from, next.At() - from), 0, nullptr, nullptr).box;
}

// A header or footer, or one note: all of an element's blocks as one chunk.
static std::shared_ptr<const Chunk> ReadWhole(DocxState& reader, const DocxState::Part& part, size_t begin, size_t end,
                                              DocxState::Kept& kept) {
    kept.begin = begin;
    XmlReader xml(std::string_view(*part.xml).substr(0, end), begin);
    ChunkReader chunk(reader, part, xml, kept);
    for (;;) {
        const XmlReader::Token token = xml.Next();
        if (token == XmlReader::Token::Text) continue;
        if (token != XmlReader::Token::Start) break;
        chunk.ReadBlock();
        while (xml.Depth() > 0) {
            if (!xml.Skip()) break;
        }
    }
    return chunk.Finish(false);
}

std::shared_ptr<const Chunk> DocxState::ReadBand(Package& package, const std::string& name) {
    Band& band = bands[name];
    const std::shared_ptr<const std::string> lastXml = band.part.xml, lastRelationships = band.part.relationshipsXml;
    if (!ReadPart(package, name, band.part)) {
        bands.erase(name);
        return nullptr;
    }
    if (band.chunk && Same(band.part.xml, lastXml) && Same(band.part.relationshipsXml, lastRelationships)) return band.chunk;
    XmlReader xml(*band.part.xml);
    if (!xml.ToStart()) return nullptr;
    const size_t begin = xml.At();
    xml.Skip();
    Kept kept;
    band.chunk = ReadWhole(*this, band.part, begin, xml.TokenAt(), kept);
    return band.chunk;
}

// The section whose w:sectPr is at `at` in the document part (kNpos: none, Word's defaults); a header or
// footer it does not name is that of the section before.
Section DocxState::ReadSection(Package& package, size_t at, const Section* before, Flow& flow, std::vector<std::string>& bandNames) {
    Section section;
    section.width = 612;
    section.height = 792;
    if (before) {
        section.header = before->header;
        section.footer = before->footer;
        section.firstHeader = before->firstHeader;
        section.firstFooter = before->firstFooter;
    }
    if (at == kNpos) return section;
    XmlReader xml(*body.xml, at);
    if (!xml.ToStart()) return section;
    const auto band = [&]() -> uint32_t {
        const auto found = body.relationships.find(Decoded(xml.Attribute("r:id")));
        if (found == body.relationships.end() || found->second.external) return kNone;
        const auto known = std::find(bandNames.begin(), bandNames.end(), found->second.target);
        if (known != bandNames.end()) return static_cast<uint32_t>(known - bandNames.begin());
        std::shared_ptr<const Chunk> chunk = ReadBand(package, found->second.target);
        if (!chunk) return kNone;
        flow.bands.push_back(std::move(chunk));
        bandNames.push_back(found->second.target);
        return static_cast<uint32_t>(bandNames.size() - 1);
    };
    ForEachChild(xml, [&] {
        const std::string_view name = xml.Name();
        if (name == "w:headerReference" || name == "w:footerReference") {
            const bool header = name == "w:headerReference";
            const std::string_view type = xml.Attribute("w:type");
            if (type == "first") (header ? section.firstHeader : section.firstFooter) = band();
            else if (type != "even") (header ? section.header : section.footer) = band();
        } else if (name == "w:pgSz") {
            section.width = std::clamp(Points(xml.Attribute("w:w")), 72.0f, 3168.0f);
            section.height = std::clamp(Points(xml.Attribute("w:h")), 72.0f, 3168.0f);
        } else if (name == "w:pgMar") {
            // A negative top or bottom margin holds against a taller header or footer.
            const auto margin = [&](const char* side) {
                const float value = Points(xml.Attribute(side));
                return value < 0 ? -value : value;
            };
            section.margin = {margin("w:top"), margin("w:left") + margin("w:gutter"), margin("w:bottom"), margin("w:right")};
            section.headerAt = margin("w:header");
            section.footerAt = margin("w:footer");
        } else if (name == "w:titlePg") {
            section.titlePage = DocxStyles::On(xml);
        } else if (name == "w:type") {
            section.continuous = xml.Attribute("w:val") == "continuous";
        } else if (name == "w:pgNumType") {
            if (xml.HasAttribute("w:start")) section.restart = std::clamp(ToInt(xml.Attribute("w:start")), 0, 1000000);
        }
    });
    // Room for text, whatever the margins say.
    const float across = section.margin.left + section.margin.right, down = section.margin.top + section.margin.bottom;
    if (across > section.width - 36) {
        section.margin.left *= (section.width - 36) / across;
        section.margin.right *= (section.width - 36) / across;
    }
    if (down > section.height - 36) {
        section.margin.top *= (section.height - 36) / down;
        section.margin.bottom *= (section.height - 36) / down;
    }
    return section;
}

void DocxState::ReadSections(Package& package, Flow& flow) {
    std::vector<std::string> bandNames;
    uint32_t chunk = 0, node = 0;
    size_t lastEndAt = kNpos;
    const auto add = [&](size_t at) {
        Section section = ReadSection(package, at, flow.sections.empty() ? nullptr : &flow.sections.back(), flow, bandNames);
        section.chunk = chunk;
        section.node = node;
        flow.sections.push_back(section);
    };
    for (uint32_t i = 0; i < chunks.size(); i++) {
        for (const SectionEnd& end : chunks[i].chunk->sectionEnds) {
            lastEndAt = chunks[i].begin + end.markup;
            add(lastEndAt);
            chunk = i;
            node = end.node + 1;
        }
    }
    // The last section's w:sectPr is the body's last element.
    const size_t last = std::string_view(*body.xml).substr(0, lastEnd).rfind("<w:sectPr");
    add(last != kNpos && (lastEndAt == kNpos || last > lastEndAt) ? last : kNpos);
}

void DocxState::ReadNotes(Package& package, const std::string& name, NotesPart& notes, uint32_t firstId, Flow& flow,
                                 const std::atomic<bool>* cancel) {
    const std::shared_ptr<const std::string> last = notes.part.xml, lastRelationships = notes.part.relationshipsXml;
    if (name.empty() || !ReadPart(package, name, notes.part)) {
        notes = NotesPart();
        return;
    }
    const bool sameLinks = Same(notes.part.relationshipsXml, lastRelationships);
    if (!Same(notes.part.xml, last) || !sameLinks) {
        std::unordered_map<uint32_t, KeptNote> now;
        XmlReader xml(*notes.part.xml);
        if (xml.ToStart()) {
            ForEachChild(xml, [&] {
                if (xml.HasAttribute("w:type") && xml.Attribute("w:type") != "normal") return;
                if (cancel && cancel->load(std::memory_order_relaxed)) return;
                const uint32_t id = static_cast<uint32_t>(std::max(0, ToInt(xml.Attribute("w:id")))) % kEndnotes + firstId;
                const size_t begin = xml.At();
                xml.Skip();
                KeptNote note;
                note.begin = begin;
                note.end = xml.TokenAt();
                const auto found = notes.notes.find(id);
                if (found != notes.notes.end() && sameLinks && last && found->second.end - found->second.begin == note.end - begin &&
                    std::memcmp(last->data() + found->second.begin, notes.part.xml->data() + begin, note.end - begin) == 0) {
                    note.kept = std::move(found->second.kept);
                } else {
                    note.kept.chunk = ReadWhole(*this, notes.part, begin, note.end, note.kept);
                }
                now[id] = std::move(note);
            });
        }
        notes.notes = std::move(now);
    }
    for (const auto& note : notes.notes) flow.notes.emplace(note.first, note.second.kept.chunk);
}

std::shared_ptr<const Flow> DocxReader::Read(Package& package, std::vector<Source> sources, const std::vector<Source>& notes, std::string* error,
                                             const std::atomic<bool>* cancel) {
    DocxState& r = *impl_;
    const auto fail = [&](const char* why) -> std::shared_ptr<const Flow> {
        if (error) *error = why;
        r.Forget();
        return nullptr;
    };
    const auto cancelled = [&] { return cancel && cancel->load(std::memory_order_relaxed); };

    // The document part: the package's officeDocument relationship, or its usual name.
    std::string document = "word/document.xml";
    if (const std::shared_ptr<const std::string> root = package.Part("_rels/.rels")) {
        std::map<std::string, std::string> types;
        ReadRelationships(*root, "", types);
        const auto found = types.find("officeDocument");
        if (found != types.end() && !found->second.empty()) document = found->second;
    }
    r.lastBody = document == r.body.name ? r.body.xml : nullptr;
    if (!r.ReadPart(package, document, r.body)) return fail("The file has no document part.");
    r.ReadShared(package);
    if (!r.ReadBody(cancel)) return fail(cancelled() ? "Cancelled." : "The document's text is damaged.");
    r.lastBody.reset();

    std::shared_ptr<Flow> flow = std::make_shared<Flow>();
    flow->paged = true;
    flow->addedSpace = r.styles.AddsSpace();
    flow->chunks.reserve(r.chunks.size());
    flow->chunkMarkup.reserve(r.chunks.size());
    for (const DocxState::Kept& kept : r.chunks) {
        flow->chunks.push_back(kept.chunk);
        flow->chunkMarkup.push_back(kept.begin);
    }
    const auto part = [&](const char* type) {
        const auto found = r.body.types.find(type);
        return found != r.body.types.end() ? found->second : std::string();
    };
    r.ReadNotes(package, part("footnotes"), r.footnotes, 0, *flow, cancel);
    r.ReadNotes(package, part("endnotes"), r.endnotes, kEndnotes, *flow, cancel);
    r.ReadSections(package, *flow);
    if (cancelled()) return fail("Cancelled.");
    r.FillMedia(package);
    flow->media = r.media;
    flow->lists = r.styles.Lists();
    flow->styles = r.styles.Share();
    flow->sources = std::move(sources);
    // A note's Source is told by the markup it lies in.
    for (const DocxState::NotesPart* const from : {&r.footnotes, &r.endnotes}) {
        for (const auto& note : from->notes) {
            for (const Source& source : notes) {
                if (source.begin <= note.second.begin && note.second.end <= source.end) flow->noteSources[note.first] = source;
            }
        }
    }
    if (const std::shared_ptr<const std::string> core = package.Part("docProps/core.xml")) {
        XmlReader xml(*core);
        if (xml.ToStart()) {
            ForEachChild(xml, [&] {
                if (xml.LocalName() == "title" && xml.Next() == XmlReader::Token::Text) flow->title = Decoded(xml.Text());
            });
        }
    }
    return flow;
}

} // namespace rgui::doc
