// SPDX-License-Identifier: Apache-2.0
#include "pdf/font_parts.h"

#include "pdf/filters.h"

#include <algorithm>
#include <iterator>

namespace rgui::pdf {
namespace {

class Undrawn final : public PdfFont {
public:
    explicit Undrawn(std::string what) : what_(std::move(what)) { plain_ = false; }
    bool Next(std::string_view, size_t&, PdfGlyph&) const override { return false; }
    const text::GlyphSource* Source() const override { return nullptr; }
    std::string_view Unsupported() const override { return what_; }
    size_t Bytes() const override { return sizeof(*this) + what_.size(); }

private:
    std::string what_;
};

} // namespace

std::shared_ptr<const PdfFont> UnsupportedFont(std::string what) {
    return std::make_shared<Undrawn>(std::move(what));
}

std::shared_ptr<const std::string> ReadFontStream(const PdfFile& file, const PdfValue& stream, size_t limit,
                                                  PageWork& work, std::string& what) {
    DecodedStream decoded;
    std::string reason = "budget";
    if (!PayLookups(file.Resolve(stream), work) || !DecodeStream(file, stream, limit, work, decoded, &reason)) {
        what = "font:" + reason;
        return nullptr;
    }
    // Kept for as long as the font: without the room a decoder's string grew ahead.
    const std::shared_ptr<const std::string>& own = decoded.data.owner;
    if (own && own->capacity() - own->size() <= own->size() / 8) return own;
    if (!work.Pay(decoded.data.bytes.size())) {
        what = "font:budget";
        return nullptr;
    }
    return std::make_shared<const std::string>(decoded.data.bytes);
}

double FontProgram::Advance(uint16_t glyph, PageWork& work) const {
    double units = 0;
    if (kind == Kind::TrueType) units = face.AdvanceWidth(glyph);
    else if (kind == Kind::Cff ? !cff.Advance(glyph, units, &work) : !type1.Advance(glyph, units, &work)) return 0;
    return 1000 * units * Outlines().UnitsToEm(glyph).a;
}

bool PayLookups(const PdfValue& dict, PageWork& work) {
    // A dozen keys.
    constexpr uint64_t kEntryUnits = 64;
    return work.Pay(dict.Entries().size() * kEntryUnits);
}

std::string_view NameOf(const PdfFile& file, const PdfValue& font) {
    std::string_view name = file.Get(font, "BaseFont").Name().substr(0, kMaxName);
    if (name.size() > 7 && name[6] == '+') name.remove_prefix(7);
    return name;
}

const PdfValue& ProgramStream(const PdfFile& file, const PdfValue& descriptor) {
    static const PdfValue kNone{};
    for (const std::string_view key : {"FontFile2", "FontFile3", "FontFile"}) {
        const PdfValue* const entry = file.Resolve(descriptor).Find(key);
        if (entry && !file.Resolve(*entry).IsNull()) return *entry;
    }
    return kNone;
}

std::shared_ptr<const FontProgram> ReadFontProgram(const PdfFile& file, const PdfValue& stream, PageWork& work,
                                                   std::string& what, FontCache* cache) {
    const PdfHash key = cache ? file.ValueHash(stream) : PdfHash();
    if (cache) {
        if (auto found = cache->FindProgram(key)) return found;
    }
    auto program = std::make_shared<FontProgram>();
    program->bytes = ReadFontStream(file, stream, kMaxFontBytes, work, what);
    if (!program->bytes) return nullptr;
    const std::string_view bytes = *program->bytes;
    const uint8_t* const data = reinterpret_cast<const uint8_t*>(bytes.data());
    bool open = false;
    if (const text::TableSpan table = text::FindCffTable(data, bytes.size()); table.length > 0) {
        program->kind = FontProgram::Kind::Cff;
        open = program->cff.Open(data + table.offset, table.length);
    } else if (text::FaceCount(data, bytes.size()) > 0) {
        program->kind = FontProgram::Kind::TrueType;
        open = program->face.Open(data, bytes.size());
    } else if (bytes.substr(0, 1) == "\1") {
        program->kind = FontProgram::Kind::Cff;
        open = program->cff.Open(data, bytes.size());
    } else {
        program->kind = FontProgram::Kind::Type1;
        open = program->type1.Open(bytes, work);
    }
    if (open) {
        if (cache) cache->KeepProgram(key, program);
        return program;
    }
    what = work.Stopped() ? "font:budget" : "font:unreadable";
    return nullptr;
}

std::shared_ptr<const PdfFont> LoadFont(const PdfFile& file, const PdfValue& font, const text::FontIndex* index,
                                        PageWork& work, FontCache* cache) {
    // The tables of a font and the search for a face, whatever its program costs.
    constexpr uint64_t kFontUnits = 100000;
    if (!work.Pay(kFontUnits)) return UnsupportedFont("font:budget");
    const PdfValue& dict = file.Resolve(font);
    if (!dict.IsDict()) return UnsupportedFont("font:missing");
    if (!PayLookups(dict, work)) return UnsupportedFont("font:budget");
    const std::string_view subtype = file.Get(dict, "Subtype").Name().substr(0, kMaxName);
    if (subtype == "Type0") return LoadCompositeFont(file, dict, index, work, cache);
    if (subtype == "Type1" || subtype == "MMType1" || subtype == "TrueType") {
        return LoadSimpleFont(file, dict, index, work, cache);
    }
    if (subtype == "Type3") return LoadType3Font(file, dict, font, work);
    return UnsupportedFont("font:" + std::string(subtype.empty() ? std::string_view("?") : subtype));
}

std::shared_ptr<const PdfFont> FontCache::Load(const PdfFile& file, const PdfValue& entry, const text::FontIndex* index,
                                               PageWork& work) {
    // The index chooses the faces of standard fonts: the same dictionary under another index is
    // another font.
    PdfHash key = file.ValueHash(entry);
    key.hi ^= static_cast<uint64_t>(reinterpret_cast<uintptr_t>(index)) * 0x9E3779B97F4A7C15ull;
    if (auto found = cache_.Find(key)) return found;
    std::shared_ptr<const PdfFont> font = LoadFont(file, entry, index, work, this);
    if (font->Type3() || work.Stopped()) return font;
    const size_t bytes = font->Bytes();
    return cache_.Insert(key, std::move(font), bytes);
}

std::shared_ptr<const FontProgram> FontCache::FindProgram(const PdfHash& key) {
    std::lock_guard<std::mutex> lock(programsMutex_);
    const auto found = programs_.find(key);
    return found != programs_.end() ? found->second.lock() : nullptr;
}

void FontCache::KeepProgram(const PdfHash& key, const std::shared_ptr<const FontProgram>& program) {
    std::lock_guard<std::mutex> lock(programsMutex_);
    // What fonts no longer hold goes once it may be half of all.
    if (programs_.size() >= 2 * alive_) {
        for (auto it = programs_.begin(); it != programs_.end();) {
            it = it->second.expired() ? programs_.erase(it) : std::next(it);
        }
        alive_ = std::max<size_t>(programs_.size(), 64);
    }
    programs_[key] = program;
}

FontCache& SharedFontCache() {
    static FontCache cache;
    return cache;
}

} // namespace rgui::pdf
