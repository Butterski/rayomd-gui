// SPDX-License-Identifier: Apache-2.0
// CMaps (ISO 32000-1 sections 9.7.5 and 9.10.3, Adobe Technical Note #5014): how the bytes of a string
// part into codes, and what each code stands for, a CID or, in a /ToUnicode map, a code point. After
// the CMap reader of RayoPDF (src/text/cmap.cpp, commit 90736c6), which has the same authors.
#pragma once

#include "pdf/code_table.h"
#include "pdf/pagework.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

namespace rgui::pdf {

class CMap {
public:
    // Codes of two bytes, no mapping.
    CMap();
    // The codes of the predefined CMaps in Unicode, whose code points they are read as, those beyond U+FFFF
    // with `pairs` only; and in Windows' Shift-JIS.
    static std::shared_ptr<const CMap> Unicode(bool pairs);
    static std::shared_ptr<const CMap> ShiftJis();

    // Reads a CMap's stream: codespaceranges, cidchars, cidranges, bfchars, bfranges, /WMode and usecmap.
    // What cannot be read is passed over, and codes beyond CodeTable's; false when `work` ran out. A code
    // that stands for several code points maps to none. `base` is the CMap that usecmap names, a view of
    // `data`; empty for none.
    bool Read(std::string_view data, PageWork& work, std::string_view& base);
    // Maps every code of two bytes that has no mapping to itself; false when `work` ran out.
    bool AddIdentity(PageWork& work);

    // The code at `at`, which moves past it, as long as its first byte says: false at the end, a partial
    // code included.
    bool Next(std::string_view bytes, size_t& at, uint32_t& code) const {
        if (at >= bytes.size()) return false;
        const size_t length = lengths_[static_cast<uint8_t>(bytes[at])];
        if (length > bytes.size() - at) {
            at = bytes.size();
            return false;
        }
        code = 0;
        for (const size_t end = at + length; at < end; at++) code = code << 8 | static_cast<uint8_t>(bytes[at]);
        if (pairs_ && length == 4) code = 0x10000 + ((code >> 16 & 0x3FF) << 10) + (code & 0x3FF);
        return true;
    }
    // What `code` maps to, 0 for nothing.
    uint32_t Of(uint32_t code) const { return map_.Of(code); }
    const CodeTable<uint32_t>& Map() const { return map_; }

    bool vertical = false;

    size_t Bytes() const { return map_.Bytes(); }

private:
    enum class Section : uint8_t { None, Codespace, Char, Range };
    static Section SectionOf(std::string_view keyword);
    // Adds the codes `low` to `high`, mapped to `to` on.
    bool Add(uint64_t low, uint64_t high, uint32_t to, PageWork& work);
    void AddCodespace(std::string_view low, std::string_view high, uint8_t (&lengths)[256]);

    CodeTable<uint32_t> map_;
    uint8_t lengths_[256];  // of the codes that begin with a byte
    bool pairs_ = false;    // codes of four bytes are surrogates
};

// The code point of a code of Windows' Shift-JIS, of one byte or two; 0 for none.
uint32_t ShiftJisCodePoint(uint32_t code);

} // namespace rgui::pdf
