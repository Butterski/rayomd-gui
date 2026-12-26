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

bool BaseEncodingOf(std::string_view name, BaseEncoding& out) {
    if (name == "WinAnsiEncoding") out = BaseEncoding::WinAnsi;
    else if (name == "MacRomanEncoding") out = BaseEncoding::MacRoman;
    else if (name == "MacExpertEncoding") out = BaseEncoding::MacExpert;
    else if (name == "StandardEncoding") out = BaseEncoding::Standard;
    else return false;
    return true;
}

} // namespace

void ReadEncoding(const PdfFile& file, const PdfValue& dict, const BaseEncoding* fallback, PageWork& work,
                  SimpleEncoding& out) {
    const PdfValue& encoding = file.Get(dict, "Encoding");
    BaseEncoding base = fallback ? *fallback : BaseEncoding::Standard;
    out.declared = BaseEncodingOf((encoding.IsDict() ? file.Get(encoding, "BaseEncoding") : encoding).Name(), base);
    out.own = !out.declared && !fallback;
    if (!out.own) {
        for (size_t code = 0; code < 256; code++) out.names[code] = NameIn(base, static_cast<uint8_t>(code));
    }
    if (!encoding.IsDict() || !PayLookups(encoding, work)) return;
    // [code /name /name ... code /name ...]
    const auto differences = file.Get(encoding, "Differences").Array();
    if (!work.Pay(differences.size() * kNameUnits)) return;
    int64_t code = 0;
    for (const PdfValue& item : differences) {
        const PdfValue& value = file.Resolve(item);
        if (value.IsNumber()) {
            code = std::clamp<int64_t>(value.Int(256), 0, 256);
        } else if (value.IsName() && code < 256) {
            // One too long is a name that nothing has.
            out.names[code++] = FindName(value.Name().size() <= kMaxName ? value.Name() : ".notdef");
            out.declared = true;
        }
    }
}

bool ReadWidths(const PdfFile& file, const PdfValue& dict, double missing, double (&widths)[256]) {
    const PdfValue& list = file.Get(dict, "Widths");
    std::fill(std::begin(widths), std::end(widths), missing);
    const int64_t first = std::clamp<int64_t>(file.Get(dict, "FirstChar").Int(0), 0, 256);
    const size_t count = std::min(list.Array().size(), static_cast<size_t>(256 - first));
    for (size_t i = 0; i < count; i++) file.Number(list.Array()[i], widths[static_cast<size_t>(first) + i]);
    return list.IsArray();
}

namespace {

void MapCff(const text::CffOutlines& cff, const SimpleEncoding& encoding, PageWork& work, uint16_t (&glyphs)[256]) {
    if (encoding.own) {
        for (size_t code = 0; code < 256; code++) {
            if (encoding.names[code].text.empty()) glyphs[code] = cff.Encoding().GlyphFor(static_cast<uint8_t>(code));
        }
    }
    if (cff.IsCidKeyed()) return;
    NameMatcher wanted(encoding.names, glyphs, work);
    if (!wanted.Wanting() || !work.Pay(cff.GlyphCount() * kNameUnits)) return;
    for (uint16_t glyph = 1; glyph < cff.GlyphCount() && wanted.Wanting(); glyph++) {
        const uint16_t sid = cff.Charset().IdOf(glyph);
        wanted.Offer(sid < text::kCffStandardStringCount ? CffStandardString(sid).text : cff.String(sid), glyph);
    }
}

// The program's own encoding is by name, so its codes are found like any others.
void MapType1(const Type1Outlines& type1, SimpleEncoding& encoding, PageWork& work, uint16_t (&glyphs)[256]) {
    for (size_t code = 0; code < 256; code++) {
        std::string_view& name = encoding.names[code].text;
        if (encoding.own && name.empty()) name = type1.Encoding(static_cast<uint8_t>(code));
    }
    NameMatcher wanted(encoding.names, glyphs, work);
    if (!wanted.Wanting() || !work.Pay(type1.GlyphCount() * kNameUnits)) return;
    for (uint16_t glyph = 1; glyph < type1.GlyphCount() && wanted.Wanting(); glyph++) {
        wanted.Offer(type1.NameOf(glyph), glyph);
    }
}

// Offers the glyph names of the 'post' table, formats 1 and 2.
void OfferPostNames(const text::FontFace& face, PageWork& work, NameMatcher& wanted) {
    const text::TableSpan span = face.Post();
    if (span.length < 32 || !wanted.Wanting() || !work.Pay(face.GlyphCount() * kNameUnits)) return;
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
    constexpr size_t kIndexes = 34;
    // What finding one of these names takes.
    constexpr uint64_t kIndexUnits = 8;
    const size_t count = std::min<size_t>(u16(32), (post.size() - kIndexes) / 2);
    if (!work.Pay(count * kIndexUnits)) return;
    std::vector<std::string_view> names;
    names.reserve(count);
    for (size_t at = kIndexes + 2 * count; at < post.size() && names.size() < count; at += 1u + u8(at)) {
        names.push_back(post.substr(at + 1, u8(at)));
    }
    for (size_t glyph = 1; glyph < std::min<size_t>(count, face.GlyphCount()) && wanted.Wanting(); glyph++) {
        const uint16_t name = u16(kIndexes + 2 * glyph);
        const size_t own = size_t(name) - kMacGlyphNames;
        if (name < kMacGlyphNames) wanted.Offer(MacGlyphName(name).text, static_cast<uint16_t>(glyph));
        else if (own < names.size()) wanted.Offer(names[own], static_cast<uint16_t>(glyph));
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
    bool bySymbol = false;
    if (encoding.declared && unicode) {
        byCodePoint();
    } else if (encoding.declared && mac && !(symbolic && symbol)) {
        uint8_t codes[256];
        MacCodesOf(encoding.names, codes);
        fill([&](size_t code) { return codes[code] != 0 ? face.GlyphFor(mac, codes[code]) : uint16_t(0); });
    } else if (symbol) {
        bySymbolCode();
        bySymbol = true;
    } else if (mac) {
        fill([&](size_t code) { return face.GlyphFor(mac, static_cast<uint32_t>(code)); });
    } else if (unicode) {
        byCodePoint();
    }
    NameMatcher wanted(encoding.names, glyphs, work);
    OfferPostNames(face, work, wanted);
    if (symbol && !bySymbol) bySymbolCode();
    if (!unicode && !mac && !symbol) {
        fill([&](size_t code) { return code < face.GlyphCount() ? static_cast<uint16_t>(code) : uint16_t(0); });
    }
}

class SimpleFont final : public PdfFont {
public:
    void Read(const PdfFile& file, const PdfValue& dict, const text::FontIndex* index, PageWork& work,
              FontCache* cache);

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
    void Substitute(const PdfFile& file, const PdfValue& dict, int64_t flags, bool widths, const text::FontIndex* index,
                    PageWork& work);

    uint16_t glyphs_[256] = {};
    double widths_[256] = {};
    const text::GlyphSource* outlines_ = nullptr;           // of one of the next two, or a system face
    std::shared_ptr<const FontProgram> program_;
    std::shared_ptr<const SubstituteOutlines> substitute_;
    std::string what_;
};

void SimpleFont::Substitute(const PdfFile& file, const PdfValue& dict, int64_t flags, bool widths,
                            const text::FontIndex* index, PageWork& work) {
    const std::string_view name = NameOf(file, dict);
    const FontStyle style = StyleOf(name, flags);
    const BaseEncoding base = style.family == FontStyle::Family::Symbol ? BaseEncoding::Symbol
                              : style.family == FontStyle::Family::Dingbats ? BaseEncoding::ZapfDingbats
                              : file.Get(dict, "Subtype").IsName("TrueType") ? BaseEncoding::WinAnsi
                                                                             : BaseEncoding::Standard;
    SimpleEncoding encoding;
    ReadEncoding(file, dict, &base, work, encoding);
    double usual[256];
    std::fill(std::begin(usual), std::end(usual), -1.0);
    if (style.standard) StandardWidths(MetricsOf(style), encoding.names, usual);
    if (!widths) std::copy(std::begin(usual), std::end(usual), widths_);
    Substitution found;
    if (!found.Find(style, name, index, encoding.names, usual, widths_)) {
        what_ = "font:no-substitute:" + std::string(name.empty() ? std::string_view("?") : name);
        return;
    }
    outlines_ = found.outlines;
    substitute_ = std::move(found.own);
    std::copy(std::begin(found.glyphs), std::end(found.glyphs), glyphs_);
}

void SimpleFont::Read(const PdfFile& file, const PdfValue& dict, const text::FontIndex* index, PageWork& work,
                      FontCache* cache) {
    const PdfValue& descriptor = file.Get(dict, "FontDescriptor");
    if (!PayLookups(descriptor, work)) {
        what_ = "font:budget";
        plain_ = false;
        return;
    }
    const int64_t flags = file.Get(descriptor, "Flags").Int(0);
    double missing = 0;
    file.Number(file.Get(descriptor, "MissingWidth"), missing);
    const bool widths = ReadWidths(file, dict, missing, widths_);
    if (!widths) std::fill(std::begin(widths_), std::end(widths_), -1.0);
    if (const PdfValue& stream = ProgramStream(file, descriptor); stream.IsNull()) {
        Substitute(file, dict, flags, widths, index, work);
    } else if ((program_ = ReadFontProgram(file, stream, work, what_, cache)) != nullptr) {
        outlines_ = &program_->Outlines();
        SimpleEncoding encoding;
        if (program_->kind == FontProgram::Kind::TrueType) {
            constexpr int64_t kSymbolic = 4;
            const BaseEncoding base = BaseEncoding::WinAnsi;
            ReadEncoding(file, dict, &base, work, encoding);
            MapTrueType(program_->face, encoding, (flags & kSymbolic) != 0, work, glyphs_);
        } else {
            ReadEncoding(file, dict, nullptr, work, encoding);
            if (program_->kind == FontProgram::Kind::Cff) MapCff(program_->cff, encoding, work, glyphs_);
            else MapType1(program_->type1, encoding, work, glyphs_);
        }
        if (!widths) {
            for (size_t code = 0; code < 256 && work.Poll(); code++) widths_[code] = program_->Advance(glyphs_[code], work);
        }
    }
    for (double& width : widths_) width = std::max(width, 0.0);
    plain_ = what_.empty();
}

} // namespace

std::shared_ptr<const PdfFont> LoadSimpleFont(const PdfFile& file, const PdfValue& dict, const text::FontIndex* index,
                                              PageWork& work, FontCache* cache) {
    auto font = std::make_shared<SimpleFont>();
    font->Read(file, dict, index, work, cache);
    return font;
}

} // namespace rgui::pdf
