// SPDX-License-Identifier: Apache-2.0
// Composite fonts (ISO 32000-1 section 9.7): codes to CIDs by a CMap, CIDs to the glyphs of an embedded
// program, or codes to code points and those to a face of the system.
#include "pdf/cmap.h"
#include "pdf/code_table.h"
#include "pdf/filters.h"
#include "pdf/font_parts.h"
#include "pdf/font_substitute.h"

#include <algorithm>
#include <iterator>

namespace rgui::pdf {
namespace {

constexpr int64_t kCids = 65536;

// Hands the entries of /W and /W2 to `use`: "c [v ...]", N values a CID from c on, and "first last v ...".
// Reading ends where the list is malformed or `work` runs out. Of entries naming a CID twice the last
// counts, as they come in order.
template <size_t N, class Use>
void ForEachEntry(const PdfFile& file, const PdfValue& list, PageWork& work, const Use& use) {
    // What setting the values of one CID costs, in PageWork's units.
    constexpr uint64_t kCidUnits = 4;
    const auto items = list.Array();
    if (!work.Pay(items.size() * kCidUnits)) return;
    double v[N];
    const auto read = [&](const PdfSpan<PdfValue>& from, size_t at) {
        for (size_t i = 0; i < N; i++) {
            if (!file.Number(from[at + i], v[i])) return false;
        }
        return true;
    };
    for (size_t i = 0; i + 1 < items.size();) {
        const int64_t first = file.Resolve(items[i]).Int(-1);
        if (first < 0 || first >= kCids) return;
        const PdfValue& next = file.Resolve(items[i + 1]);
        if (next.IsArray()) {
            const size_t count = std::min(next.Array().size() / N, static_cast<size_t>(kCids - first));
            if (!work.Pay(count * N * kCidUnits)) return;
            for (size_t k = 0; k < count; k++) {
                if (read(next.Array(), k * N)) use(static_cast<uint32_t>(first) + static_cast<uint32_t>(k), v);
            }
            i += 2;
        } else {
            const int64_t last = next.Int(-1);
            if (items.size() - i < 2 + N) return;
            if (last >= first && last < kCids && read(items, i + 2)) {
                if (!work.Pay(static_cast<uint64_t>(last - first + 1) * kCidUnits)) return;
                for (int64_t cid = first; cid <= last; cid++) use(static_cast<uint32_t>(cid), v);
            }
            i += 2 + N;
        }
    }
}

// The values of one CID in /W2.
struct Downwards {
    bool given = false;
    float advance = 0, originX = 0, originY = 0;
};

// The CMaps that need no file: codes that are Unicode or Shift-JIS, for faces of the system.
struct PredefinedCMap {
    enum class Codes : uint8_t { Ucs2, Utf16, ShiftJis };
    Codes codes = Codes::Ucs2;
    std::string_view ordering;  // of the characters: "Japan1", "GB1", "CNS1", "Korea1"
    uint32_t firstCid = 1;      // of the CIDs of U+0020 to U+007E, which are in order
    bool vertical = false;
};

// Hands the CIDs of Adobe-Japan1 that are Latin letters, half-wide katakana and JIS X 0208 to `use`, each
// with its code point. The last are numbered in the order of the codes of Shift-JIS.
template <class Use>
void ForEachJapanCid(const Use& use) {
    constexpr uint32_t kLatin = 1, kHalfWide = 231, kKatakana = 327, kKanji = 633;
    for (uint32_t c = 0x20; c <= 0x7E; c++) {
        use(kLatin + c - 0x20, c);
        use(kHalfWide + c - 0x20, c);
    }
    for (uint32_t c = 0xFF61; c <= 0xFF9F; c++) use(kKatakana + c - 0xFF61, c);
    uint32_t cid = kKanji;
    for (uint32_t code = 0x8140; code <= 0xEAA2; code++) {
        if (code == 0x849F) code = 0x889F;  // lines of tables, and what other makers added
        if (const uint32_t codePoint = ShiftJisCodePoint(code); codePoint != 0) use(cid++, codePoint);
    }
}

bool ReadPredefined(std::string_view name, PredefinedCMap& out) {
    if (name.size() < 3 || (name.substr(name.size() - 2) != "-H" && name.substr(name.size() - 2) != "-V")) return false;
    out.vertical = name.back() == 'V';
    name.remove_suffix(2);
    // Letters of half an em.
    constexpr uint32_t kJapanHalfWidth = 231;
    if (name == "90ms-RKSJ") {
        out.codes = PredefinedCMap::Codes::ShiftJis;
        out.ordering = "Japan1";
        out.firstCid = kJapanHalfWidth;
        return true;
    }
    if (name.size() > 3 && name.substr(name.size() - 3) == "-HW") {
        out.firstCid = kJapanHalfWidth;
        name.remove_suffix(3);
    }
    static constexpr struct {
        std::string_view prefix, ordering;
    } kCollections[] = {{"UniJIS2004", "Japan1"}, {"UniJIS", "Japan1"}, {"UniGB", "GB1"}, {"UniCNS", "CNS1"},
                        {"UniKS", "Korea1"}};
    for (const auto& collection : kCollections) {
        if (name.substr(0, collection.prefix.size()) != collection.prefix) continue;
        out.ordering = collection.ordering;
        name.remove_prefix(collection.prefix.size());
        out.codes = name == "-UTF16" ? PredefinedCMap::Codes::Utf16 : PredefinedCMap::Codes::Ucs2;
        return name == "-UTF16" || name == "-UCS2";
    }
    return false;
}

class CidFont final : public PdfFont {
public:
    void Read(const PdfFile& file, const PdfValue& dict, const PdfValue& cidFont, const text::FontIndex* index,
              PageWork& work, FontCache* cache);

    bool Next(std::string_view bytes, size_t& at, PdfGlyph& out) const override {
        uint32_t code = 0, cid = 0;
        if (!cmap_) {
            if (at + 2 > bytes.size()) {
                at = bytes.size();
                return false;
            }
            const uint8_t high = static_cast<uint8_t>(bytes[at]), low = static_cast<uint8_t>(bytes[at + 1]);
            cid = code = static_cast<uint32_t>(high << 8 | low);
            at += 2;
            out.wordSpace = false;
        } else {
            const size_t start = at;
            if (!cmap_->Next(bytes, at, code)) return false;
            cid = cids_ ? cmap_->Of(code) : code;
            out.wordSpace = code == 32 && at - start == 1;
        }
        out.shown = true;
        if (!program_) {
            out.glyph = letters_.Of(code);
            out.shown = out.glyph != 0;
        } else if (charset_) {
            out.glyph = cid < kCids ? program_->cff.Charset().GlyphFor(static_cast<uint16_t>(cid)) : uint16_t(0);
        } else if (!cidToGid_) {
            out.glyph = cid < kCids ? static_cast<uint16_t>(cid) : uint16_t(0);
        } else {
            const size_t pair = static_cast<size_t>(cid) * 2;
            const uint8_t* const map = reinterpret_cast<const uint8_t*>(cidToGid_->data());
            out.glyph = pair + 1 < cidToGid_->size() ? static_cast<uint16_t>(map[pair] << 8 | map[pair + 1]) : uint16_t(0);
        }
        out.width = widths_.Of(cid);
        if (vertical_) TurnDown(cid, out);
        return true;
    }
    const text::GlyphSource* Source() const override { return source_; }
    std::string_view Unsupported() const override { return what_; }
    bool Vertical() const override { return vertical_; }
    size_t Bytes() const override {
        return sizeof(*this) + (program_ ? program_->Bytes() : 0) + (cidToGid_ ? cidToGid_->capacity() : 0) +
               widths_.Bytes() + letters_.Bytes() + downwards_.Bytes() + (cmap_ ? sizeof(*cmap_) + cmap_->Bytes() : 0) +
               (shaped_ ? shaped_->Bytes() : 0);
    }

private:
    void ReadWidths(const PdfFile& file, const PdfValue& cidFont, PageWork& work);
    // These return what the renderer is to report, empty for nothing.
    std::string ReadGlyphs(const PdfFile& file, const PdfValue& dict, const PdfValue& cidFont, const text::FontIndex* index,
                           PageWork& work, FontCache* cache);
    std::string ReadCMap(const PdfFile& file, const PdfValue& stream, PageWork& work);
    std::string ReadProgram(const PdfFile& file, const PdfValue& cidFont, const PdfValue& stream, PageWork& work,
                            FontCache* cache);
    std::string Substitute(const PdfFile& file, const PdfValue& dict, const PdfValue& cidFont,
                           const PredefinedCMap* predefined, const text::FontIndex* index, PageWork& work);

    // The advance and the origin of a glyph of a vertical font.
    void TurnDown(uint32_t cid, PdfGlyph& glyph) const {
        const Downwards& own = downwards_.Of(cid);
        glyph.originX = own.given ? static_cast<double>(own.originX) : glyph.width / 2;
        glyph.originY = own.given ? static_cast<double>(own.originY) : originY_;
        glyph.width = own.given ? static_cast<double>(own.advance) : advance_;
    }

    std::shared_ptr<const CMap> cmap_;             // nullptr: codes are CIDs of two bytes
    bool cids_ = false;                            // cmap_ gives CIDs; else codes stand for themselves in widths_
    bool charset_ = false;                         // CIDs are what the charset of a CFF font has
    bool vertical_ = false;
    const text::GlyphSource* source_ = nullptr;    // of the program, a system face or shaped_
    std::shared_ptr<const FontProgram> program_;   // nullptr for a font not embedded
    std::shared_ptr<const std::string> cidToGid_;  // big-endian glyph numbers by CID; nullptr: the CIDs
    std::shared_ptr<const ShapedFace> shaped_;
    CodeTable<uint16_t> letters_;                  // the glyphs of a font not embedded, by code
    CodeTable<double> widths_{1000};               // by CID
    CodeTable<Downwards> downwards_;               // of a vertical font, by CID
    std::string what_;
    double originY_ = 880, advance_ = -1000;       // of CIDs that downwards_ does not have
};

void CidFont::ReadWidths(const PdfFile& file, const PdfValue& cidFont, PageWork& work) {
    double other = 1000;
    file.Number(file.Get(cidFont, "DW"), other);
    widths_ = CodeTable<double>(other);
    ForEachEntry<1>(file, file.Get(cidFont, "W"), work, [&](uint32_t cid, const double (&v)[1]) { widths_.At(cid) = v[0]; });
    if (!vertical_) return;
    if (const auto defaults = file.Get(cidFont, "DW2").Array(); defaults.size() == 2) {
        file.Number(defaults[0], originY_);
        file.Number(defaults[1], advance_);
    }
    ForEachEntry<3>(file, file.Get(cidFont, "W2"), work, [&](uint32_t cid, const double (&v)[3]) {
        downwards_.At(cid) = {true, static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])};
    });
}

std::string CidFont::ReadProgram(const PdfFile& file, const PdfValue& cidFont, const PdfValue& stream, PageWork& work,
                                 FontCache* cache) {
    std::string what;
    program_ = ReadFontProgram(file, stream, work, what, cache);
    if (!program_) return what;
    source_ = &program_->Outlines();
    // CIDs of a CIDFontType2 are glyph numbers unless a map says otherwise, those of a CIDFontType0 the
    // charset's, where a font has CIDs.
    if (!file.Get(cidFont, "Subtype").IsName("CIDFontType2")) {
        charset_ = program_->kind == FontProgram::Kind::Cff && program_->cff.IsCidKeyed();
    } else if (const PdfValue& map = file.Get(cidFont, "CIDToGIDMap"); map.IsStream()) {
        cidToGid_ = ReadFontStream(file, map, kMaxTableBytes, work, what);
    }
    return what;
}

// A face of the system, by the code points of a predefined CMap, of /ToUnicode, or of the glyph numbers
// that TrueType fonts have in common.
std::string CidFont::Substitute(const PdfFile& file, const PdfValue& dict, const PdfValue& cidFont,
                                const PredefinedCMap* predefined, const text::FontIndex* index, PageWork& work) {
    // Finding a face and looking up some ten thousand characters in its cmap.
    constexpr uint64_t kLetterUnits = 40;
    const std::string_view name = NameOf(file, cidFont);
    const PdfValue& info = file.Get(cidFont, "CIDSystemInfo");
    if (!PayLookups(info, work)) return "font:budget";
    const std::string_view ordering = predefined ? predefined->ordering : file.Get(info, "Ordering").String();
    CMap unicode;
    const PdfValue& map = file.Get(dict, "ToUnicode");
    const bool mapped = !predefined && map.IsStream();
    if (mapped) {
        std::string what;
        const auto bytes = ReadFontStream(file, map, kMaxTableBytes, work, what);
        std::string_view base;
        if (!bytes || !unicode.Read(*bytes, work, base)) return what.empty() ? "font:budget" : what;
    } else if (cids_ || (!predefined && ordering != "Japan1" &&
                         (!file.Get(cidFont, "Subtype").IsName("CIDFontType2") || IsCjk(ordering)))) {
        return "font:not-embedded";
    }
    const int64_t flags = file.Get(file.Get(cidFont, "FontDescriptor"), "Flags").Int(0);
    const FontStyle style = StyleOf(name, flags);
    if (!work.Pay(kCids * kLetterUnits)) return "font:budget";
    const text::FontFace* const face = index ? FindFace(style, name, ordering, *index) : nullptr;
    if (!face) return "font:no-substitute:" + std::string(name.empty() ? std::string_view("?") : name);
    auto shaped = std::make_shared<ShapedFace>(*face, style.italic && !face->Italic());
    const auto show = [&](uint32_t code, uint32_t codePoint) {
        const uint16_t glyph = codePoint != 0 ? face->GlyphForCodePoint(codePoint) : uint16_t(0);
        if (glyph != 0) letters_.At(code) = glyph;
        return glyph;
    };
    if (predefined) {
        // Their metrics are by CIDs, of which only those of Latin letters matter: others are an em wide.
        CodeTable<double> widths(widths_.Of(static_cast<uint32_t>(kCids)));
        CodeTable<Downwards> downwards;
        const auto take = [&](uint32_t code, uint32_t cid) {
            widths.At(code) = widths_.Of(cid);
            if (const Downwards& own = downwards_.Of(cid); own.given) downwards.At(code) = own;
        };
        if (predefined->codes == PredefinedCMap::Codes::ShiftJis) {
            constexpr uint32_t kKatakanaCid = 327;
            for (uint32_t code = 0xA1; code <= 0xDF; code++) take(code, kKatakanaCid + code - 0xA1);
            for (uint32_t code = 0x20; code < kCids; code++) {
                show(code, ShiftJisCodePoint(code));
                if (code == 0xFF) code = 0x80FF;
            }
        } else {
            const bool pairs = predefined->codes == PredefinedCMap::Codes::Utf16;
            const uint32_t end = pairs ? CodeTable<uint16_t>::kCodes : static_cast<uint32_t>(kCids);
            uint64_t pages[text::FontFace::kCodePageWords] = {};
            face->CodePages(pages);
            for (uint32_t code = 0; code < end; code++) {
                if ((code & 255) == 0 && (pages[code >> 14] >> (code >> 8 & 63) & 1) == 0) code += 255;
                else show(code, code);
            }
        }
        for (uint32_t code = 0x20; code <= 0x7E; code++) {
            take(code, predefined->firstCid + code - 0x20);
            shaped->Fit(letters_.Of(code), widths.Of(code));
        }
        widths_ = std::move(widths);
        downwards_ = std::move(downwards);
    } else if (!mapped && ordering == "Japan1") {
        ForEachJapanCid([&](uint32_t cid, uint32_t codePoint) {
            const uint16_t glyph = show(cid, codePoint);
            if (glyph != 0 && codePoint < 0x7F) shaped->Fit(glyph, widths_.Of(cid));
        });
    } else {
        for (uint32_t code = 0; code < (mapped ? static_cast<uint32_t>(kCids) : kMacGlyphNames); code++) {
            const uint32_t codePoint = mapped ? unicode.Of(code) : CodePointOf(MacGlyphName(static_cast<uint16_t>(code)));
            if (const uint16_t glyph = show(code, codePoint)) shaped->Fit(glyph, widths_.Of(cids_ ? cmap_->Of(code) : code));
        }
    }
    source_ = face;
    if (shaped->Shaped()) {
        shaped_ = std::move(shaped);
        source_ = shaped_.get();
    }
    return {};
}

// A font that is not drawn has its advances all the same, so what follows its text keeps its place.
void CidFont::Read(const PdfFile& file, const PdfValue& dict, const PdfValue& cidFont, const text::FontIndex* index,
                   PageWork& work, FontCache* cache) {
    what_ = ReadGlyphs(file, dict, cidFont, index, work, cache);
    if (!what_.empty()) source_ = nullptr;
    plain_ = source_ && !vertical_;
}

// The CMap in the file that parts the codes and gives their CIDs.
std::string CidFont::ReadCMap(const PdfFile& file, const PdfValue& stream, PageWork& work) {
    std::string what;
    const auto bytes = ReadFontStream(file, stream, kMaxTableBytes, work, what);
    if (!bytes) return what;
    auto cmap = std::make_shared<CMap>();
    std::string_view base;
    if (!cmap->Read(*bytes, work, base)) return "font:budget";
    const bool identity = base == "Identity-H" || base == "Identity-V";
    if (identity && !cmap->AddIdentity(work)) return "font:budget";
    cids_ = true;
    vertical_ = cmap->vertical || base == "Identity-V";
    cmap_ = std::move(cmap);
    // Another CMap than Identity beneath it would need that one's tables.
    return base.empty() || identity ? "" : "font:cmap";
}

std::string CidFont::ReadGlyphs(const PdfFile& file, const PdfValue& dict, const PdfValue& cidFont,
                                const text::FontIndex* index, PageWork& work, FontCache* cache) {
    const PdfValue& descriptor = file.Get(cidFont, "FontDescriptor");
    if (!PayLookups(cidFont, work) || !PayLookups(descriptor, work)) return "font:budget";
    const PdfValue& program = ProgramStream(file, descriptor);
    const PdfValue& encoding = file.Get(dict, "Encoding");
    PredefinedCMap predefined;
    bool isPredefined = false;
    std::string what;
    if (encoding.IsStream()) {
        what = ReadCMap(file, encoding, work);
    } else if (encoding.IsName("Identity-H") || encoding.IsName("Identity-V")) {
        vertical_ = encoding.IsName("Identity-V");
    } else {
        isPredefined = ReadPredefined(encoding.Name(), predefined);
        vertical_ = predefined.vertical;
        if (isPredefined && program.IsNull()) {
            using Codes = PredefinedCMap::Codes;
            cmap_ = predefined.codes == Codes::ShiftJis ? CMap::ShiftJis() : CMap::Unicode(predefined.codes == Codes::Utf16);
        } else {
            what = "font:cmap";
        }
    }
    ReadWidths(file, cidFont, work);
    if (!what.empty()) return what;
    return program.IsNull() ? Substitute(file, dict, cidFont, isPredefined ? &predefined : nullptr, index, work)
                            : ReadProgram(file, cidFont, program, work, cache);
}

} // namespace

std::shared_ptr<const PdfFont> LoadCompositeFont(const PdfFile& file, const PdfValue& dict, const text::FontIndex* index,
                                                 PageWork& work, FontCache* cache) {
    const auto descendants = file.Get(dict, "DescendantFonts").Array();
    if (descendants.empty()) return UnsupportedFont("font:Type0");
    auto font = std::make_shared<CidFont>();
    font->Read(file, dict, file.Resolve(descendants[0]), index, work, cache);
    return font;
}

} // namespace rgui::pdf
