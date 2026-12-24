// SPDX-License-Identifier: Apache-2.0
#include "doc/pictures.h"
#include "doc_testing.h"
#include "runner.h"

#include "common/crc32.h"
#include "common/file_io.h"
#include "core/flate.h"
#include "core/png_filter.h"
#include "gfx/surface.h"
#include "pdf/images.h"
#include "pdf/jpeg.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

using rgui::doc::DecodeGif;
using rgui::doc::DecodePicture;
using rgui::doc::PictureSize;
using rgui::doc::PictureType;
using rgui::doc::TypeOf;
using rgui::gfx::Image;
using rgui::gfx::PackArgb;

namespace {

uint32_t Random(uint32_t& state) {
    state = state * 1103515245 + 12345;
    return state >> 16;
}

// ---- PNG ----------------------------------------------------------------------------------------

void Put32(std::string& out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>(value >> shift & 0xFF);
}

void Chunk(std::string& out, const char* type, std::string_view body) {
    Put32(out, static_cast<uint32_t>(body.size()));
    const size_t at = out.size();
    out.append(type).append(body);
    Put32(out, RayoMd::Crc32(reinterpret_cast<const uint8_t*>(out.data()) + at, out.size() - at));
}

// An image's samples and how a PNG of it is written.
struct Png {
    size_t width = 0, height = 0;
    int depth = 8, color = 2;
    std::vector<uint16_t> samples;   // by row, pixel and channel
    std::string palette;
    std::string transparency;
    size_t idat = SIZE_MAX;   // the bytes of an IDAT chunk

    size_t Channels() const { return color == 2 ? 3 : color == 4 ? 2 : color == 6 ? 4 : 1; }

    std::string Write(bool interlaced) const {
        struct Pass {
            size_t x, y, dx, dy;
        };
        std::vector<Pass> passes = {{0, 0, 1, 1}};
        if (interlaced) {
            passes = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
        }
        const size_t bpp = std::max<size_t>(1, Channels() * static_cast<size_t>(depth) / 8);
        std::string raw;
        int filter = 0;
        for (const Pass& pass : passes) {
            std::vector<uint8_t> up, row, filtered;
            for (size_t y = pass.y; y < height; y += pass.dy) {
                row.clear();
                unsigned bits = 0, buffer = 0;
                for (size_t x = pass.x; x < width; x += pass.dx) {
                    for (size_t c = 0; c < Channels(); c++) {
                        buffer = buffer << depth | samples[(y * width + x) * Channels() + c];
                        for (bits += static_cast<unsigned>(depth); bits >= 8; bits -= 8) {
                            row.push_back(static_cast<uint8_t>(buffer >> (bits - 8)));
                        }
                    }
                }
                if (bits) row.push_back(static_cast<uint8_t>(buffer << (8 - bits)));
                if (row.empty()) continue;
                up.resize(row.size());
                filtered.resize(row.size());
                TinyPdf::Internal::FilterPngRowScalar(filter, row.data(), up.data(), row.size(), bpp, filtered.data());
                raw += static_cast<char>(filter);
                raw.append(reinterpret_cast<const char*>(filtered.data()), filtered.size());
                filter = (filter + 1) % 5;
                up = row;
            }
        }
        std::vector<uint8_t> packed(RayoMd::Flate::ZlibBound(raw.size()));
        RayoMd::Flate::Scratch scratch;
        const size_t size = RayoMd::Flate::ZlibCompress(raw, packed.data(), scratch);
        const std::string_view data(reinterpret_cast<const char*>(packed.data()), size);
        std::string out("\x89PNG\r\n\x1A\n", 8);
        std::string header;
        Put32(header, static_cast<uint32_t>(width));
        Put32(header, static_cast<uint32_t>(height));
        for (const int value : {depth, color, 0, 0, interlaced ? 1 : 0}) header += static_cast<char>(value);
        Chunk(out, "IHDR", header);
        if (!palette.empty()) Chunk(out, "PLTE", palette);
        if (!transparency.empty()) Chunk(out, "tRNS", transparency);
        for (size_t at = 0; at < data.size(); at += std::min(idat, data.size() - at)) {
            Chunk(out, "IDAT", data.substr(at, idat));
        }
        Chunk(out, "IEND", {});
        return out;
    }
};

Png MakePng(size_t width, size_t height, int color, int depth, bool transparent, uint32_t seed) {
    Png png;
    png.width = width;
    png.height = height;
    png.color = color;
    png.depth = depth;
    for (size_t i = 0; i < width * height * png.Channels(); i++) {
        png.samples.push_back(static_cast<uint16_t>(Random(seed) & ((1u << depth) - 1)));
    }
    if (color == 3) {
        for (size_t i = 0; i < size_t(3) << depth; i++) png.palette += static_cast<char>(Random(seed));
    }
    if (!transparent) return png;
    if (color == 3) {
        png.transparency = std::string("\x00\x80", 2);
    } else {
        // The first pixel's colour.
        for (size_t c = 0; c < png.Channels(); c++) {
            png.transparency += static_cast<char>(png.samples[c] >> 8);
            png.transparency += static_cast<char>(png.samples[c]);
        }
    }
    return png;
}

bool Same(const Image& a, const Image& b) {
    return a.width == b.width && a.height == b.height && a.pixels == b.pixels && a.opaque == b.opaque;
}

bool AllOpaque(const Image& image) {
    return std::all_of(image.pixels.begin(), image.pixels.end(), [](uint32_t p) { return p >> 24 == 255; });
}

// ---- GIF ----------------------------------------------------------------------------------------

struct Gif {
    size_t screenWidth = 0, screenHeight = 0;
    size_t left = 0, top = 0, width = 0, height = 0;
    unsigned bits = 2;         // the colour table's and the first codes'
    bool local = false;        // the colours in the frame's own table; the global one is all black
    bool interlaced = false;
    int transparent = -1;
    bool clearWhenFull = true;
    std::vector<uint8_t> indices;

    static uint32_t TableColor(unsigned i) {
        return PackArgb(255, static_cast<uint8_t>(i * 37 + 1), static_cast<uint8_t>(i * 91), static_cast<uint8_t>(255 - i));
    }
    uint32_t Color(uint8_t index) const { return index == transparent ? 0 : TableColor(index); }

    std::string Table(bool black) const {
        std::string out;
        for (unsigned i = 0; i < 1u << bits; i++) {
            const uint32_t color = black ? 0 : TableColor(i);
            for (const int shift : {16, 8, 0}) out += static_cast<char>(color >> shift & 0xFF);
        }
        return out;
    }

    std::vector<size_t> RowOrder() const {
        std::vector<size_t> rows;
        const std::pair<size_t, size_t> passes[] = {{0, 8}, {4, 8}, {2, 4}, {1, 2}};
        if (interlaced) {
            for (const auto& [start, step] : passes) {
                for (size_t y = start; y < height; y += step) rows.push_back(y);
            }
        } else {
            for (size_t y = 0; y < height; y++) rows.push_back(y);
        }
        return rows;
    }

    std::string Codes() const {
        std::string out;
        uint32_t buffer = 0;
        unsigned count = 0;
        const unsigned first = std::max(2u, bits);
        const unsigned clear = 1u << first;
        unsigned size = first + 1, next = clear + 2;
        std::map<std::pair<unsigned, uint8_t>, unsigned> table;
        const auto put = [&](unsigned code) {
            buffer |= code << count;
            for (count += size; count >= 8; count -= 8, buffer >>= 8) out += static_cast<char>(buffer & 0xFF);
        };
        put(clear);
        unsigned current = 4096;
        for (const size_t y : RowOrder()) {
            for (size_t x = 0; x < width; x++) {
                const uint8_t index = indices[y * width + x];
                if (current == 4096) {
                    current = index;
                    continue;
                }
                const auto found = table.find({current, index});
                if (found != table.end()) {
                    current = found->second;
                    continue;
                }
                put(current);
                if (next < 4096) {
                    table[{current, index}] = next;
                    if (next++ == 1u << size) size++;
                } else if (clearWhenFull) {
                    put(clear);
                    table.clear();
                    size = first + 1;
                    next = clear + 2;
                }
                current = index;
            }
        }
        put(current);
        if (next == 1u << size && size < 12) size++;
        put(clear + 1);
        if (count) out += static_cast<char>(buffer & 0xFF);
        return out;
    }

    std::string Write() const {
        std::string out = "GIF89a";
        const auto put16 = [&](size_t value) {
            out += static_cast<char>(value & 0xFF);
            out += static_cast<char>(value >> 8);
        };
        put16(screenWidth);
        put16(screenHeight);
        out += static_cast<char>(0x80 | (bits - 1));
        out.append(2, '\0');
        out += Table(local);
        out += std::string("\x21\xFF\x0BNETSCAPE2.0\x03\x01\x00\x00\x00", 19);
        if (transparent >= 0) out += std::string("\x21\xF9\x04\x01\x00\x00", 6) + static_cast<char>(transparent) + '\0';
        out += '\x2C';
        for (const size_t value : {left, top, width, height}) put16(value);
        out += static_cast<char>((local ? 0x80 | (bits - 1) : 0) | (interlaced ? 0x40 : 0));
        if (local) out += Table(false);
        out += static_cast<char>(std::max(2u, bits));
        const std::string codes = Codes();
        for (size_t at = 0; at < codes.size(); at += 255) {
            const std::string block = codes.substr(at, 255);
            out += static_cast<char>(block.size());
            out += block;
        }
        out += '\0';
        return out + '\x3B';
    }

    rgui::gfx::PixelVector Pixels() const {
        rgui::gfx::PixelVector out(screenWidth * screenHeight, 0);
        for (size_t y = 0; y < height; y++) {
            for (size_t x = 0; x < width; x++) {
                if (left + x >= screenWidth || top + y >= screenHeight) continue;
                out[(top + y) * screenWidth + left + x] = Color(indices[y * width + x]);
            }
        }
        return out;
    }
};

Gif MakeGif(size_t width, size_t height, unsigned bits, uint32_t seed) {
    Gif gif;
    gif.screenWidth = gif.width = width;
    gif.screenHeight = gif.height = height;
    gif.bits = bits;
    for (size_t i = 0; i < width * height; i++) {
        // Runs in some rows, noise in others.
        const bool run = (i / width) % 3 == 0;
        gif.indices.push_back(static_cast<uint8_t>((run ? i / 11 : Random(seed)) & ((1u << bits) - 1)));
    }
    return gif;
}

void CheckGif(const Gif& gif) {
    Image image;
    CHECK(DecodeGif(gif.Write(), image));
    CHECK_EQ(image.width, static_cast<int>(gif.screenWidth));
    CHECK_EQ(image.height, static_cast<int>(gif.screenHeight));
    CHECK(image.pixels == gif.Pixels());
    CHECK_EQ(image.opaque, AllOpaque(image));
}

std::string Jpeg(const char* name) {
    std::string bytes;
    CHECK(RayoMd::File::ReadAll(std::filesystem::path(rgui::test::SourceDir()) / "tests/data/jpeg" / name, 1u << 20, bytes));
    return bytes;
}

} // namespace

RGUI_TEST("doc.pictures.type") {
    CHECK_EQ(TypeOf(MakePng(1, 1, 2, 8, false, 1).Write(false)), PictureType::Png);
    CHECK_EQ(TypeOf(Jpeg("444.jpg")), PictureType::Jpeg);
    CHECK_EQ(TypeOf("GIF87a"), PictureType::Gif);
    CHECK_EQ(TypeOf(MakeGif(1, 1, 1, 1).Write()), PictureType::Gif);
    CHECK_EQ(TypeOf(std::string_view("RIFF\x10\0\0\0WEBPVP8 ", 16)), PictureType::Webp);
    for (const char* svg : {"<svg>", "<svg xmlns=\"x\"/>", "\xEF\xBB\xBF \n<svg\n>", "<svg:svg xmlns:svg='x'/>",
                            "<?xml version=\"1.0\"?>\n<!-- <html> -->\n<!DOCTYPE svg PUBLIC \"-//W3C//DTD SVG>\" \"x\">\r\n<svg/>",
                            "<!DOCTYPE svg [<!ENTITY a \"]>\"> <!ENTITY b 'c'>]><svg/>", "<?xml-stylesheet href='a'?><svg />"}) {
        CHECK_EQ(TypeOf(svg), PictureType::Svg);
    }
    for (const char* other : {"", "<", "<svg", "<svgx>", "<html><svg/></html>", "svg", "<!-- <svg>", "<?xml <svg>",
                              "<!DOCTYPE svg [<svg>", "<:svg>", "<svg:g>", "BM", "GIF88a", "RIFF1234WAVE", "\xFF\xD8", "\x89PNG\r\n"}) {
        CHECK_EQ(TypeOf(other), PictureType::Unknown);
    }
}

RGUI_TEST("doc.pictures.png") {
    // Known pixels: straight alpha premultiplied, 16 bits cut to 8, low depths spread over 0 to 255.
    Png png;
    png.width = 2;
    png.height = 1;
    png.color = 6;
    png.samples = {200, 100, 50, 128, 1, 2, 3, 255};
    Image image;
    for (const bool interlaced : {false, true}) {
        CHECK(DecodePicture(png.Write(interlaced), 0, 0, image));
        CHECK(image.pixels == rgui::gfx::PixelVector({rgui::gfx::Premultiply(200, 100, 50, 128), PackArgb(255, 1, 2, 3)}));
        CHECK(!image.opaque);
    }
    png.color = 0;
    png.depth = 2;
    png.samples = {1, 3};
    for (const bool interlaced : {false, true}) {
        CHECK(DecodePicture(png.Write(interlaced), 0, 0, image));
        CHECK(image.pixels == rgui::gfx::PixelVector({PackArgb(255, 85, 85, 85), PackArgb(255, 255, 255, 255)}));
        CHECK(image.opaque);
    }

    // Every colour type and depth, interlaced against not (the engine's decoder), at sizes that leave
    // passes empty.
    const std::pair<int, int> kinds[] = {{0, 1}, {0, 2}, {0, 4}, {0, 8}, {0, 16}, {2, 8}, {2, 16}, {3, 1}, {3, 2}, {3, 4}, {3, 8},
                                         {4, 8}, {4, 16}, {6, 8}, {6, 16}};
    for (const auto& [color, depth] : kinds) {
        for (const bool transparent : {false, true}) {
            if (transparent && color >= 4) continue;
            for (const auto& [width, height] : {std::pair<size_t, size_t>{37, 29}, {8, 8}, {1, 1}, {4, 3}, {5, 1}, {1, 9}, {2, 5}}) {
                Png made = MakePng(width, height, color, depth, transparent, static_cast<uint32_t>(color * 100 + depth));
                Image whole, interlaced;
                CHECK(DecodePicture(made.Write(false), 0, 0, whole));
                made.idat = width == 8 ? 7 : SIZE_MAX;   // and in many chunks
                const std::string bytes = made.Write(true);
                CHECK(DecodePicture(bytes, 0, 0, interlaced));
                CHECK(Same(whole, interlaced));
                CHECK_EQ(interlaced.opaque, AllOpaque(interlaced));
                int w = 0, h = 0;
                CHECK(PictureSize(bytes, w, h));
                CHECK(w == whole.width && h == whole.height);
            }
        }
    }

    // Longer than the engine's decoder takes.
    for (const bool wide : {false, true}) {
        const Png strip = MakePng(wide ? 20000 : 3, wide ? 3 : 20000, 2, 8, false, 5);
        CHECK(DecodePicture(strip.Write(false), 0, 0, image));
        CHECK_EQ(image.pixels.size(), size_t(60000));
        uint32_t last = 0xFF;
        for (size_t c = strip.samples.size() - 3; c < strip.samples.size(); c++) last = last << 8 | strip.samples[c];
        CHECK_EQ(image.pixels.back(), last);
        Image interlaced;
        CHECK(DecodePicture(strip.Write(true), 0, 0, interlaced));
        CHECK(Same(image, interlaced));
    }
}

RGUI_TEST("doc.pictures.png_damaged") {
    for (const bool interlaced : {false, true}) {
        const std::string bytes = MakePng(9, 7, 3, 4, true, 3).Write(interlaced);
        Image whole;
        CHECK(DecodePicture(bytes, 0, 0, whole));
        for (size_t size = 0; size < bytes.size(); size++) {
            Image image;
            image.width = -1;
            if (DecodePicture(std::string_view(bytes).substr(0, size), 0, 0, image)) CHECK(Same(image, whole));
            else CHECK(image.width == -1 && image.pixels.empty());   // left alone
        }
        // An index past the palette.
        Png shortPalette = MakePng(9, 7, 3, 4, false, 3);
        shortPalette.palette.resize(6);
        Image image;
        CHECK(!DecodePicture(shortPalette.Write(interlaced), 0, 0, image));
        shortPalette.palette.clear();
        CHECK(!DecodePicture(shortPalette.Write(interlaced), 0, 0, image));
        // Sizes and kinds that are none; the size in the header is read without the pixels.
        const auto with = [&](size_t at, std::string_view value) {
            std::string changed = bytes;
            changed.replace(at, value.size(), value);
            return changed;
        };
        int w = 0, h = 0;
        for (const std::string& bad : {with(16, std::string(4, '\0')), with(20, "\xFF\xFF\xFF\xFF"), with(24, "\x03"),
                                       with(25, "\x05"), with(26, "\x01"), with(27, "\x01"), with(28, "\x02"), with(12, "IDAT")}) {
            CHECK(!PictureSize(bad, w, h));
            CHECK(!DecodePicture(bad, 0, 0, image));
        }
        // More pixels than are decoded, or than the data can hold.
        const std::string huge = with(16, std::string_view("\x00\x01\x00\x00\x00\x01\x00\x00", 8));
        CHECK(PictureSize(huge, w, h));
        CHECK_EQ(w, 65536);
        CHECK(!DecodePicture(huge, 0, 0, image));
        CHECK(!DecodePicture(with(16, std::string_view("\x00\x00\x10\x00\x00\x00\x10\x00", 8)), 0, 0, image));
    }
}

RGUI_TEST("doc.pictures.reduced") {
    const std::string png = MakePng(65, 48, 6, 8, false, 9).Write(false);
    Image whole, image;
    CHECK(DecodePicture(png, 0, 0, whole));
    const auto check = [&](int width, int height, int shift) {
        CHECK(DecodePicture(png, width, height, image));
        CHECK(Same(image, rgui::pdf::ReduceImage(whole, shift)));
    };
    check(65, 48, 0);
    check(34, 24, 0);
    check(33, 24, 1);
    check(10, 10, 2);
    check(1, 1, 6);
    check(500, 500, 0);
    check(10, 0, 0);

    // A JPEG is decoded reduced, then reduced further.
    const std::string jpeg = Jpeg("420-restart-rows.jpg");
    CHECK(DecodePicture(jpeg, 0, 0, whole));
    int w = 0, h = 0;
    CHECK(PictureSize(jpeg, w, h));
    CHECK(w == whole.width && h == whole.height && whole.opaque);
    Image decoded;
    CHECK(rgui::pdf::DecodeJpeg(reinterpret_cast<const uint8_t*>(jpeg.data()), jpeg.size(), decoded, nullptr, 3));
    CHECK(DecodePicture(jpeg, (w + 7) / 8, (h + 7) / 8, image));
    CHECK(Same(image, decoded));
    CHECK(DecodePicture(jpeg, (w + 15) / 16, (h + 15) / 16, image));
    CHECK(Same(image, rgui::pdf::ReduceImage(decoded, 1)));

    Gif gif = MakeGif(40, 40, 3, 4);
    CHECK(DecodePicture(gif.Write(), 0, 0, whole));
    CHECK(DecodePicture(gif.Write(), 10, 10, image));
    CHECK(Same(image, rgui::pdf::ReduceImage(whole, 2)));

    for (const char* other : {"<svg/>", "RIFF1234WEBPVP8 ", "", "text"}) {
        CHECK(!PictureSize(other, w, h));
        CHECK(!DecodePicture(other, 0, 0, image));
    }
    CHECK(!DecodePicture(Jpeg("arithmetic.jpg"), 0, 0, image));
}

// A photo turned as each orientation says, whole and reduced: every pixel where the unturned picture has it.
RGUI_TEST("doc.pictures.turned") {
    std::string jpeg;
    CHECK(RayoMd::File::ReadAll(std::filesystem::path(rgui::test::SourceDir()) / "tests" / "data" / "jpeg" / "444.jpg", 1u << 24, jpeg));
    int w = 0, h = 0;
    CHECK(PictureSize(jpeg, w, h));
    CHECK(w != h);
    CHECK_EQ(int(rgui::doc::PictureTurn(jpeg)), 1);
    CHECK_EQ(int(rgui::doc::PictureTurn("GIF89a")), 1);
    CHECK_EQ(int(rgui::doc::PictureTurn(rgui::test::WithOrientation(jpeg, 9))), 1);
    for (int turn = 1; turn <= 8; turn++) {
        const std::string turned = rgui::test::WithOrientation(jpeg, turn);
        CHECK_EQ(int(rgui::doc::PictureTurn(turned)), turn);
        const uint8_t how = static_cast<uint8_t>(turn);
        int across = 0, down = 0;
        CHECK(PictureSize(turned, across, down, how));
        CHECK_EQ(across, turn >= 5 ? h : w);
        CHECK_EQ(down, turn >= 5 ? w : h);
        for (const int part : {1, 2}) {
            Image flat, image;
            CHECK(DecodePicture(jpeg, (w + part - 1) / part, (h + part - 1) / part, flat));
            CHECK(DecodePicture(turned, (across + part - 1) / part, (down + part - 1) / part, image, how));
            CHECK_EQ(image.width, turn >= 5 ? flat.height : flat.width);
            CHECK_EQ(image.height, turn >= 5 ? flat.width : flat.height);
            CHECK(image.opaque);
            bool same = true;
            for (int y = 0; y < image.height && same; y++) {
                for (int x = 0; x < image.width && same; x++) {
                    // Where the pixel is in the file: EXIF names the sides that its first row and column are on.
                    const int right = flat.width - 1, bottom = flat.height - 1;
                    const std::pair<int, int> from[9] = {{}, {x, y}, {right - x, y}, {right - x, bottom - y}, {x, bottom - y},
                                                         {y, x}, {y, bottom - x}, {right - y, bottom - x}, {right - y, x}};
                    same = image.pixels[static_cast<size_t>(y * image.width + x)] ==
                           flat.pixels[static_cast<size_t>(from[turn].second * flat.width + from[turn].first)];
                }
            }
            CHECK(same);
        }
    }
}

RGUI_TEST("doc.pictures.gif") {
    for (unsigned bits = 1; bits <= 8; bits++) {
        for (const auto& [width, height] : {std::pair<size_t, size_t>{1, 1}, {3, 2}, {17, 9}, {200, 150}}) {
            Gif gif = MakeGif(width, height, bits, bits);
            CheckGif(gif);
            gif.interlaced = true;
            CheckGif(gif);
            gif.transparent = 1;
            CheckGif(gif);
            gif.local = true;
            gif.clearWhenFull = false;   // the table stays full
            CheckGif(gif);
        }
    }
    // Strings long enough to end in the code they define, over many rows of one pixel.
    Gif flat = MakeGif(1, 5000, 2, 1);
    std::fill(flat.indices.begin(), flat.indices.end(), uint8_t(2));
    CheckGif(flat);

    // A frame inside the screen, across its edges and outside it.
    Gif frame = MakeGif(6, 5, 4, 8);
    frame.screenWidth = 12;
    frame.screenHeight = 10;
    for (const auto& [left, top] : {std::pair<size_t, size_t>{3, 4}, {0, 0}, {9, 8}, {12, 0}, {0, 10}, {60000, 60000}}) {
        frame.left = left;
        frame.top = top;
        CheckGif(frame);
        frame.interlaced = !frame.interlaced;
    }
    // One larger than the screen covers it.
    Gif large = MakeGif(20, 20, 4, 8);
    large.screenWidth = 7;
    large.screenHeight = 6;
    CheckGif(large);
}

RGUI_TEST("doc.pictures.gif_damaged") {
    for (const bool interlaced : {false, true}) {
        Gif gif = MakeGif(23, 19, 4, 2);
        gif.interlaced = interlaced;
        const std::string bytes = gif.Write();
        const rgui::gfx::PixelVector pixels = gif.Pixels();
        const std::vector<size_t> order = gif.RowOrder();
        size_t before = 0;
        for (size_t size = 0; size <= bytes.size(); size++) {
            Image image;
            size_t rows = 0;
            if (DecodeGif(std::string_view(bytes).substr(0, size), image)) {
                CHECK_EQ(image.pixels.size(), pixels.size());
                // The rows that came are right, the others transparent.
                const auto row = [&](const rgui::gfx::PixelVector& from, size_t index) {
                    const auto begin = from.begin() + static_cast<std::ptrdiff_t>(order[index] * gif.width);
                    return std::vector<uint32_t>(begin, begin + static_cast<std::ptrdiff_t>(gif.width));
                };
                while (rows < order.size() && row(image.pixels, rows) == row(pixels, rows)) rows++;
                CHECK(rows > 0);
                for (size_t i = rows; i < order.size(); i++) CHECK(row(image.pixels, i) == std::vector<uint32_t>(gif.width, 0));
                CHECK_EQ(image.opaque, rows == order.size());
            }
            CHECK(rows >= before);
            before = rows;
        }
        CHECK_EQ(before, order.size());
    }
    // Codes that are none yet: the first one, and one after a whole row.
    const std::string header("GIF89a\x02\0\x02\0\x80\0\0\1\2\3\4\5\6\x2C\0\0\0\0\x02\0\x02\0\0\x02", 30);
    Image image;
    CHECK(!DecodeGif(header + std::string("\x02\x3C\x00\x00", 4), image));            // clear, 7
    CHECK(DecodeGif(header + std::string("\x02\x04\xF0\x00", 4), image));             // clear, 0, 0, 0, 15
    CHECK(image.pixels == rgui::gfx::PixelVector({0xFF010203, 0xFF010203, 0, 0}));
    CHECK(!image.opaque);
    // An index past the colour table is transparent.
    CHECK(DecodeGif(header + std::string("\x02\x4C\x0A\x00", 4), image));             // clear, 1, 1, 5 (end)
    CHECK(image.pixels == rgui::gfx::PixelVector({0xFF040506, 0xFF040506, 0, 0}));
    // No colours, no such code size, no frame, a screen of nothing or of too much.
    const auto with = [&](size_t at, std::string_view value) {
        std::string changed = header + std::string("\x02\x04\xF0\x00", 4);
        changed.replace(at, value.size(), value);
        return changed;
    };
    CHECK(DecodeGif(with(0, "GIF87a"), image));
    for (const std::string& bad : {with(10, std::string_view("\0", 1)), with(29, "\x09"), with(29, std::string_view("\0", 1)),
                                   with(19, "\x3B"), with(19, "?"), with(6, std::string_view("\0\0", 2)), with(6, "\xFF\xFF\xFF\xFF"),
                                   with(24, "\xFF\xFF\xFF\xFF"), with(24, std::string_view("\0\0", 2)), header}) {
        CHECK(!DecodeGif(bad, image));
    }
}
