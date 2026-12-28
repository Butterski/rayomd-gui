// SPDX-License-Identifier: Apache-2.0
// text/emoji.h in a build without emoji (RAYOMD_EMOJI=OFF, as the engine's): every character is text, and no font has pictures.
#include "text/emoji.h"

namespace rgui::text {

struct EmojiFace::Impl {};

size_t EmojiLengthAt(std::string_view, size_t) { return 0; }
bool MayHaveEmoji(std::string_view) { return false; }
uint32_t FirstCharacter(std::string_view) { return 0; }
bool EmojiAround(std::string_view, size_t, size_t&, size_t&) { return false; }

std::unique_ptr<EmojiFace> EmojiFace::Open() { return nullptr; }
EmojiFace::~EmojiFace() = default;
float EmojiFace::Advance(std::string_view) { return 0; }
bool EmojiFace::Draw(std::string_view, float, float, Picture&, uint32_t, const std::atomic<bool>*) { return false; }

} // namespace rgui::text
