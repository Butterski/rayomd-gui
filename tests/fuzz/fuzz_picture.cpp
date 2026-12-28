// SPDX-License-Identifier: Apache-2.0
// The pictures of a package: type, size and pixels, whole and reduced.
#include "harness.h"

#include "doc/pictures.h"

#include <cstring>
#include <string_view>

namespace rgui::fuzz {
namespace {

void CheckImage(const gfx::Image& image) {
    if (image.width <= 0 || image.height <= 0) Fail("a picture without pixels");
    if (image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) Fail("the pixel count");
    bool opaque = true;
    for (const uint32_t pixel : image.pixels) {
        const uint32_t alpha = pixel >> 24;
        opaque = opaque && alpha == 255;
        if ((pixel >> 16 & 0xFF) > alpha || (pixel >> 8 & 0xFF) > alpha || (pixel & 0xFF) > alpha) {
            Fail("a pixel is not premultiplied");
        }
    }
    if (image.opaque && !opaque) Fail("an opaque picture is not");
}

} // namespace

int FuzzPicture(const uint8_t* data, size_t size) {
    const std::string_view bytes(reinterpret_cast<const char*>(data), size);
    const doc::PictureType type = doc::TypeOf(bytes);
    int width = 0, height = 0;
    const uint8_t turn = doc::PictureTurn(bytes);
    if (turn < 1 || turn > 8 || (turn > 1 && type != doc::PictureType::Jpeg)) Fail("an orientation of no photo");
    const bool sized = doc::PictureSize(bytes, width, height, turn);
    if (sized && (type == doc::PictureType::Unknown || width <= 0 || height <= 0)) Fail("a size of no picture");
    // The largest pictures take a second each to check.
    if (sized && static_cast<uint64_t>(width) * static_cast<uint64_t>(height) > uint64_t(1) << 22) return 0;

    gfx::Image whole;
    const bool decoded = doc::DecodePicture(bytes, 0, 0, whole, turn);
    if (decoded) {
        if (!sized || whole.width != width || whole.height != height) Fail("PictureSize differs from the decoded size");
        CheckImage(whole);
    }
    for (const int side : {1, 7}) {
        gfx::Image image;
        const bool reduced = doc::DecodePicture(bytes, side, side, image, turn);
        // An eighth of a progressive JPEG needs its first scans only: damage in the others does not show.
        if (reduced != decoded && !(reduced && type == doc::PictureType::Jpeg)) Fail("a reduced picture decodes otherwise");
        if (!reduced) continue;
        CheckImage(image);
        if (image.width > width || image.height > height) Fail("a reduced picture is larger");
        if ((image.width < side && image.width < width) || (image.height < side && image.height < height)) {
            Fail("a picture reduced too far");
        }
    }
    return 0;
}

} // namespace rgui::fuzz
