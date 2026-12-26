// SPDX-License-Identifier: Apache-2.0
// Simple fonts (ISO 32000-1 sections 9.6.2 and 9.6.3, their encodings 9.6.6): the glyph and the
// advance of each of the 256 codes, found once when the font is read.
#include "pdf/encodings.h"
#include "pdf/font_parts.h"
#include "pdf/font_substitute.h"

#include <algorithm>
#include <vector>

namespace rgui::pdf {
namespace {

// What looking up the name of one glyph of a font may cost, in PageWork's units.
constexpr uint64_t kNameUnits = 128;

// What /Encoding says.
struct SimpleEncoding {
    CodeNames names;
    bool declared = false;  // it names an encoding or differences from one
    bool own = false;       // codes without a name are as the font program itself has them
};

bool BaseEncodingOf(std::string_view name, BaseEncoding& out) {
    if (name == "WinAnsiEncoding") out = BaseEncoding::WinAnsi;
    else if (name == "MacRomanEncoding") out = BaseEncoding::MacRoman;
    else if (name == "MacExpertEncoding") out = BaseEncoding::MacExpert;
    else if (name == "StandardEncoding") out = BaseEncoding::Standard;
    else return false;
    return true;
}

// `fallback`: the encoding of a font that declares no base; nullptr: its program's own.
void ReadEncoding(const PdfFile& file, const PdfValue& dict, const BaseEncoding* fallback, SimpleEncoding& out) {
    const PdfValue& encoding = file.Get(dict, "Encoding");
    BaseEncoding base = fallback ? *fallback : BaseEncoding::Standard;
    out.declared = BaseEncodingOf((encoding.IsDict() ? file.Get(encoding, "BaseEncoding") : encoding).Name(), base);
    out.own = !out.declared && !fallback;
    if (!out.own) {
        for (size_t code = 0; code < 256; code++) out.names[code] = NameIn(base, static_cast<uint8_t>(code));
    }
    if (!encoding.IsDict()) return;
    // [code /name /name ... code /name ...]
    int64_t code = 0;
    for (const PdfValue& item : file.Get(encoding, "Differences").Array()) {
        const PdfValue& value = file.Resolve(item);
        if (value.IsNumber()) {
            code = std::clamp<int64_t>(value.Int(256), 0, 256);
        } else if (value.IsName() && code < 256) {
            out.names[code++] = FindName(value.Name());
            out.declared = true;
        }
    }
}

// Finds the glyphs of codes by name: a font program's glyphs are offered one after the other, and
// each is looked up among the names that codes still want.
class NameMatcher {
public:
    // For the codes that have a name and no glyph yet.
    NameMatcher(const CodeNames& names, uint16_t (&glyphs)[256]) : names_(names), glyphs_(glyphs) {
        std::fill(std::begin(first_), std::end(first_), kEnd);
        for (uint16_t code = 0; code < 256; code++) {
            if (glyphs[code] != 0 || names[code].text.empty() || names[code].text.size() > kMaxName) continue;
            uint16_t& first = first_[Slot(names[code].text)];
            next_[code] = first;
            first = code;
            left_++;
        }
    }

    // Whether any code still wants a glyph.
    bool Wanting() const { return left_ > 0; }

    // `glyph` is called `name`. The first of a name counts.
    void Offer(std::string_view name, uint16_t glyph) {
        if (name.empty() || name.size() > kMaxName) return;
        for (uint16_t code = first_[Slot(name)]; code != kEnd; code = next_[code]) {
            if (glyphs_[code] != 0 || names_[code].text != name) continue;
            glyphs_[code] = glyph;
            left_--;
        }
    }

private:
    static constexpr uint16_t kEnd = 256;
    // The longest a PostScript name may be.
    static constexpr size_t kMaxName = 127;

    static size_t Slot(std::string_view name) {
        uint32_t hash = 0;
        for (const char c : name) hash = hash * 31 + static_cast<uint8_t>(c);
        return (hash ^ hash >> 8) & 255;
    }

    const CodeNames& names_;
    uint16_t (&glyphs_)[256];
    uint16_t first_[256];  // the first code of a slot, kEnd for none
    uint16_t next_[256];   // the next one of the same slot
    size_t left_ = 0;
};

void MapCff(const text::CffOutlines& cff, const SimpleEncoding& encoding, PageWork& work, uint16_t (&glyphs)[256]) {
    if (encoding.own) {
        for (size_t code = 0; code < 256; code++) {
            if (encoding.names[code].text.empty()) glyphs[code] = cff.Encoding().GlyphFor(static_cast<uint8_t>(code));
        }
    }
    if (cff.IsCidKeyed()) return;
    NameMatcher wanted(encoding.names, glyphs);
    if (!wanted.Wanting() || !work.Decode(cff.GlyphCount() * kNameUnits)) return;
    for (uint16_t glyph = 1; glyph < cff.GlyphCount() && wanted.Wanting(); glyph++) {
        const uint16_t sid = cff.Charset().IdOf(glyph);
        wanted.Offer(sid < kCffStandardStringCount ? CffStandardString(sid).text : cff.String(sid), glyph);
    }
}

// Offers the glyph names of the 'post' table, formats 1 and 2.
void OfferPostNames(const text::FontFace& face, PageWork& work, NameMatcher& wanted) {
    const text::TableSpan span = face.Post();
    if (span.length < 32 || !wanted.Wanting() || !work.Decode(face.GlyphCount() * kNameUnits)) return;
    const std::string_view post(reinterpret_cast<const char*>(face.Data()) + span.offset, span.length);
    const auto u8 = [&](size_t at) { return static_cast<uint8_t>(post[at]); };
    const auto u16 = [&](size_t at) { return static_cast<uint16_t>(u8(at) << 8 | u8(at + 1)); };
    if (u16(0) == 1) {
        for (uint16_t glyph = 1; glyph < face.GlyphCount() && !MacGlyphName(glyph).text.empty(); glyph++) {
            wanted.Offer(MacGlyphName(glyph).text, glyph);
        }
        return;
    }
    if (u16(0) != 2 || post.size() < 34) return;
    // The number of the name of each glyph, then the names past the Macintosh ones, each after its length.
    constexpr size_t kIndexes = 34, kMacNames = 258;
    const size_t count = std::min<size_t>(u16(32), (post.size() - kIndexes) / 2);
    std::vector<std::string_view> names;
    names.reserve(count);
    for (size_t at = kIndexes + 2 * count; at < post.size() && names.size() < count; at += 1u + u8(at)) {
        names.push_back(post.substr(at + 1, u8(at)));
    }
    for (size_t glyph = 1; glyph < std::min<size_t>(count, face.GlyphCount()) && wanted.Wanting(); glyph++) {
        const uint16_t name = u16(kIndexes + 2 * glyph);
        if (name < kMacNames) wanted.Offer(MacGlyphName(name).text, static_cast<uint16_t>(glyph));
        else if (name - kMacNames < names.size()) wanted.Offer(names[name - kMacNames], static_cast<uint16_t>(glyph));
    }
}

// The cmaps of TrueType fonts in the order that readers agree on, whatever annex 9.6.6.4 leaves open:
// names go through a Unicode cmap, else through a Macintosh one; fonts without an encoding, and
// symbolic ones without a Unicode cmap, have their codes in a symbol cmap or in the Macintosh one. Where
// there is only a Unicode cmap, the names of fonts without an encoding are WinAnsi's.
void MapTrueType(const text::FontFace& face, const SimpleEncoding& encoding, bool symbolic, PageWork& work,
                 uint16_t (&glyphs)[256]) {
    text::CharMap unicode;
    for (const auto& [platform, id] : {std::pair(3, 1), std::pair(3, 10), std::pair(0, -1)}) {
        if (!unicode) unicode = face.FindCharMap(static_cast<uint16_t>(platform), id);
    }
    const text::CharMap mac = face.FindCharMap(1, 0), symbol = face.FindCharMap(3, 0);
    // Gives the codes without a glyph what `glyphOf` has for them.
    const auto fill = [&](const auto& glyphOf) {
        for (size_t code = 0; code < 256; code++) {
            if (glyphs[code] == 0) glyphs[code] = glyphOf(code);
        }
    };
    const auto bySymbolCode = [&] {
        // Fonts put the codes into the private use area, at U+F000 or beside it.
        for (const uint32_t start : {0xF000u, 0u, 0xF100u, 0xF200u}) {
            fill([&](size_t code) { return face.GlyphFor(symbol, start + static_cast<uint32_t>(code)); });
        }
    };
    const auto byCodePoint = [&] {
        fill([&](size_t code) {
            const uint32_t codePoint = CodePointOf(encoding.names[code]);
            return codePoint != 0 ? face.GlyphFor(unicode, codePoint) : uint16_t(0);
        });
    };
    if (encoding.declared && unicode) {
        byCodePoint();
    } else if (encoding.declared && mac && !(symbolic && symbol)) {
        uint8_t codes[256];
        MacCodesOf(encoding.names, codes);
        fill([&](size_t code) { return codes[code] != 0 ? face.GlyphFor(mac, codes[code]) : uint16_t(0); });
    } else if (symbol) {
        bySymbolCode();
    } else if (mac) {
        fill([&](size_t code) { return face.GlyphFor(mac, static_cast<uint32_t>(code)); });
    } else if (unicode) {
        byCodePoint();
    }
    NameMatcher wanted(encoding.names, glyphs);
    OfferPostNames(face, work, wanted);
    if (symbol) bySymbolCode();
    if (!unicode && !mac && !symbol) {
        fill([&](size_t code) { return code < face.GlyphCount() ? static_cast<uint16_t>(code) : uint16_t(0); });
    }
}

class SimpleFont final : public PdfFont {
public:
    void Read(const PdfFile& file, const PdfValue& dict, const text::FontIndex* index, PageWork& work);

    bool Next(std::string_view bytes, size_t& at, PdfGlyph& out) const override {
        if (at >= bytes.size()) return false;
        const uint8_t code = static_cast<uint8_t>(bytes[at++]);
        out.glyph = glyphs_[code];
        out.shown = out.glyph != 0;
        out.width = widths_[code];
        out.wordSpace = code == 32;
        return true;
    }
    const text::GlyphSource* Source() const override { return outlines_; }
    std::string_view Unsupported() const override { return what_; }
    size_t Bytes() const override {
        return sizeof(*this) + (program_ ? program_->Bytes() : 0) + (substitute_ ? sizeof(*substitute_) : 0);
    }

private:
    bool ReadWidths(const PdfFile& file, const PdfValue& dict, const PdfValue& descriptor);
    void Substitute(const PdfFile& file, const PdfValue& dict, int64_t flags, bool widths, const text::FontIndex* index);

    uint16_t glyphs_[256] = {};
    double widths_[256];
    const text::GlyphSource* outlines_ = nullptr;           // of one of the next two, or a system face
    std::shared_ptr<const FontProgram> program_;
    std::shared_ptr<const SubstituteOutlines> substitute_;
    std::string what_;
};

// The advances from /Widths; without it false, and -1 for all of them.
bool SimpleFont::ReadWidths(const PdfFile& file, const PdfValue& dict, const PdfValue& descriptor) {
    const PdfValue& list = file.Get(dict, "Widths");
    double missing = list.IsArray() ? 0 : -1;
    if (list.IsArray()) file.Number(file.Get(descriptor, "MissingWidth"), missing);
    std::fill(std::begin(widths_), std::end(widths_), missing);
    const int64_t first = std::clamp<int64_t>(file.Get(dict, "FirstChar").Int(0), 0, 256);
    const size_t count = std::min(list.Array().size(), static_cast<size_t>(256 - first));
    for (size_t i = 0; i < count; i++) file.Number(list.Array()[i], widths_[static_cast<size_t>(first) + i]);
    return list.IsArray();
}

void SimpleFont::Substitute(const PdfFile& file, const PdfValue& dict, int64_t flags, bool widths,
                            const text::FontIndex* index) {
    std::string_view name = file.Get(dict, "BaseFont").Name();
    if (name.size() > 7 && name[6] == '+') name.remove_prefix(7);  // a subset's tag
    const FontStyle style = StyleOf(name, flags);
    const BaseEncoding base = style.family == FontStyle::Family::Symbol ? BaseEncoding::Symbol
                              : style.family == FontStyle::Family::Dingbats ? BaseEncoding::ZapfDingbats
                              : file.Get(dict, "Subtype").IsName("TrueType") ? BaseEncoding::WinAnsi
                                                                             : BaseEncoding::Standard;
    SimpleEncoding encoding;
    ReadEncoding(file, dict, &base, encoding);
    if (style.standard && !widths) StandardWidths(MetricsOf(style), encoding.names, widths_);
    Substitution found;
    if (!found.Find(style, name, index, encoding.names, widths_)) {
        what_ = "font:no-substitute:" + std::string(name.empty() ? std::string_view("?") : name);
        return;
    }
    outlines_ = found.outlines;
    substitute_ = std::move(found.own);
    std::copy(std::begin(found.glyphs), std::end(found.glyphs), glyphs_);
}

void SimpleFont::Read(const PdfFile& file, const PdfValue& dict, const text::FontIndex* index, PageWork& work) {
    const PdfValue& descriptor = file.Get(dict, "FontDescriptor");
    const int64_t flags = file.Get(descriptor, "Flags").Int(0);
    const bool widths = ReadWidths(file, dict, descriptor);
    if (const PdfValue& stream = ProgramStream(file, descriptor); stream.IsNull()) {
        Substitute(file, dict, flags, widths, index);
    } else if ((program_ = ReadFontProgram(file, stream, work, what_)) != nullptr) {
        outlines_ = &program_->Outlines();
        SimpleEncoding encoding;
        if (program_->kind == FontProgram::Kind::TrueType) {
            constexpr int64_t kSymbolic = 4;
            const BaseEncoding base = BaseEncoding::WinAnsi;
            ReadEncoding(file, dict, &base, encoding);
            MapTrueType(program_->face, encoding, (flags & kSymbolic) != 0, work, glyphs_);
        } else {
            ReadEncoding(file, dict, nullptr, encoding);
            MapCff(program_->cff, encoding, work, glyphs_);
        }
        if (!widths) {
            for (size_t code = 0; code < 256; code++) widths_[code] = program_->Advance(glyphs_[code]);
        }
    }
    for (double& width : widths_) width = std::max(width, 0.0);
}

} // namespace

std::shared_ptr<const PdfFont> LoadSimpleFont(const PdfFile& file, const PdfValue& dict, const text::FontIndex* index,
                                              PageWork& work) {
    auto font = std::make_shared<SimpleFont>();
    font->Read(file, dict, index, work);
    return font;
}

} // namespace rgui::pdf
