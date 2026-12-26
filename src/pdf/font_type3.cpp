// SPDX-License-Identifier: Apache-2.0
// Type 3 fonts (ISO 32000-1 section 9.6.5): the glyph streams of the codes, found by their names in
// /Encoding, and the advances.
#include "pdf/encodings.h"
#include "pdf/font_parts.h"
#include "pdf/numeric.h"

#include <algorithm>

namespace rgui::pdf {
namespace {

class StreamFont final : public PdfFont {
public:
    void Read(const PdfFile& file, const PdfValue& dict, const PdfValue& entry, PageWork& work);

    bool Next(std::string_view bytes, size_t& at, PdfGlyph& out) const override {
        if (at >= bytes.size()) return false;
        const uint8_t code = static_cast<uint8_t>(bytes[at++]);
        out.glyph = code;
        out.shown = data_.procs[code] != nullptr;
        out.width = widths_[code];
        out.wordSpace = code == 32;
        return true;
    }
    const text::GlyphSource* Source() const override { return nullptr; }
    const Type3Font* Type3() const override { return &data_; }
    size_t Bytes() const override { return sizeof(*this); }

private:
    Type3Font data_;
    double widths_[256];
};

// The same for fonts of equal hash as long as the process remembers them, so that what glyph caches hold
// outlives a build.
uint32_t IdOf(const PdfHash& hash) {
    static LruCache<PdfHash, uint32_t, PdfHashHasher> ids(size_t(1) << 16);
    if (const auto found = ids.Find(hash)) return *found;
    // The one kept first is returned.
    return *ids.Insert(hash, std::make_shared<const uint32_t>(text::NewGlyphSourceId()), sizeof(uint32_t) + sizeof(PdfHash));
}

void StreamFont::Read(const PdfFile& file, const PdfValue& dict, const PdfValue& entry, PageWork& work) {
    plain_ = false;
    data_.id = IdOf(file.ValueHash(entry));
    double m[6] = {0.001, 0, 0, 0.001, 0, 0};
    const auto matrix = file.Get(dict, "FontMatrix").Array();
    if (matrix.size() == 6) {
        for (size_t i = 0; i < 6; i++) m[i] = Within(file.Resolve(matrix[i]).Number(), -1e6, 1e6);
    }
    data_.matrix = {m[0], m[1], m[2], m[3], m[4], m[5]};
    ReadWidths(file, dict, 0, widths_);
    for (double& width : widths_) width = width * m[0] * 1000;
    PdfRect box;
    if (file.Rect(file.Get(dict, "FontBBox"), box) && box.x1 > box.x0 && box.y1 > box.y0) {
        data_.box[0] = box.x0;
        data_.box[1] = box.y0;
        data_.box[2] = box.x1;
        data_.box[3] = box.y1;
    }
    if (const PdfValue& resources = file.Get(dict, "Resources"); resources.IsDict()) data_.resources = &resources;

    SimpleEncoding encoding;
    ReadEncoding(file, dict, nullptr, work, encoding);
    const auto procs = file.Get(dict, "CharProcs").Entries();
    const uint16_t count = static_cast<uint16_t>(std::min<size_t>(procs.size(), 0xFFFE));
    if (!work.Pay(count * kNameUnits)) return;
    uint16_t numbers[256] = {};
    NameMatcher wanted(encoding.names, numbers, work);
    for (uint16_t i = 0; i < count && wanted.Wanting(); i++) wanted.Offer(procs[i].key, static_cast<uint16_t>(i + 1));
    for (size_t code = 0; code < 256; code++) {
        if (numbers[code] != 0) data_.procs[code] = &procs[numbers[code] - 1u].value;
    }
}

} // namespace

std::shared_ptr<const PdfFont> LoadType3Font(const PdfFile& file, const PdfValue& dict, const PdfValue& entry,
                                             PageWork& work) {
    auto font = std::make_shared<StreamFont>();
    font->Read(file, dict, entry, work);
    return font;
}

} // namespace rgui::pdf
