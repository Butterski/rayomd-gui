// SPDX-License-Identifier: Apache-2.0
// The cipher of Type 1 fonts (Adobe Type 1 Font Format, section 7.1).
#pragma once

#include <cstddef>
#include <cstdint>

namespace rgui::pdf {

// A byte at a time: for charstrings, which are short and read as they are run.
class Type1Cipher {
public:
    static constexpr uint16_t kEexec = 55665, kCharstring = 4330;
    static constexpr uint32_t kMultiply = 52845, kAdd = 22719;

    explicit Type1Cipher(uint16_t key) : key_(key) {}
    uint8_t Decrypt(uint8_t c) {
        const uint8_t plain = static_cast<uint8_t>(c ^ key_ >> 8);
        key_ = static_cast<uint16_t>((c + key_) * kMultiply + kAdd);
        return plain;
    }

private:
    uint16_t key_;
};

// Undoes the cipher of `n` bytes in place, `key` being that of the first: the C++ reference, eight and
// sixteen bytes at a time, and the fastest that this CPU runs.
void UndoCipherScalar(uint8_t* text, size_t n, uint16_t key);
void UndoCipherSse2(uint8_t* text, size_t n, uint16_t key);
void UndoCipherAvx2(uint8_t* text, size_t n, uint16_t key);
void UndoCipher(uint8_t* text, size_t n, uint16_t key);

} // namespace rgui::pdf
