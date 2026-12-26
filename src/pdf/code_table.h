// SPDX-License-Identifier: Apache-2.0
// A value for each of up to 1,114,112 codes (CIDs, codes of strings, code points), of which fonts use a
// few stretches: pages of 256 made when a code in them gets a value, so finding one is two loads.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace rgui::pdf {

template <class T>
class CodeTable {
public:
    static constexpr uint32_t kCodes = 0x110000;

    explicit CodeTable(T other = T()) : values_(kPage, other) {}

    // The value of any code; `other` for one that has none.
    const T& Of(uint32_t code) const {
        const uint32_t page = code / kPage;
        return values_[(page < pages_.size() ? pages_[page] : 0u) * kPage + code % kPage];
    }
    // The value of `code`, below kCodes, to be set.
    T& At(uint32_t code) {
        const uint32_t page = code / kPage;
        if (page >= pages_.size()) pages_.resize(page + 1u, 0);
        if (pages_[page] == 0) {
            const T other = values_[0];
            pages_[page] = static_cast<uint16_t>(values_.size() / kPage);
            values_.resize(values_.size() + kPage, other);
        }
        return values_[pages_[page] * kPage + code % kPage];
    }
    bool Empty() const { return pages_.empty(); }
    size_t Bytes() const { return pages_.capacity() * sizeof(uint16_t) + values_.capacity() * sizeof(T); }

private:
    static constexpr uint32_t kPage = 256;

    std::vector<uint16_t> pages_;  // the page of values_ that 256 codes have, 0 for those with none
    std::vector<T> values_;        // the first page is `other` throughout
};

} // namespace rgui::pdf
