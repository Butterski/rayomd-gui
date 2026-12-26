// SPDX-License-Identifier: Apache-2.0
// Numbers of picture files, their most significant byte first.
#pragma once

#include <cstdint>

namespace rgui::pdf {

inline uint32_t Be16(const uint8_t* p) { return uint32_t(p[0]) << 8 | p[1]; }
inline uint32_t Be32(const uint8_t* p) { return Be16(p) << 16 | Be16(p + 2); }

} // namespace rgui::pdf
