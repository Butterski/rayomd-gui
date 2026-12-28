// SPDX-License-Identifier: Apache-2.0
#include "pdf/font_substitute.h"

#include "text/mapped_file.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace rgui::pdf {
namespace {

using Family = FontStyle::Family;

// A system face mapped once for the life of the process (standard-font substitutes: a handful).
struct SystemFace {
    text::MappedFile file;
    text::FontFace face;
};

const text::FontFace* OpenSystemFace(const text::FontEntry& entry) {
    static std::mutex mutex;
    static std::unordered_map<std::string, std::unique_ptr<SystemFace>> faces;
    std::string key = entry.path;
    key.push_back('\0');
    key += std::to_string(entry.faceIndex);
    std::lock_guard<std::mutex> lock(mutex);
    auto found = faces.find(key);
    if (found == faces.end()) {
        auto face = std::make_unique<SystemFace>();
        if (!face->file.Open(entry.path) || !face->face.Open(face->file.Data(), face->file.Size(), entry.faceIndex)) {
            face.reset();
        }
        found = faces.emplace(std::move(key), std::move(face)).first;
    }
    return found->second ? &found->second->face : nullptr;
}

#ifdef _WIN32
// Arial, Courier New and Times New Roman, which every Windows has under fixed file names: the face
// for a style (regular, bold, italic, bold italic) from the font folders, or nullptr. So the first
// preview never waits for the font index's scan of the font folders, which a cold folder of a few
// hundred fonts makes take up to a second.
const text::FontFace* OpenWindowsStandardFace(const FontStyle& style) {
    static const char* const kSans[] = {"arial.ttf", "arialbd.ttf", "ariali.ttf", "arialbi.ttf"};
    static const char* const kMono[] = {"cour.ttf", "courbd.ttf", "couri.ttf", "courbi.ttf"};
    static const char* const kSerif[] = {"times.ttf", "timesbd.ttf", "timesi.ttf", "timesbi.ttf"};
    const char* const* files = style.family == Family::Sans ? kSans : style.family == Family::Mono ? kMono : kSerif;
    const char* const name = files[(style.bold ? 1 : 0) + (style.italic ? 2 : 0)];
    for (const std::string& dir : text::FontIndex::DefaultDirectories()) {
        text::FontEntry entry;
        entry.path = dir + "\\" + name;
        if (const text::FontFace* face = OpenSystemFace(entry)) return face;
    }
    return nullptr;
}
#endif

// The families that stand in for one, the best first.
constexpr const char* kSans[] = {"Liberation Sans", "Arimo", "Nimbus Sans", "DejaVu Sans", "Arial", "Noto Sans"};
constexpr const char* kSerif[] = {"Liberation Serif", "Tinos", "Nimbus Roman", "DejaVu Serif", "Times New Roman",
                                  "Noto Serif"};
constexpr const char* kMono[] = {"Liberation Mono", "Cousine", "Nimbus Mono PS", "DejaVu Sans Mono", "Courier New",
                                 "Noto Sans Mono"};
constexpr const char* kSymbol[] = {"Standard Symbols PS", "Liberation Serif", "Times New Roman", "DejaVu Serif",
                                   "DejaVu Sans", "Segoe UI Symbol"};
constexpr const char* kDingbats[] = {"D050000L", "DejaVu Sans", "Noto Sans Symbols2", "Noto Sans Symbols",
                                     "Segoe UI Symbol"};

// Those for the characters of an ordering, with serifs and without.
constexpr struct {
    std::string_view ordering;
    const char* serif[4];
    const char* sans[5];
} kCjk[] = {
    {"Japan1", {"Noto Serif CJK JP", "IPAexMincho", "Yu Mincho", "MS Mincho"},
     {"Noto Sans CJK JP", "IPAexGothic", "Yu Gothic", "MS Gothic", "Droid Sans Fallback"}},
    {"GB1", {"Noto Serif CJK SC", "SimSun", "AR PL UMing CN", "STSong"},
     {"Noto Sans CJK SC", "Microsoft YaHei", "WenQuanYi Zen Hei", "WenQuanYi Micro Hei", "Droid Sans Fallback"}},
    {"CNS1", {"Noto Serif CJK TC", "PMingLiU", "MingLiU", "AR PL UMing TW"},
     {"Noto Sans CJK TC", "Microsoft JhengHei", "WenQuanYi Zen Hei", "WenQuanYi Micro Hei", "Droid Sans Fallback"}},
    {"Korea1", {"Noto Serif CJK KR", "Batang", "NanumMyeongjo", "UnBatang"},
     {"Noto Sans CJK KR", "Malgun Gothic", "NanumGothic", "UnDotum", "Droid Sans Fallback"}},
};

struct FamilyList {
    const char* const* begin;
    size_t size;
};

FamilyList FamiliesFor(Family family) {
    switch (family) {
        case Family::Serif: return {kSerif, std::size(kSerif)};
        case Family::Mono: return {kMono, std::size(kMono)};
        case Family::Symbol: return {kSymbol, std::size(kSymbol)};
        case Family::Dingbats: return {kDingbats, std::size(kDingbats)};
        case Family::Sans: break;
    }
    return {kSans, std::size(kSans)};
}

char Lower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}

// `name` in lower case, without spaces.
std::string Folded(std::string_view name) {
    std::string out;
    for (const char c : name) {
        if (c != ' ') out.push_back(Lower(c));
    }
    return out;
}

// Whether `name` folded is `folded`.
bool FoldsTo(std::string_view name, std::string_view folded) {
    size_t at = 0;
    for (const char c : name) {
        if (c == ' ') continue;
        if (at == folded.size() || Lower(c) != folded[at++]) return false;
    }
    return at == folded.size();
}

// The family in a PostScript name, folded: what comes before the style, without the makers' endings.
std::string StemOf(std::string_view name) {
    std::string stem = Folded(name.substr(0, name.find_first_of("-,")));
    for (const std::string_view ending : {"psmt", "mt", "ps"}) {
        if (stem.size() > ending.size() && stem.compare(stem.size() - ending.size(), ending.size(), ending) == 0) {
            stem.resize(stem.size() - ending.size());
            break;
        }
    }
    return stem;
}

bool HasAny(const std::string& name, std::initializer_list<const char*> parts) {
    return std::any_of(parts.begin(), parts.end(), [&](const char* part) { return name.find(part) != std::string::npos; });
}

// The system's own face of the font called `name`, or nullptr.
const text::FontFace* OwnFace(std::string_view name, const FontStyle& style, const text::FontIndex& index) {
    const std::string stem = StemOf(name);
    for (const text::FontEntry& entry : index.Entries()) {
        for (const std::string& family : entry.families) {
            if (!FoldsTo(family, stem)) continue;
            const text::FontEntry* const found = index.Find(family, style.bold ? 700 : 400, style.italic);
            return found ? OpenSystemFace(*found) : nullptr;
        }
    }
    return nullptr;
}

// Hands the faces of `families` in a style to `use` until it returns true; whether it did.
template <class Use>
bool ForEachOf(const FamilyList& families, const FontStyle& style, const text::FontIndex& index, const Use& use) {
    for (size_t i = 0; i < families.size; i++) {
        const text::FontEntry* const entry = index.Find(families.begin[i], style.bold ? 700 : 400, style.italic);
        if (const text::FontFace* face = entry ? OpenSystemFace(*entry) : nullptr; face && use(*face)) return true;
    }
    return false;
}

// Hands the system's faces for a style to `use`, the best first, until it returns true.
template <class Use>
void ForEachFace(const FontStyle& style, std::string_view name, const text::FontIndex& index, const Use& use) {
    const bool letters = style.family != Family::Symbol && style.family != Family::Dingbats;
    if (letters && !style.standard) {
        if (const text::FontFace* face = OwnFace(name, style, index); face && use(*face)) return;
    }
#ifdef _WIN32
    if (letters) {
        if (const text::FontFace* face = OpenWindowsStandardFace(style); face && use(*face)) return;
    }
#endif
    ForEachOf(FamiliesFor(style.family), style, index, use);
}

// The slant of Helvetica Oblique, 12 degrees.
constexpr double kSlant = 0.2126;

// How much wider than in `face` a glyph is to be, for `width` thousandths of an em, within bounds. 1 for
// what is close, or is of no width.
float StretchFor(double natural, double width) {
    constexpr double kClose = 0.02, kNarrowest = 0.5, kWidest = 1.5;
    const double stretch = natural > 0 && width > 0 ? width / natural : 1;
    if (stretch > 1 - kClose && stretch < 1 + kClose) return 1;
    return static_cast<float>(std::clamp(stretch, kNarrowest, kWidest));
}

// The advance of a glyph in thousandths of an em.
double NaturalWidth(const text::FontFace& face, uint16_t glyph) {
    return 1000.0 * face.AdvanceWidth(glyph) / face.UnitsPerEm();
}

} // namespace

bool IsCjk(std::string_view ordering) {
    return std::any_of(std::begin(kCjk), std::end(kCjk), [&](const auto& of) { return of.ordering == ordering; });
}

const text::FontFace* FindFace(const FontStyle& style, std::string_view name, std::string_view ordering,
                               const text::FontIndex& index) {
    const text::FontFace* found = nullptr;
    const auto use = [&](const text::FontFace& face) {
        found = &face;
        return true;
    };
    for (const auto& of : kCjk) {
        if (of.ordering != ordering) continue;
        if (const text::FontFace* own = OwnFace(name, style, index)) return own;
        const bool serif = style.family == Family::Serif ||
                           HasAny(Folded(name), {"ming", "song", "mincho", "myeongjo", "batang", "ryumin", "kozmin"});
        if (serif && ForEachOf({of.serif, std::size(of.serif)}, style, index, use)) return found;
        if (ForEachOf({of.sans, std::size(of.sans)}, style, index, use)) return found;
    }
    ForEachFace(style, name, index, use);
    return found;
}

ShapedFace::ShapedFace(const text::FontFace& face, bool slanted)
    : face_(face), slant_(slanted ? kSlant : 0), id_(text::NewGlyphSourceId()) {}

void ShapedFace::Fit(uint16_t glyph, double width) {
    if (const float stretch = StretchFor(NaturalWidth(face_, glyph), width); stretch != 1) stretches_.At(glyph) = stretch;
}

gfx::Matrix ShapedFace::UnitsToEm(uint16_t glyph) const {
    return face_.UnitsToEm(glyph).Multiply({static_cast<double>(stretches_.Of(glyph)), 0, slant_, 1, 0, 0});
}

FontStyle StyleOf(std::string_view name, int64_t flags) {
    constexpr int64_t kFixedPitch = 1, kSerifs = 2, kItalic = 64, kForceBold = 1 << 18;
    const std::string folded = Folded(name), stem = StemOf(name);
    FontStyle style;
    style.bold = (flags & kForceBold) != 0 || HasAny(folded, {"bold", "black", "heavy", "demi"});
    style.italic = (flags & kItalic) != 0 || HasAny(folded, {"italic", "oblique"});
    style.standard = true;
    if (stem == "symbol") {
        style.family = Family::Symbol;
    } else if (stem == "zapfdingbats") {
        style.family = Family::Dingbats;
    } else if (stem == "helvetica" || stem == "arial") {
        style.family = Family::Sans;
    } else if (stem == "times" || stem == "timesnewroman") {
        style.family = Family::Serif;
    } else if (stem == "courier" || stem == "couriernew") {
        style.family = Family::Mono;
    } else {
        // Writers set the flags carelessly, so a name that says something comes first.
        style.standard = false;
        if (HasAny(stem, {"courier", "mono", "consol", "typewriter"})) style.family = Family::Mono;
        else if (HasAny(stem, {"sans", "gothic", "arial", "helvetica"})) style.family = Family::Sans;
        else if (HasAny(stem, {"times", "serif", "roman", "georgia", "garamond", "palatino", "cambria"}))
            style.family = Family::Serif;
        else if (flags & kFixedPitch) style.family = Family::Mono;
        else if (flags & kSerifs) style.family = Family::Serif;
    }
    return style;
}

StandardFont MetricsOf(const FontStyle& style) {
    switch (style.family) {
        case Family::Symbol: return StandardFont::Symbol;
        case Family::Dingbats: return StandardFont::ZapfDingbats;
        case Family::Mono: return StandardFont::Courier;
        case Family::Sans: return style.bold ? StandardFont::HelveticaBold : StandardFont::Helvetica;
        case Family::Serif: break;
    }
    if (style.italic) return style.bold ? StandardFont::TimesBoldItalic : StandardFont::TimesItalic;
    return style.bold ? StandardFont::TimesBold : StandardFont::TimesRoman;
}

bool SubstituteOutlines::GlyphPath(uint16_t glyph, gfx::Path& out, gfx::WorkBudget* budget) const {
    out.Clear();
    const Letter letter = glyph < std::size(letters_) ? letters_[glyph] : Letter();
    return letter.face && letter.face->GlyphPath(letter.glyph, out, budget);
}

gfx::Matrix SubstituteOutlines::UnitsToEm(uint16_t glyph) const {
    if (glyph >= std::size(letters_) || !letters_[glyph].face) return {};
    const Letter& letter = letters_[glyph];
    return letter.face->UnitsToEm(letter.glyph).Multiply({static_cast<double>(letter.stretch), 0, slant_, 1, 0, 0});
}

bool Substitution::Find(const FontStyle& style, std::string_view name, const text::FontIndex* index, const CodeNames& names,
                        const double (&usual)[256], double (&widths)[256]) {
    if (!index) return false;
    uint32_t codePoints[256];
    size_t missing = 0;
    for (size_t code = 0; code < 256; code++) missing += (codePoints[code] = CodePointOf(names[code])) != 0;
    const bool oneFace = style.family != Family::Symbol && style.family != Family::Dingbats;
    auto shaped = std::make_shared<SubstituteOutlines>();
    const text::FontFace* first = nullptr;
    bool shape = false;
    ForEachFace(style, name, *index, [&](const text::FontFace& face) {
        if (!first) {
            first = &face;
            if (style.italic && !face.Italic()) shaped->slant_ = kSlant;
        }
        for (size_t code = 0; code < 256; code++) {
            SubstituteOutlines::Letter& letter = shaped->letters_[code + 1];
            if (codePoints[code] == 0 || letter.face) continue;
            letter.glyph = face.GlyphForCodePoint(codePoints[code]);
            if (letter.glyph == 0) continue;
            letter.face = &face;
            missing--;
            shape = shape || &face != first;
            const double natural = NaturalWidth(face, letter.glyph);
            if (widths[code] < 0) widths[code] = natural;
            if (widths[code] != usual[code]) letter.stretch = StretchFor(natural, widths[code]);
            shape = shape || letter.stretch != 1;
        }
        return oneFace || missing == 0;
    });
    if (!first) return false;
    shape = shape || shaped->slant_ != 0;
    for (size_t code = 0; code < 256; code++) {
        const SubstituteOutlines::Letter& letter = shaped->letters_[code + 1];
        glyphs[code] = !letter.face ? uint16_t(0) : shape ? static_cast<uint16_t>(code + 1) : letter.glyph;
    }
    outlines = first;
    if (shape) {
        shaped->id_ = text::NewGlyphSourceId();
        own = std::move(shaped);
        outlines = own.get();
    }
    return true;
}

} // namespace rgui::pdf
