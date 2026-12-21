// SPDX-License-Identifier: Apache-2.0
// A 64-bit hash of bytes for the doc module's caches, eight bytes a step. Not for hostile keys: whoever
// takes equal hashes for equal content compares the content too, or keys a cache of pictures only.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace rgui::doc {

inline uint64_t HashBytes(std::string_view bytes, uint64_t seed = 0x243F6A8885A308D3ull) {
    constexpr uint64_t kMultiplier = 0x9E3779B97F4A7C15ull;
    uint64_t hash = seed ^ bytes.size() * kMultiplier;
    size_t i = 0;
    for (; i + 8 <= bytes.size(); i += 8) {
        uint64_t word;
        std::memcpy(&word, bytes.data() + i, 8);
        hash = (hash ^ word) * kMultiplier;
        hash ^= hash >> 32;
    }
    uint64_t tail = 0;
    if (i < bytes.size()) std::memcpy(&tail, bytes.data() + i, bytes.size() - i);
    hash = (hash ^ tail) * kMultiplier;
    return hash ^ hash >> 29;
}

} // namespace rgui::doc
