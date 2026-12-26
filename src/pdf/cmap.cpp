// SPDX-License-Identifier: Apache-2.0
#include "pdf/cmap.h"

#include "pdf/syntax.h"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace rgui::pdf {
namespace {

#include "pdf/cp932.inc"

// What reading a byte of a CMap and mapping a code cost, in PageWork's units.
constexpr uint64_t kByteUnits = 40, kCodeUnits = 12;
constexpr uint32_t kNone = 0xFFFFFFFFu;

// The code a string of one to four bytes is; false for others.
bool CodeOf(const PdfValue& value, uint32_t& code) {
    const std::string_view bytes = value.String();
    if (!value.IsString() || bytes.empty() || bytes.size() > 4) return false;
    code = 0;
    for (const char c : bytes) code = code << 8 | static_cast<uint8_t>(c);
    return true;
}

// Where a code is mapped to: a CID, or the one code point of a string in UTF-16; kNone for neither.
uint32_t TargetOf(const PdfValue& value) {
    if (value.IsNumber()) {
        const int64_t cid = value.Int(-1);
        return cid >= 0 && cid <= 0xFFFF ? static_cast<uint32_t>(cid) : kNone;
    }
    uint32_t code = 0;
    if (!CodeOf(value, code)) return kNone;
    if (value.String().size() <= 2) return code;
    const uint32_t high = code >> 16, low = code & 0xFFFF;
    const bool pair = value.String().size() == 4 && high >= 0xD800 && high <= 0xDBFF && low >= 0xDC00 && low <= 0xDFFF;
    return pair ? 0x10000 + ((high - 0xD800) << 10) + (low - 0xDC00) : kNone;
}

} // namespace

CMap::CMap() {
    std::fill(std::begin(lengths_), std::end(lengths_), uint8_t(2));
}

CMap::Section CMap::SectionOf(std::string_view keyword) {
    if (keyword == "begincodespacerange") return Section::Codespace;
    if (keyword == "begincidchar" || keyword == "beginbfchar") return Section::Char;
    if (keyword == "begincidrange" || keyword == "beginbfrange") return Section::Range;
    return Section::None;
}

bool CMap::Add(uint64_t low, uint64_t high, uint32_t to, PageWork& work) {
    high = std::min<uint64_t>(high, CodeTable<uint32_t>::kCodes - 1);
    if (to == kNone || low > high) return true;
    if (!work.Decode((high - low + 1) * kCodeUnits)) return false;
    for (uint64_t code = low; code <= high; code++) map_.At(static_cast<uint32_t>(code)) = to++;
    return true;
}

void CMap::AddCodespace(std::string_view low, std::string_view high, uint8_t (&lengths)[256]) {
    if (low.empty() || low.size() > 4 || low.size() != high.size()) return;
    const uint8_t length = static_cast<uint8_t>(low.size());
    // Where the first bytes of ranges are the same the shorter codes count.
    for (size_t b = static_cast<uint8_t>(low[0]); b <= static_cast<uint8_t>(high[0]); b++) {
        if (lengths[b] == 0 || length < lengths[b]) lengths[b] = length;
    }
}

std::shared_ptr<const CMap> CMap::Unicode(bool pairs) {
    auto map = std::make_shared<CMap>();
    map->pairs_ = pairs;
    if (pairs) std::fill(map->lengths_ + 0xD8, map->lengths_ + 0xDC, uint8_t(4));
    return map;
}

std::shared_ptr<const CMap> CMap::ShiftJis() {
    auto map = std::make_shared<CMap>();
    for (size_t b = 0; b < 256; b++) map->lengths_[b] = (b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xFC) ? 2 : 1;
    return map;
}

bool CMap::AddIdentity(PageWork& work) {
    constexpr uint32_t kTwoByteCodes = 0x10000;
    if (!work.Decode(kTwoByteCodes * kCodeUnits)) return false;
    for (uint32_t code = 0; code < kTwoByteCodes; code++) {
        if (uint32_t& to = map_.At(code); to == 0) to = code;
    }
    return true;
}

bool CMap::Read(std::string_view data, PageWork& work, std::string_view& base) {
    base = {};
    if (!work.Decode(data.size() * kByteUnits)) return false;
    uint8_t lengths[256] = {};
    PdfArena arena;
    syntax::Builder builder(arena);
    syntax::Cursor cursor;
    cursor.data = data;
    Section section = Section::None;
    // The values since the last keyword or entry; of three, the last ones outside sections.
    PdfValue values[3];
    size_t count = 0;
    while (syntax::SkipSpace(cursor), !cursor.AtEnd()) {
        if (!work.Poll()) return false;
        const size_t start = cursor.pos;
        PdfValue value;
        if (!syntax::ParseValue(cursor, syntax::Mode::Content, 0, builder, value)) {
            // A keyword, or what is no value: passed over as far as it was read, so that no byte is read twice.
            cursor.pos = std::max(cursor.pos, start + 1);
            const std::string_view keyword = data.substr(start, cursor.pos - start);
            if (keyword == "usecmap" && count > 0 && values[count - 1].IsName()) {
                // The name is read again: the arena's copy does not last.
                const size_t slash = data.rfind('/', start);
                base = data.substr(slash + 1, values[count - 1].Name().size());
            } else if (keyword == "def" && count > 1 && values[count - 2].IsName("WMode")) {
                vertical = values[count - 1].Int(0) == 1;
            }
            section = SectionOf(keyword);
            count = 0;
            arena.Reset();
            continue;
        }
        if (section == Section::None && count == std::size(values)) {
            std::copy(values + 1, values + count, values);
            count--;
        }
        values[count++] = value;
        if (section == Section::None || count < (section == Section::Range ? 3u : 2u)) continue;
        uint32_t low = 0, high = 0;
        if (section == Section::Codespace) {
            AddCodespace(values[0].String(), values[1].String(), lengths);
        } else if (!CodeOf(values[0], low)) {
            // Nothing to map.
        } else if (section == Section::Char) {
            if (!Add(low, low, TargetOf(values[1]), work)) return false;
        } else if (!CodeOf(values[1], high)) {
            // The same.
        } else if (values[2].IsArray()) {
            uint64_t code = low;
            for (const PdfValue& item : values[2].Array()) {
                if (code > high || !Add(code, code, TargetOf(item), work)) break;
                code++;
            }
        } else if (!Add(low, high, TargetOf(values[2]), work)) {
            return false;
        }
        count = 0;
        arena.Reset();
    }
    // First bytes that begin no code are passed over as far as the shortest code goes.
    uint8_t shortest = 0;
    for (const uint8_t length : lengths) {
        if (length != 0 && (shortest == 0 || length < shortest)) shortest = length;
    }
    if (shortest == 0) return !work.Stopped();
    std::memcpy(lengths_, lengths, sizeof lengths_);
    std::replace(std::begin(lengths_), std::end(lengths_), uint8_t(0), shortest);
    return !work.Stopped();
}

uint32_t ShiftJisCodePoint(uint32_t code) {
    constexpr uint32_t kFirstLead = 0x81, kFirstTrail = 0x40;
    if (code < 0x80) return code;
    if (code >= 0xA1 && code <= 0xDF) return 0xFF61 + code - 0xA1;
    const uint32_t lead = (code >> 8) - kFirstLead, trail = (code & 0xFF) - kFirstTrail;
    if (lead >= std::size(kCp932Rows) || kCp932Rows[lead] == 0xFF || trail >= std::size(kCp932[0])) return 0;
    return kCp932[kCp932Rows[lead]][trail];
}

} // namespace rgui::pdf
