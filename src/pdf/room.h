// SPDX-License-Identifier: Apache-2.0
// Arrays of plain values too large to be cleared before it is known that they are needed, or written: from malloc, or from
// calloc, whose pages the system clears as they are touched. Empty when there is no memory.
#pragma once

#include <cstddef>
#include <cstdlib>
#include <memory>

namespace rgui::pdf {

struct FreeRoom {
    void operator()(void* room) const { std::free(room); }
};
template <class T>
using Room = std::unique_ptr<T[], FreeRoom>;

template <class T>
Room<T> NewRoom(size_t count) {
    return Room<T>(static_cast<T*>(std::malloc(count * sizeof(T))));
}
template <class T>
Room<T> ClearedRoom(size_t count) {
    return Room<T>(static_cast<T*>(std::calloc(count, sizeof(T))));
}

} // namespace rgui::pdf
