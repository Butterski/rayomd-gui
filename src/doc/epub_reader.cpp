// SPDX-License-Identifier: Apache-2.0
#include "doc/epub_reader.h"

#include "doc/epub_blocks.h"
#include "doc/hash.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace rgui::doc {
namespace {

using epub::Chapter;
using epub::ChapterStyles;
using epub::DecodedValue;
using epub::Element;
using epub::HasToken;
using epub::StyleNode;
using Token = XmlReader::Token;

constexpr size_t kMaxChapters = 10000;
// A part's name is in each anchor and link to it.
constexpr size_t kMaxPartName = 512;
// Style sheets one reading parses, all chapters' together.
constexpr size_t kMaxSheetBytes = size_t(64) << 20;

struct SpineItem {
    std::string part;
    bool linear = true;
};

// The part a manifest or style sheet names, without a query or fragment; empty for one outside the book.
std::string NamedPart(std::string_view from, std::string_view href) {
    const std::string target = epub::LinkTarget(from, href);
    if (target.size() < 2 || target[0] != '#') return {};
    return target.substr(1, target.find('#', 1) - 1);
}

// The package document container.xml names.
std::string PackagePart(std::string_view container) {
    XmlReader reader(container);
    std::string first;
    for (;;) {
        const Token token = reader.Next();
        if (token == Token::Error || token == Token::Done) return first;
        if (token != Token::Start || reader.LocalName() != "rootfile") continue;
        std::string path = NamedPart({}, reader.Attribute("full-path"));
        if (path.empty()) continue;
        if (reader.Attribute("media-type") == "application/oebps-package+xml") return path;
        if (first.empty()) first = std::move(path);
    }
}

// The parts whose bytes META-INF/encryption.xml says are not what they seem (obfuscated fonts).
std::unordered_set<std::string> EncryptedParts(Package& package) {
    std::unordered_set<std::string> parts;
    const std::shared_ptr<const std::string> xml = package.Part("META-INF/encryption.xml");
    if (!xml) return parts;
    XmlReader reader(*xml);
    for (;;) {
        const Token token = reader.Next();
        if (token == Token::Error || token == Token::Done) return parts;
        if (token != Token::Start || reader.LocalName() != "CipherReference") continue;
        parts.insert(NamedPart({}, reader.Attribute("URI")));
    }
}

bool ReadableType(std::string_view type) {
    return type.empty() || type.find("html") != std::string_view::npos || type == "text/x-oeb1-document" ||
           type == "image/svg+xml" || type == "application/xml" || type == "text/xml";
}

bool IsTag(const XmlReader& reader, std::string_view lower) {
    const std::string_view name = reader.LocalName();
    if (name.size() != lower.size()) return false;
    for (size_t i = 0; i < name.size(); i++) {
        if ((name[i] | 0x20) != lower[i]) return false;
    }
    return true;
}

bool ForScreens(std::string_view media) {
    return media.empty() || media.find("all") != std::string_view::npos || media.find("screen") != std::string_view::npos;
}

} // namespace

struct EpubReader::Impl {
    epub::StyleTable styles;
    epub::MediaTable media;
    epub::BlockBuilder builder{styles, media};
    std::vector<std::shared_ptr<ChapterStyles>> sheets;
    // The last reading's, for the next: none after one with notes.
    std::vector<Chapter> chapters;

    // The package document's list of chapters: made again only when its text changed. A build's metadata
    // changes with every edit.
    std::string packagePart;
    std::string manifest;
    std::vector<SpineItem> spine;

    struct Font {
        std::shared_ptr<const std::string> bytes;
        uint64_t key = 0;
    };
    std::unordered_map<std::string, Font> fonts;

    // One reading's.
    std::vector<std::shared_ptr<ChapterStyles>> used;
    size_t sheetBytes = 0;
    bool limited = false;   // a limit was met: the next reading starts afresh

    void ReadPackage(const std::string& part, std::string_view opf, std::string& title);
    std::vector<ChapterStyles::Source> HeadSheets(XmlReader& reader, const std::string& part, Package& package);
    std::shared_ptr<ChapterStyles> StylesFor(std::vector<ChapterStyles::Source> sources);
    bool ReadChapter(Chapter& chapter, Package& package, const Chapter* old, Color& background,
                     const std::atomic<bool>* cancel);
    void AddFonts(Flow& flow, Package& package);
};

void EpubReader::Impl::ReadPackage(const std::string& part, std::string_view opf, std::string& title) {
    struct Item {
        std::string_view id, href, type;
    };
    std::vector<Item> items;
    std::unordered_set<std::string> seen;
    XmlReader reader(opf);
    size_t begin = opf.size();   // of the manifest
    for (;;) {
        const Token token = reader.Next();
        if (token == Token::Error || token == Token::Done) break;
        if (token != Token::Start) continue;
        const std::string_view name = reader.LocalName();
        if (name == "title" && title.empty() && begin == opf.size()) {
            const size_t depth = reader.Depth();
            for (Token inner = reader.Next(); inner != Token::Error && inner != Token::Done; inner = reader.Next()) {
                if (inner == Token::Text) title += DecodedValue(reader.Text());
                if (reader.Depth() < depth) break;
            }
        } else if (name == "manifest" && begin == opf.size()) {
            begin = reader.TokenAt();
            if (packagePart == part && opf.substr(begin) == manifest) return;
            spine.clear();
        } else if (name == "item" && begin != opf.size()) {
            items.push_back({reader.Attribute("id"), reader.Attribute("href"), reader.Attribute("media-type")});
        } else if (name == "spine") {
            std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.id < b.id; });
        } else if (name == "itemref" && spine.size() < kMaxChapters) {
            const std::string_view id = reader.Attribute("idref");
            const auto found = std::lower_bound(items.begin(), items.end(), id,
                                                [](const Item& item, std::string_view wanted) { return item.id < wanted; });
            if (found == items.end() || found->id != id || !ReadableType(found->type)) continue;
            std::string chapter = NamedPart(part, found->href);
            if (chapter.empty() || chapter.size() > kMaxPartName || !seen.insert(chapter).second) continue;
            spine.push_back({std::move(chapter), reader.Attribute("linear") != "no"});
        }
    }
    if (begin == opf.size()) spine.clear();
    packagePart = part;
    manifest = opf.substr(begin);
}

// The style sheets of the <head> just started, which is read to its end.
std::vector<ChapterStyles::Source> EpubReader::Impl::HeadSheets(XmlReader& reader, const std::string& part,
                                                                Package& package) {
    std::vector<ChapterStyles::Source> sources;
    const size_t depth = reader.Depth();
    while (reader.Depth() >= depth) {
        const Token token = reader.Next();
        if (token == Token::Error || token == Token::Done) break;
        if (token != Token::Start) continue;
        if (IsTag(reader, "link")) {
            const std::string rel = DecodedValue(reader.Attribute("rel"));
            if (!HasToken(rel, "stylesheet") || HasToken(rel, "alternate")) continue;
            if (!ForScreens(reader.Attribute("media"))) continue;
            std::string name = NamedPart(part, reader.Attribute("href"));
            std::shared_ptr<const std::string> text = name.empty() ? nullptr : package.Part(name);
            if (text) sources.push_back({std::move(name), std::move(text)});
        } else if (IsTag(reader, "style") && ForScreens(reader.Attribute("media"))) {
            const size_t inside = reader.Depth();
            auto text = std::make_shared<std::string>();
            for (Token inner = reader.Next(); inner != Token::Error && inner != Token::Done; inner = reader.Next()) {
                if (inner == Token::Text) {
                    if (reader.Cdata()) *text += reader.Text();
                    else AppendDecoded(*text, reader.Text());
                }
                if (reader.Depth() < inside) break;
            }
            sources.push_back({part, std::move(text)});
        }
    }
    return sources;
}

std::shared_ptr<ChapterStyles> EpubReader::Impl::StylesFor(std::vector<ChapterStyles::Source> sources) {
    for (const std::shared_ptr<ChapterStyles>& styled : used) {
        if (styled->Same(sources)) return styled;
    }
    for (const std::shared_ptr<ChapterStyles>& styled : sheets) {
        if (!styled->NearlyFull() && styled->Same(sources)) {
            used.push_back(styled);
            return styled;
        }
    }
    size_t bytes = 0;
    for (const ChapterStyles::Source& source : sources) bytes += source.text->size();
    if (sheetBytes + bytes > kMaxSheetBytes) {
        limited = true;
        sources.clear();
        if (!used.empty()) return used.front();
    }
    sheetBytes += bytes;
    used.push_back(std::make_shared<ChapterStyles>(std::move(sources), styles));
    return used.back();
}

bool EpubReader::Impl::ReadChapter(Chapter& chapter, Package& package, const Chapter* old, Color& background,
                                   const std::atomic<bool>* cancel) {
    // Up to the content: <html>, <head> and <body>, or whatever comes in their place.
    XmlReader reader(*chapter.bytes);
    Element html, body;
    std::vector<ChapterStyles::Source> sources;
    size_t at = chapter.bytes->size();
    for (;;) {
        const Token token = reader.Next();
        if (token == Token::Error || token == Token::Done) break;
        if (token != Token::Start) continue;
        if (reader.Depth() == 1 && IsTag(reader, "html")) {
            html.Read(reader);
        } else if (IsTag(reader, "head") && sources.empty()) {
            sources = HeadSheets(reader, chapter.part, package);
        } else {
            const bool isBody = IsTag(reader, "body");
            if (isBody) body.Read(reader);
            at = isBody ? reader.At() : reader.TokenAt();
            break;
        }
    }
    chapter.styles = StylesFor(std::move(sources));
    std::unique_ptr<StyleNode> spares[2];
    const StyleNode* state = chapter.styles->Root();
    bool shown = true;
    size_t count = 0;
    for (const Element* element : {&html, &body}) {
        if (element->tag.empty()) continue;
        state = chapter.styles->Child(state, *element, 0, spares[count++]);
        if (state->style.background != 0) background = state->style.background;
        shown = shown && state->kind != epub::Kind::Skip && !element->hidden;
    }
    if (!shown) at = chapter.bytes->size();
    return builder.Read(chapter, at, state, old && old->styles == chapter.styles ? old : nullptr, kChunkMarkup, cancel);
}

void EpubReader::Impl::AddFonts(Flow& flow, Package& package) {
    std::unordered_set<std::string> seen;
    std::unordered_set<std::string> encrypted;
    bool asked = false;
    for (const std::shared_ptr<ChapterStyles>& styled : used) {
        for (const ChapterStyles::Font& font : styled->Fonts()) {
            const std::string part = NamedPart(font.part, font.face.source);
            if (part.empty()) continue;
            const char kind = static_cast<char>('0' + font.face.bold + font.face.italic * 2);
            if (!seen.insert(font.face.family + '\n' + kind).second) continue;   // the first that says how the face looks
            if (!asked) encrypted = EncryptedParts(package);
            asked = true;
            if (encrypted.count(part) != 0) continue;
            const std::shared_ptr<const std::string> bytes = package.Part(part);
            if (!bytes) continue;
            const std::string_view magic = std::string_view(*bytes).substr(0, 4);
            if (magic != std::string_view("\0\1\0\0", 4) && magic != "OTTO" && magic != "true") continue;
            Font& known = fonts[part];
            if (!known.bytes || (known.bytes != bytes && *known.bytes != *bytes)) known = {bytes, HashBytes(*bytes)};
            flow.fonts.push_back({font.face.family, font.face.bold, font.face.italic, known.bytes, known.key});
        }
    }
}

EpubReader::EpubReader() : impl_(new Impl) {}
EpubReader::~EpubReader() = default;

std::shared_ptr<const Flow> EpubReader::Read(Package& package, bool notes, std::string* error,
                                             const std::atomic<bool>* cancel) {
    const auto fail = [&](const char* reason) {
        if (error) *error = reason;
        return nullptr;
    };
    if (impl_->styles.NearlyFull()) impl_.reset(new Impl);
    Impl& impl = *impl_;
    impl.used.clear();
    impl.sheetBytes = 0;
    impl.limited = false;

    const std::shared_ptr<const std::string> container = package.Part("META-INF/container.xml");
    if (!container) return fail("it has no META-INF/container.xml");
    const std::string packagePart = PackagePart(*container);
    const std::shared_ptr<const std::string> opf = packagePart.empty() ? nullptr : package.Part(packagePart);
    if (!opf) return fail("it has no package document");
    auto flow = std::make_shared<Flow>();
    impl.ReadPackage(packagePart, *opf, flow->title);

    const bool anyLinear =
        std::any_of(impl.spine.begin(), impl.spine.end(), [](const SpineItem& item) { return item.linear; });
    std::vector<Chapter> chapters;
    std::vector<Chapter> aside;   // those that are not part of the reading order: for their notes
    chapters.reserve(impl.spine.size());
    for (const SpineItem& item : impl.spine) {
        const bool shown = item.linear || !anyLinear;
        if (!shown && !notes) continue;
        std::shared_ptr<const std::string> bytes = package.Part(item.part);
        if (!bytes) continue;
        Chapter chapter;
        chapter.part = item.part;
        chapter.bytes = std::move(bytes);
        (shown ? chapters : aside).push_back(std::move(chapter));
    }
    if (chapters.empty()) return fail("it has no chapters");

    epub::Notes book;
    if (notes) {
        for (const std::vector<Chapter>* list : {&chapters, &aside}) {
            for (const Chapter& chapter : *list) {
                if (cancel && cancel->load(std::memory_order_relaxed)) return fail("cancelled");
                book.Scan(chapter.part, *chapter.bytes);
            }
        }
    }
    impl.builder.SetNotes(notes ? &book : nullptr, true);

    std::unordered_map<std::string_view, const Chapter*> before;
    if (!notes) {
        for (const Chapter& chapter : impl.chapters) before.emplace(chapter.part, &chapter);
    }
    Color background = 0;
    size_t units = 0;
    for (Chapter& chapter : chapters) {
        if (cancel && cancel->load(std::memory_order_relaxed)) return fail("cancelled");
        const auto found = before.find(chapter.part);
        const Chapter* const old = found == before.end() ? nullptr : found->second;
        Color own = 0;
        if (!impl.ReadChapter(chapter, package, old, own, cancel)) return fail("cancelled");
        if (background == 0) background = own;
        flow->sheets.push_back(static_cast<uint32_t>(flow->chunks.size()));
        flow->sheetParts.push_back(chapter.part);
        for (size_t i = 0; i < chapter.chunks.size(); i++) {
            units += epub::BlockBuilder::Units(*chapter.chunks[i]);
            if (units > epub::BlockBuilder::kMaxUnits && i > 0) break;
            flow->chunks.push_back(chapter.chunks[i]);
            flow->chunkMarkup.push_back(chapter.starts[i].at);
        }
        if (units > epub::BlockBuilder::kMaxUnits) break;
    }
    if (background != 0) flow->background = background;

    if (notes) {
        impl.builder.SetNotes(&book, false);
        Color none = 0;
        for (Chapter& chapter : aside) {
            if (!impl.ReadChapter(chapter, package, nullptr, none, cancel)) return fail("cancelled");
        }
        impl.builder.SetNotes(&book, true);
        // One that only another note refers to is numbered when that is read, one that nothing shown refers
        // to at last.
        size_t taken = 0;
        for (size_t i = 0;; i++) {
            while (i == book.order.size() && taken < book.taken.size()) book.Number(*book.taken[taken++]);
            if (i == book.order.size()) break;
            const epub::Notes::Note& note = *book.order[i];
            std::shared_ptr<const Chunk> chunk = std::make_shared<const Chunk>();
            if (note.chapter) chunk = impl.builder.ReadNote(note, cancel);
            if (!chunk) return fail("cancelled");
            flow->notes.emplace(note.id, std::move(chunk));
        }
        impl.builder.SetNotes(nullptr, false);
    }

    impl.AddFonts(*flow, package);
    impl.media.Refresh(package);
    flow->media = impl.media.All();
    flow->styles = impl.styles.Snapshot();

    for (const std::shared_ptr<ChapterStyles>& styled : impl.used) impl.limited = impl.limited || styled->Exhausted();
    if (notes || impl.limited || impl.styles.Overflowed()) {
        impl.chapters.clear();
        if (impl.limited) impl.used.clear();
    } else {
        impl.chapters = std::move(chapters);
    }
    impl.sheets = std::move(impl.used);
    impl.used.clear();
    return flow;
}

} // namespace rgui::doc
