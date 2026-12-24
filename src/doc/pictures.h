// SPDX-License-Identifier: Apache-2.0
// The raster pictures of EPUB and DOCX parts into pixels: PNG (the engine's decoder), JPEG (ours) and
// the first frame of a GIF.
#pragma once

#include "gfx/surface.h"

#include <cstdint>
#include <string_view>

namespace rgui::doc {

enum class PictureType : uint8_t { Unknown, Png, Jpeg, Gif, Svg, Webp };
// By its first bytes.
PictureType TypeOf(std::string_view bytes);

// The size in pixels a raster picture's header gives, without decoding it, turned as `turn` says. False for none.
bool PictureSize(std::string_view bytes, int& width, int& height, uint8_t turn = 1);

// How a photo is turned to stand upright: the EXIF orientation of a JPEG, 1 to 8; 1 for any other picture.
uint8_t PictureTurn(std::string_view bytes);
// Whether an EXIF orientation shows a picture's rows as columns.
inline bool SwapsSides(uint8_t turn) { return turn >= 5; }

// Pictures of more pixels than this are not decoded.
inline constexpr uint64_t kMaxPicturePixels = uint64_t(1) << 26;

// Decodes a PNG, JPEG or GIF into `image`, turned as `turn` says (an EXIF orientation), and reduced by whole powers of
// two while it then stays at least `width` by `height` pixels (0: whole), to 1/64 at most. False when it cannot be decoded.
bool DecodePicture(std::string_view bytes, int width, int height, gfx::Image& image, uint8_t turn = 1);

// A GIF's first frame on its background, transparent where it has none. Of data that ends early or is
// malformed the rows before that count. False when it is not a GIF or no row is whole.
bool DecodeGif(std::string_view bytes, gfx::Image& image);

} // namespace rgui::doc
