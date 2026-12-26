// SPDX-License-Identifier: Apache-2.0
// The system's emoji font: any bytes as the file the engine opens, then the emoji of it that the app draws in its own text,
// alone and between cells (text::EmojiFace). What it says and draws stays within its limits.
#include "harness.h"

#include "../emoji_font.h"
#include "common/file_io.h"
#include "core/emoji.h"
#include "text/emoji.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string_view>

namespace rgui::fuzz {

int FuzzEmoji(const uint8_t* data, size_t size) {
    const std::filesystem::path path = std::filesystem::u8path(TempDir()) / "emoji.ttf";
    if (!RayoMd::File::WriteAll(path, std::string_view(reinterpret_cast<const char*>(data), size))) Fail("cannot write the font file");
    const std::unique_ptr<const TinyPdf::Internal::ColorFont> font = TinyPdf::Internal::ColorFont::Open(path.u8string());
    if (!font) return 0;
    TinyPdf::Internal::SetEmojiFont(font.get());
    {
        const std::unique_ptr<text::EmojiFace> face = text::EmojiFace::Open();
        for (const std::string_view emoji : test::kAllEmoji) {
            const float advance = face->Advance(emoji);
            if (!(advance >= 0 && advance <= 4.0f * static_cast<float>(emoji.size()))) Fail("an emoji's advance");
            for (const float room : {0.0f, 17.0f}) {
                text::EmojiFace::Picture picture;
                if (!face->Draw(emoji, 20, room, picture)) continue;
                if (advance <= 0) Fail("a picture of an emoji that is text");
                const gfx::Image& image = picture.image;
                if (image.width < 1 || image.height < 1 || image.width > picture.width || image.height > picture.height || image.width > 768 || image.height > 768 ||
                    image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
                    Fail("a picture's size");
                }
            }
        }
    }
    TinyPdf::Internal::SetEmojiFont(nullptr);
    return 0;
}

} // namespace rgui::fuzz
