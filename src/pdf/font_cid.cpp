// SPDX-License-Identifier: Apache-2.0
// Composite fonts (ISO 32000-1 section 9.7).
#include "pdf/font_parts.h"

#include <algorithm>
#include <vector>

namespace rgui::pdf {
namespace {

// The advances of a CIDFont, /W and /DW, by CID.
class CidWidths {
public:
    // Of "c [w1 w2 ...]" and "cfirst clast w" entries naming a CID twice the last counts. Reading ends
    // where the list is malformed or `work` runs out.
    void Read(const PdfFile& file, const PdfValue& cidFont, PageWork& work) {
        double other = 1000;
        file.Number(file.Get(cidFont, "DW"), other);
        widths_.assign(kPage, other);
        const auto& items = file.Get(cidFont, "W").Array();
        for (size_t i = 0; i + 1 < items.size();) {
            const int64_t first = file.Resolve(items[i]).Int(-1);
            if (first < 0 || first >= kCids) return;
            const PdfValue& next = file.Resolve(items[i + 1]);
            double width = 0;
            if (next.IsArray()) {
                const size_t count = std::min(next.Array().size(), static_cast<size_t>(kCids - first));
                if (!work.Decode(count * kCidUnits)) return;
                for (size_t k = 0; k < count; k++) {
                    if (file.Number(next.Array()[k], width)) At(static_cast<size_t>(first) + k) = width;
                }
                i += 2;
            } else {
                const int64_t last = next.Int(-1);
                if (i + 2 >= items.size()) return;
                if (last >= first && last < kCids && file.Number(items[i + 2], width)) {
                    if (!work.Decode(static_cast<uint64_t>(last - first + 1) * kCidUnits)) return;
                    for (int64_t cid = first; cid <= last; cid++) At(static_cast<size_t>(cid)) = width;
                }
                i += 3;
            }
        }
    }

    double Of(uint16_t cid) const { return widths_[pages_[cid / kPage] * kPage + cid % kPage]; }
    size_t Bytes() const { return widths_.size() * sizeof(double); }

private:
    static constexpr int64_t kCids = 65536;
    static constexpr size_t kPage = 256;
    // What setting one advance costs, in PageWork's units.
    static constexpr uint64_t kCidUnits = 4;

    double& At(size_t cid) {
        uint16_t& page = pages_[cid / kPage];
        if (page == 0) {
            page = static_cast<uint16_t>(widths_.size() / kPage);
            widths_.resize(widths_.size() + kPage, widths_[0]);
        }
        return widths_[page * kPage + cid % kPage];
    }

    uint16_t pages_[kCids / kPage] = {};  // the page of widths_ that 256 CIDs have, 0 for those with none
    std::vector<double> widths_;          // pages of 256, the first of which is /DW throughout
};

class CidFont final : public PdfFont {
public:
    bool Init(const PdfFile& file, const PdfValue& cidFont, const PdfValue& program, PageWork& work, std::string& what) {
        program_ = ReadFontProgram(file, program, work, what);
        if (!program_) return false;
        // CIDs of a CIDFontType2 are glyph numbers unless a map says otherwise, those of a CIDFontType0 the
        // charset's, where a font has CIDs.
        if (!file.Get(cidFont, "Subtype").IsName("CIDFontType2")) {
            charset_ = program_->kind == FontProgram::Kind::Cff && program_->cff.IsCidKeyed();
        } else if (const PdfValue& map = file.Get(cidFont, "CIDToGIDMap"); map.IsStream()) {
            cidToGid_ = ReadFontStream(file, map, work, what);
            if (!cidToGid_) return false;
        }
        widths_.Read(file, cidFont, work);
        return true;
    }

    bool Next(std::string_view bytes, size_t& at, PdfGlyph& out) const override {
        if (at + 2 > bytes.size()) {
            at = bytes.size();
            return false;
        }
        const uint16_t cid = static_cast<uint16_t>(static_cast<uint8_t>(bytes[at]) << 8 | static_cast<uint8_t>(bytes[at + 1]));
        at += 2;
        if (charset_) {
            out.glyph = program_->cff.Charset().GlyphFor(cid);
        } else if (!cidToGid_) {
            out.glyph = cid;
        } else {
            const size_t offset = static_cast<size_t>(cid) * 2;
            const uint8_t* const pair = reinterpret_cast<const uint8_t*>(cidToGid_->data()) + offset;
            out.glyph = offset + 1 < cidToGid_->size() ? static_cast<uint16_t>(pair[0] << 8 | pair[1]) : 0;
        }
        out.width = widths_.Of(cid);
        out.wordSpace = false;
        return true;
    }
    const text::GlyphSource* Source() const override { return &program_->Outlines(); }
    size_t Bytes() const override {
        return sizeof(*this) + program_->Bytes() + (cidToGid_ ? cidToGid_->size() : 0) + widths_.Bytes();
    }

private:
    std::shared_ptr<const FontProgram> program_;
    std::shared_ptr<const std::string> cidToGid_;  // big-endian glyph numbers by CID; nullptr: the CIDs
    bool charset_ = false;                         // or what the charset of a CFF font has for them
    CidWidths widths_;
};

} // namespace

std::shared_ptr<const PdfFont> LoadCompositeFont(const PdfFile& file, const PdfValue& dict, PageWork& work) {
    const PdfValue& encoding = file.Get(dict, "Encoding");
    if (!encoding.IsName("Identity-H") && !encoding.IsName("Identity-V")) return UnsupportedFont("font:Type0-encoding");
    const auto& descendants = file.Get(dict, "DescendantFonts").Array();
    if (descendants.empty()) return UnsupportedFont("font:Type0");
    const PdfValue& cidFont = file.Resolve(descendants[0]);
    const PdfValue& program = ProgramStream(file, file.Get(cidFont, "FontDescriptor"));
    if (program.IsNull()) return UnsupportedFont("font:Type0-not-embedded");
    auto font = std::make_shared<CidFont>();
    std::string what;
    if (!font->Init(file, cidFont, program, work, what)) return UnsupportedFont(what);
    return font;
}

} // namespace rgui::pdf
