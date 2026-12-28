// SPDX-License-Identifier: Apache-2.0
#include "doc/fonts.h"

#include "text/emoji.h"
#include "text/mapped_file.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <string>
#include <utility>

namespace rgui::doc {
namespace {

// ---- families --------------------------------------------------------------------------------------

struct Substitute {
    const char* family;
    const char* with[4];
};

// Families made to the metrics of ones that come with Windows and Office, then near ones.
constexpr Substitute kSubstitutes[] = {
    {"Arial", {"Liberation Sans", "Arimo", "Nimbus Sans", "Helvetica"}},
    {"Helvetica", {"Liberation Sans", "Arimo", "Nimbus Sans", "Arial"}},
    {"Helvetica Neue", {"Liberation Sans", "Arimo", "Nimbus Sans", "Arial"}},
    {"Times New Roman", {"Liberation Serif", "Tinos", "Nimbus Roman", nullptr}},
    {"Times", {"Liberation Serif", "Tinos", "Nimbus Roman", "Times New Roman"}},
    {"Courier New", {"Liberation Mono", "Cousine", "Nimbus Mono PS", nullptr}},
    {"Courier", {"Liberation Mono", "Cousine", "Nimbus Mono PS", "Courier New"}},
    {"Calibri", {"Carlito", nullptr, nullptr, nullptr}},
    {"Aptos", {"Carlito", "Calibri", nullptr, nullptr}},
    {"Cambria", {"Caladea", nullptr, nullptr, nullptr}},
    {"Georgia", {"Gelasio", nullptr, nullptr, nullptr}},
};

constexpr const char* kSans[] = {"Liberation Sans", "Arial", "Arimo", "Noto Sans", "DejaVu Sans", "Segoe UI", "Nimbus Sans", "Cantarell"};
constexpr const char* kSerif[] = {"Liberation Serif", "Times New Roman", "Tinos", "Noto Serif", "DejaVu Serif", "Nimbus Roman", "Georgia"};
constexpr const char* kMono[] = {"Liberation Mono", "Courier New", "Cousine", "Noto Sans Mono", "DejaVu Sans Mono", "Consolas", "Nimbus Mono PS"};

// Asked in turn for the characters a family lacks, then every other font.
constexpr const char* kFallbacks[] = {
    "Noto Sans", "DejaVu Sans", "Segoe UI", "Noto Sans CJK SC", "Microsoft YaHei UI", "Yu Gothic UI", "Malgun Gothic",
    "Noto Sans Symbols", "Noto Sans Symbols 2", "Segoe UI Symbol", "Noto Sans Math", "Noto Emoji", "Segoe UI Emoji"};

enum class Generic : uint8_t { Sans, Serif, Mono };

bool Contains(std::string_view text, std::string_view word) {
    if (word.size() > text.size()) return false;
    for (size_t i = 0; i + word.size() <= text.size(); i++) {
        if (text::FamilyEquals(text.substr(i, word.size()), word)) return true;
    }
    return false;
}

Generic GenericOf(std::string_view family) {
    for (const char* word : {"mono", "courier", "consol", "code", "menlo", "typewriter", "terminal"}) {
        if (Contains(family, word)) return Generic::Mono;
    }
    if (Contains(family, "sans")) return Generic::Sans;
    for (const char* word : {"serif", "roman", "times", "georgia", "garamond", "palatino", "book antiqua", "bookman", "cambria",
                             "constantia", "century", "baskerville", "charter", "minion", "didot", "caslon", "merriweather"}) {
        if (Contains(family, word)) return Generic::Serif;
    }
    return Generic::Sans;
}

std::string_view Trimmed(std::string_view text) {
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '"' || c == '\''; };
    while (!text.empty() && blank(text.front())) text.remove_prefix(1);
    while (!text.empty() && blank(text.back())) text.remove_suffix(1);
    return text;
}

// ---- characters without ink of their own ---------------------------------------------------------------

// The advance in em of a space the font lacks, or -1 for a character that must have a glyph.
float SpaceAdvance(uint32_t cp, float space) {
    switch (cp) {
    case 0x00A0: case 0x202F: case 0x2004: case 0x205F: return space;
    case 0x2000: case 0x2002: return 0.5f;
    case 0x2001: case 0x2003: case 0x3000: return 1.0f;
    case 0x2005: return 0.25f;
    case 0x2006: return 1.0f / 6.0f;
    case 0x2007: return 0.55f;
    case 0x2008: return 0.25f;
    case 0x2009: return 0.2f;
    case 0x200A: return 0.1f;
    default: return -1;
    }
}

// Characters that are never drawn: controls, joiners, marks of direction, the soft hyphen, variation selectors.
bool Invisible(uint32_t cp) {
    return cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || cp == 0xAD || (cp >= 0x200B && cp <= 0x200F) ||
           (cp >= 0x2028 && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x206F) || cp == 0xFEFF || (cp >= 0xFE00 && cp <= 0xFE0F) ||
           (cp >= 0xE0000 && cp <= 0xE0FFF);
}

} // namespace

// ---- Face -------------------------------------------------------------------------------------------

bool Face::GlyphPath(uint16_t glyph, gfx::Path& out, gfx::WorkBudget* budget) const {
    out.Clear();
    if (!font_ || !font_->GlyphPath(glyph, out, budget)) return false;
    if (heavier_) {
        // The outline a second time, a little to the right: filled together, its stems are thicker.
        const float shift = font_->UnitsPerEm() * 0.03f;
        const std::vector<gfx::Verb> verbs = out.Verbs();
        const std::vector<gfx::PointF> points = out.Points();
        size_t p = 0;
        for (const gfx::Verb verb : verbs) {
            const gfx::PointF* const at = points.data() + p;
            switch (verb) {
            case gfx::Verb::MoveTo: out.MoveTo(at[0].x + shift, at[0].y); p += 1; break;
            case gfx::Verb::LineTo: out.LineTo(at[0].x + shift, at[0].y); p += 1; break;
            case gfx::Verb::QuadTo: out.QuadTo(at[0].x + shift, at[0].y, at[1].x + shift, at[1].y); p += 2; break;
            case gfx::Verb::CubicTo:
                out.CubicTo(at[0].x + shift, at[0].y, at[1].x + shift, at[1].y, at[2].x + shift, at[2].y);
                p += 3;
                break;
            case gfx::Verb::Close: out.Close(); break;
            }
        }
    }
    return true;
}

gfx::Matrix Face::UnitsToEm(uint16_t glyph) const {
    if (!font_) return {};
    const gfx::Matrix units = font_->UnitsToEm(glyph);
    return slanted_ ? units.Multiply({1, 0, 0.21, 1, 0, 0}) : units;
}

// ---- FontLibrary ------------------------------------------------------------------------------------

struct FontLibrary::Impl {
    struct OpenFont {
        text::MappedFile file;
        std::shared_ptr<const std::string> bytes;   // a document's font
        text::FontFace face;
    };
    // A face of the index that may show characters no fallback has.
    struct Candidate {
        const text::FontEntry* entry = nullptr;
        uint64_t pages[text::FontFace::kCodePageWords] = {};
    };

    explicit Impl(const text::FontIndex& fontIndex) : index(fontIndex) {}

    const text::FontIndex& index;
    std::mutex mutex;
    std::map<std::pair<std::string, uint32_t>, std::unique_ptr<OpenFont>> files;   // null: does not open
    std::map<uint64_t, std::unique_ptr<OpenFont>> documents;
    std::map<std::pair<const OpenFont*, int>, std::unique_ptr<Face>> faces;
    std::map<std::string, std::unique_ptr<Typeface>, std::less<>> typefaces;
    std::vector<const Face*> fallbacks[4];   // kFallbacks' faces, by weight and slant
    std::vector<Candidate> candidates;
    bool candidatesRead = false;
    Face none;
    std::atomic<bool> emoji{false};
    std::mutex emojiMutex;
    std::unique_ptr<text::EmojiFace> emojiFace;   // guarded by emojiMutex, as is whether it was sought
    bool emojiSought = false;

    const OpenFont* Open(const text::FontEntry& entry) {
        const auto key = std::make_pair(entry.path, entry.faceIndex);
        const auto found = files.find(key);
        if (found != files.end()) return found->second.get();
        if (files.size() >= kMaxOpen) return nullptr;
        std::unique_ptr<OpenFont> font(new OpenFont);
        if (!font->file.Open(entry.path) || !font->face.Open(font->file.Data(), font->file.Size(), entry.faceIndex)) font.reset();
        return files.emplace(key, std::move(font)).first->second.get();
    }

    const OpenFont* Open(const EmbeddedFont& embedded) {
        const auto found = documents.find(embedded.key);
        if (found != documents.end()) return found->second.get();
        if (documents.size() >= kMaxOpen || !embedded.bytes) return nullptr;
        std::unique_ptr<OpenFont> font(new OpenFont);
        font->bytes = embedded.bytes;
        if (!font->face.Open(reinterpret_cast<const uint8_t*>(font->bytes->data()), font->bytes->size())) font.reset();
        return documents.emplace(embedded.key, std::move(font)).first->second.get();
    }

    const Face* Make(const OpenFont& font, bool slanted, bool heavier) {
        std::unique_ptr<Face>& face = faces[{&font, (slanted ? 1 : 0) | (heavier ? 2 : 0)}];
        if (face) return face.get();
        face.reset(new Face);
        face->font_ = &font.face;
        face->id_ = text::NewGlyphSourceId();
        face->slanted_ = slanted;
        face->heavier_ = heavier;
        const text::LineMetrics& lines = font.face.Lines();
        const float em = font.face.UnitsPerEm();
        // Values past a few em are a damaged font's.
        const auto bounded = [em](int value) { return std::clamp(static_cast<float>(value) / em, 0.0f, 3.0f); };
        face->ascent_ = bounded(lines.ascender);
        face->descent_ = bounded(-lines.descender);
        face->gap_ = bounded(lines.lineGap);
        const int win = lines.winAscent + lines.winDescent;
        face->wordAscent_ = bounded(lines.winAscent);
        face->wordGap_ = bounded(lines.lineGap - (win - (lines.ascender - lines.descender)));
        face->wordDescent_ = bounded(lines.winDescent);
        face->underline_ = bounded(-lines.underline);
        face->underlineWidth_ = std::min(bounded(lines.underlineThickness), 0.2f);
        face->strike_ = bounded(lines.strike);
        face->strikeWidth_ = std::min(bounded(lines.strikeThickness), 0.2f);
        return face.get();
    }

    const Face* Find(std::string_view family, bool bold, bool italic) {
        const text::FontEntry* const entry = index.Find(family, bold ? 700 : 400, italic);
        const OpenFont* const font = entry ? Open(*entry) : nullptr;
        return font ? Make(*font, italic && !entry->italic, bold && entry->weight < 600) : nullptr;
    }

    const Face* Find(const std::vector<EmbeddedFont>& embedded, std::string_view family, bool bold, bool italic) {
        const EmbeddedFont* best = nullptr;
        int bestScore = -1;
        for (const EmbeddedFont& font : embedded) {
            if (!text::FamilyEquals(font.family, family)) continue;
            const int score = (font.bold == bold ? 2 : 0) + (font.italic == italic ? 1 : 0);
            if (score > bestScore) {
                best = &font;
                bestScore = score;
            }
        }
        const OpenFont* const font = best ? Open(*best) : nullptr;
        return font ? Make(*font, italic && !best->italic, bold && !best->bold) : nullptr;
    }

    const std::vector<const Face*>& Fallbacks(bool bold, bool italic) {
        std::vector<const Face*>& list = fallbacks[(bold ? 1 : 0) + (italic ? 2 : 0)];
        if (list.empty()) {
            for (const char* family : kFallbacks) {
                if (const Face* const face = Find(family, bold, italic)) list.push_back(face);
            }
            if (list.empty()) list.push_back(&none);
        }
        return list;
    }

    // Adds `face` to `typeface` unless it has it; its index, or kSought when there is no room.
    static uint16_t Add(const Typeface& typeface, const Face* face) {
        for (uint16_t i = 0; i < typeface.faceCount_; i++) {
            if (typeface.faces_[i].load(std::memory_order_relaxed) == face) return i;
        }
        if (typeface.faceCount_ == Typeface::kMaxFaces) return Typeface::kSought;
        typeface.faces_[typeface.faceCount_].store(face, std::memory_order_release);
        return typeface.faceCount_++;
    }

    static bool Lookup(const Face& face, uint16_t index, uint32_t cp, Glyph& glyph) {
        const uint16_t id = face.font_ ? face.font_->GlyphForCodePoint(cp) : 0;
        if (id == 0) return false;
        glyph = {id, index, static_cast<float>(face.font_->AdvanceWidth(id)) / face.font_->UnitsPerEm()};
        return true;
    }

    // The faces of the index with outlines, one a family, best first for text.
    void ReadCandidates() {
        candidatesRead = true;
        std::map<std::string, const text::FontEntry*> families;
        for (const text::FontEntry& entry : index.Entries()) {
            const text::FontEntry*& best = families[entry.families[0]];
            const auto distance = [](const text::FontEntry& e) { return (e.weight < 400 ? 400 - e.weight : e.weight - 400) + (e.italic ? 1000 : 0); };
            if (!best || distance(entry) < distance(*best)) best = &entry;
        }
        const auto rank = [](const Candidate& c) {
            const std::string& family = c.entry->families[0];
            return family.compare(0, 9, "Noto Sans") == 0 ? 0 : Contains(family, "sans") ? 1 : c.entry->fixedPitch ? 3 : 2;
        };
        for (const auto& family : families) {
            OpenFont font;
            if (!font.file.Open(family.second->path) || !font.face.Open(font.file.Data(), font.file.Size(), family.second->faceIndex)) {
                continue;
            }
            Candidate candidate;
            candidate.entry = family.second;
            font.face.CodePages(candidate.pages);
            candidates.push_back(candidate);
        }
        std::stable_sort(candidates.begin(), candidates.end(), [&](const Candidate& a, const Candidate& b) { return rank(a) < rank(b); });
    }
};

FontLibrary::FontLibrary(const text::FontIndex& index) : impl_(new Impl(index)) {}
FontLibrary::~FontLibrary() = default;

const Typeface& FontLibrary::Get(std::string_view families, bool bold, bool italic, const std::vector<EmbeddedFont>* embedded) {
    std::string key(families);
    key += bold ? (italic ? "\1bi" : "\1b") : (italic ? "\1i" : "\1");
    if (embedded) {
        for (const EmbeddedFont& font : *embedded) {
            if (!Contains(families, font.family)) continue;
            key.append(reinterpret_cast<const char*>(&font.key), sizeof(font.key));
        }
    }
    Impl& impl = *impl_;
    std::lock_guard<std::mutex> lock(impl.mutex);
    const auto found = impl.typefaces.find(key);
    if (found != impl.typefaces.end()) return *found->second;

    std::unique_ptr<Typeface> typeface(new Typeface(*this, bold, italic));
    const auto add = [&](const Face* face) {
        if (face) Impl::Add(*typeface, face);
        return face != nullptr;
    };
    const auto addAny = [&](const auto& names) {
        for (const char* name : names) {
            if (name && add(impl.Find(name, bold, italic))) return;
        }
    };
    Generic generic = Generic::Sans;
    bool classified = false;
    for (size_t at = 0; at <= families.size() && typeface->faceCount_ < 16;) {
        size_t comma = families.find(',', at);
        if (comma == std::string_view::npos) comma = families.size();
        const std::string_view family = Trimmed(families.substr(at, comma - at));
        at = comma + 1;
        if (family.empty()) continue;
        if (!classified || family == "serif" || family == "monospace" || family == "sans-serif") generic = GenericOf(family);
        classified = true;
        if (embedded && add(impl.Find(*embedded, family, bold, italic))) continue;
        if (add(impl.Find(family, bold, italic))) continue;
        for (const Substitute& substitute : kSubstitutes) {
            if (text::FamilyEquals(family, substitute.family)) addAny(substitute.with);
        }
    }
    if (generic == Generic::Mono) addAny(kMono);
    else if (generic == Generic::Serif) addAny(kSerif);
    else addAny(kSans);
    if (typeface->faceCount_ == 0) {
        // Any font at all, one of the wanted pitch first.
        const text::FontEntry* any = nullptr;
        for (const text::FontEntry& entry : impl.index.Entries()) {
            if (!any || (entry.fixedPitch == (generic == Generic::Mono) && any->fixedPitch != entry.fixedPitch)) any = &entry;
        }
        const Impl::OpenFont* const font = any ? impl.Open(*any) : nullptr;
        add(font ? impl.Make(*font, italic, bold) : &impl.none);
    }
    typeface->ownFaces_ = typeface->faceCount_;
    return *impl.typefaces.emplace(std::move(key), std::move(typeface)).first->second;
}

void FontLibrary::SetEmoji(bool on) { impl_->emoji.store(on, std::memory_order_relaxed); }
bool FontLibrary::Emoji() const { return impl_->emoji.load(std::memory_order_relaxed); }

float FontLibrary::EmojiAdvance(std::string_view emoji) {
    Impl& impl = *impl_;
    const std::lock_guard<std::mutex> lock(impl.emojiMutex);
    if (!impl.emojiSought) impl.emojiFace = text::EmojiFace::Open();
    impl.emojiSought = true;
    return impl.emojiFace ? impl.emojiFace->Advance(emoji) : 0;
}

// ---- Typeface ---------------------------------------------------------------------------------------

const Glyph Typeface::blank_[256] = {};

Typeface::~Typeface() { delete[] high_.load(std::memory_order_relaxed); }

float Typeface::Width(std::string_view text) const {
    float width = 0;
    for (size_t i = 0, length = 1; i < text.size(); i += length) width += Find(CharacterAt(text, i, length)).advance;
    return width;
}

// Every character of the page from the family's faces, then from the usual fallbacks; the rest is
// sought when a text has it (Seek), as most pages hold characters no font has.
const Glyph* Typeface::MakePage(uint32_t page) const {
    FontLibrary::Impl& library = *library_.impl_;
    std::lock_guard<std::mutex> lock(library.mutex);
    if (const Glyph* const made = Page(page)) return made;
    std::unique_ptr<Glyph[]> glyphs(new Glyph[256]);
    const uint32_t base = page << 8;
    Glyph space;
    FontLibrary::Impl::Lookup(First(), 0, ' ', space);
    if (space.advance <= 0) space.advance = 0.25f;
    size_t missing = 0;
    for (uint32_t i = 0; i < 256; i++) {
        glyphs[i] = {space.id, kSought, 0};
        if (Invisible(base + i)) glyphs[i].face = 0;
        else missing++;
    }
    const auto fill = [&](const Face* face, uint16_t index) {
        for (uint32_t i = 0; i < 256; i++) {
            if (glyphs[i].face == kSought && FontLibrary::Impl::Lookup(*face, index, base + i, glyphs[i])) missing--;
        }
    };
    for (uint16_t f = 0; f < ownFaces_ && missing > 0; f++) fill(&FaceAt(f), f);
    for (uint32_t i = 0; i < 256 && missing > 0; i++) {
        const float advance = glyphs[i].face == kSought ? SpaceAdvance(base + i, space.advance) : -1;
        if (advance < 0) continue;
        glyphs[i] = {space.id, 0, advance};
        missing--;
    }
    for (const Face* const face : library.Fallbacks(bold_, italic_)) {
        if (missing == 0) break;
        const size_t before = missing;
        const uint16_t index = FontLibrary::Impl::Add(*this, face);
        if (index != kSought) fill(face, index);
        if (missing == before && index == faceCount_ - 1 && index >= ownFaces_) faceCount_--;   // shows nothing here
    }
    if (page >= 256 && !high_.load(std::memory_order_relaxed)) high_.store(new Pages[kPages - 256](), std::memory_order_release);
    const Glyph* const made = glyphs.get();
    made_.emplace_back(std::move(glyphs));
    Pages& slot = page < 256 ? low_[page] : high_.load(std::memory_order_relaxed)[page - 256];
    slot.store(made, std::memory_order_release);
    return made;
}

// A character the usual fonts lack: every other font of the system is asked for all such characters of
// its page at once.
const Glyph& Typeface::Seek(uint32_t cp) const {
    FontLibrary::Impl& library = *library_.impl_;
    std::lock_guard<std::mutex> lock(library.mutex);
    const uint32_t page = cp >> 8;
    const Glyph* const old = Page(page);
    if (old[cp & 0xFF].face != kSought) return old[cp & 0xFF];
    std::unique_ptr<Glyph[]> glyphs(new Glyph[256]);
    std::copy(old, old + 256, glyphs.get());
    if (!library.candidatesRead) library.ReadCandidates();
    for (const FontLibrary::Impl::Candidate& candidate : library.candidates) {
        if ((candidate.pages[page / 64] >> (page % 64) & 1) == 0) continue;
        const FontLibrary::Impl::OpenFont* const font = library.Open(*candidate.entry);
        if (!font) continue;
        const Face* const face = library.Make(*font, italic_ && !candidate.entry->italic, bold_ && candidate.entry->weight < 600);
        uint16_t index = kSought;
        for (uint32_t i = 0; i < 256; i++) {
            Glyph found;
            if (glyphs[i].face != kSought || !FontLibrary::Impl::Lookup(*face, 0, (page << 8) + i, found)) continue;
            if (index == kSought) index = FontLibrary::Impl::Add(*this, face);
            if (index == kSought) break;
            found.face = index;
            glyphs[i] = found;
        }
    }
    // What no font has shows the first face's "not defined" box.
    const text::FontFace* const first = First().font_;
    const float box = first ? static_cast<float>(first->AdvanceWidth(0)) / first->UnitsPerEm() : 0.5f;
    for (uint32_t i = 0; i < 256; i++) {
        if (glyphs[i].face == kSought) glyphs[i] = {0, 0, box > 0 ? box : 0.5f};
    }
    const Glyph* const made = glyphs.get();
    made_.emplace_back(std::move(glyphs));
    Pages& slot = page < 256 ? low_[page] : high_.load(std::memory_order_relaxed)[page - 256];
    slot.store(made, std::memory_order_release);
    return made[cp & 0xFF];
}

} // namespace rgui::doc
