// SPDX-License-Identifier: Apache-2.0
#include "doc/pictures.h"

#include "core/form_raster.h"
#include "core/image_info.h"
#include "core/inflate.h"
#include "core/png_filter.h"
#include "gfx/kernels.h"
#include "pdf/images.h"
#include "pdf/jpeg.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace rgui::doc {
namespace {

constexpr std::string_view kPngSignature("\x89PNG\r\n\x1A\n", 8);
constexpr size_t kPngHeaderEnd = 33;        // the signature and IHDR with its CRC
constexpr uint32_t kEnginePngSide = 16384;  // DecodePngPixels refuses a longer side
// DEFLATE's best: matches of 258 bytes from two bits each.
constexpr uint64_t kMaxDeflateRatio = 1032;

const uint8_t* Bytes(std::string_view text) { return reinterpret_cast<const uint8_t*>(text.data()); }
uint32_t Be16(const uint8_t* p) { return static_cast<uint32_t>(p[0] << 8 | p[1]); }
uint32_t Be32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
}
bool IsSpace(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }
bool StartsWith(std::string_view text, std::string_view with) { return text.substr(0, with.size()) == with; }

// Where the DOCTYPE at the start of `text` ends, its declarations passed over; npos when it does not.
size_t DoctypeEnd(std::string_view text) {
    char quote = 0;
    bool declarations = false;
    for (size_t i = 9; i < text.size(); i++) {
        const char c = text[i];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '[') {
            declarations = true;
        } else if (c == ']') {
            declarations = false;
        } else if (c == '>' && !declarations) {
            return i + 1;
        }
    }
    return std::string_view::npos;
}

// Whether the root element is an svg, with or without a prefix.
bool IsSvg(std::string_view text) {
    if (StartsWith(text, "\xEF\xBB\xBF")) text.remove_prefix(3);
    for (;;) {
        size_t skip = 0;
        while (skip < text.size() && IsSpace(text[skip])) skip++;
        text.remove_prefix(skip);
        if (StartsWith(text, "<?")) {
            skip = text.find("?>", 2);
            if (skip == std::string_view::npos) return false;
            text.remove_prefix(skip + 2);
        } else if (StartsWith(text, "<!--")) {
            skip = text.find("-->", 4);
            if (skip == std::string_view::npos) return false;
            text.remove_prefix(skip + 3);
        } else if (StartsWith(text, "<!DOCTYPE") || StartsWith(text, "<!doctype")) {
            skip = DoctypeEnd(text);
            if (skip == std::string_view::npos) return false;
            text.remove_prefix(skip);
        } else {
            break;
        }
    }
    if (!StartsWith(text, "<")) return false;
    const size_t end = text.find_first_of(" \n\t\r/>", 1);
    if (end == std::string_view::npos) return false;
    std::string_view name = text.substr(1, end - 1);
    const size_t colon = name.find(':');
    if (colon != std::string_view::npos && colon > 0) name.remove_prefix(colon + 1);
    return name == "svg";
}

struct PngHeader {
    uint32_t width = 0;
    uint32_t height = 0;
    uint8_t depth = 0;
    uint8_t color = 0;
    bool interlaced = false;
    size_t channels = 0;
    size_t Bits() const { return channels * depth; }
};

// The IHDR, which must come first; false for what PNG does not allow.
bool ReadPngHeader(std::string_view bytes, PngHeader& header) {
    if (bytes.size() < kPngHeaderEnd || !StartsWith(bytes, kPngSignature)) return false;
    const uint8_t* const p = Bytes(bytes);
    if (Be32(p + 8) != 13 || bytes.substr(12, 4) != "IHDR") return false;
    header.width = Be32(p + 16);
    header.height = Be32(p + 20);
    header.depth = p[24];
    header.color = p[25];
    constexpr uint32_t kMax = static_cast<uint32_t>(std::numeric_limits<int>::max());
    if (header.width == 0 || header.height == 0 || header.width > kMax || header.height > kMax) return false;
    if (p[26] != 0 || p[27] != 0 || p[28] > 1) return false;
    header.interlaced = p[28] == 1;
    static constexpr uint8_t kChannels[7] = {1, 0, 3, 1, 2, 0, 4};
    if (header.color > 6 || kChannels[header.color] == 0) return false;
    header.channels = kChannels[header.color];
    switch (header.depth) {
    case 8: return true;
    case 16: return header.color != 3;
    case 1: case 2: case 4: return header.color == 0 || header.color == 3;
    default: return false;
    }
}

// A PNG's palette, transparency and image data.
struct PngChunks {
    uint32_t palette[256] = {};
    size_t paletteSize = 0;
    bool key = false;       // samples equal to `keys` are transparent
    uint32_t keys[3] = {};
    std::string_view data;  // of the IDAT chunks: the only one's, or `joined`
    std::string joined;
};

bool ReadPngChunks(std::string_view bytes, const PngHeader& header, PngChunks& chunks) {
    std::string_view plte, trns;
    size_t parts = 0;
    for (size_t at = kPngHeaderEnd; bytes.size() - at >= 12;) {
        const uint32_t length = Be32(Bytes(bytes) + at);
        if (length > bytes.size() - at - 12) return false;
        const std::string_view type = bytes.substr(at + 4, 4);
        const std::string_view body = bytes.substr(at + 8, length);
        if (type == "PLTE") {
            plte = body;
        } else if (type == "tRNS") {
            trns = body;
        } else if (type == "IDAT") {
            if (++parts == 1) {
                chunks.data = body;
            } else {
                if (parts == 2) chunks.joined = chunks.data;
                chunks.joined += body;
            }
        } else if (type == "IEND") {
            break;
        }
        at += 12 + static_cast<size_t>(length);
    }
    if (parts > 1) chunks.data = chunks.joined;
    const uint8_t* const alpha = Bytes(trns);
    if (header.color == 3) {
        chunks.paletteSize = std::min<size_t>(256, plte.size() / 3);
        const uint8_t* rgb = Bytes(plte);
        for (size_t i = 0; i < chunks.paletteSize; i++, rgb += 3) {
            chunks.palette[i] = gfx::Premultiply(rgb[0], rgb[1], rgb[2], i < trns.size() ? alpha[i] : 255);
        }
        return chunks.paletteSize != 0;
    }
    if ((header.color == 0 || header.color == 2) && trns.size() >= 2 * header.channels) {
        chunks.key = true;
        for (size_t c = 0; c < header.channels; c++) chunks.keys[c] = Be16(alpha + 2 * c);
    }
    return true;
}

// The pixels of an unfiltered row, each `step` after the one before. False for an index past the palette.
bool PutPngRow(const PngHeader& header, const PngChunks& chunks, const uint8_t* row, size_t width, uint32_t* out,
               size_t step) {
    const unsigned depth = header.depth;
    if (depth < 8) {   // one sample a pixel: grey or an index
        const uint32_t max = (1u << depth) - 1;
        for (size_t x = 0; x < width; x++, out += step) {
            const size_t bit = x * depth;
            const uint32_t value = (static_cast<uint32_t>(row[bit >> 3]) >> (8 - depth - (bit & 7))) & max;
            if (header.color == 3) {
                if (value >= chunks.paletteSize) return false;
                *out = chunks.palette[value];
            } else if (chunks.key && value == chunks.keys[0]) {
                *out = 0;
            } else {
                const uint8_t grey = static_cast<uint8_t>(value * 255 / max);
                *out = gfx::PackArgb(255, grey, grey, grey);
            }
        }
        return true;
    }
    const size_t channels = header.channels;
    const size_t bytes = depth / 8;
    for (size_t x = 0; x < width; x++, row += channels * bytes, out += step) {
        if (header.color == 3) {
            if (row[0] >= chunks.paletteSize) return false;
            *out = chunks.palette[row[0]];
            continue;
        }
        if (chunks.key) {
            bool same = true;
            for (size_t c = 0; c < channels; c++) {
                const uint32_t value = depth == 8 ? row[c] : Be16(row + 2 * c);
                same = same && value == chunks.keys[c];
            }
            if (same) {
                *out = 0;
                continue;
            }
        }
        const bool colour = channels >= 3;
        const uint8_t alpha = channels == 2 || channels == 4 ? row[(channels - 1) * bytes] : 255;
        *out = gfx::Premultiply(row[0], row[colour ? bytes : 0], row[colour ? 2 * bytes : 0], alpha);
    }
    return true;
}

// The PNGs the engine's decoder refuses: interlaced (Adam7) ones and those with a side past its limit.
bool DecodePngHere(std::string_view bytes, const PngHeader& header, gfx::Image& image) {
    struct Pass {
        uint8_t x, y, dx, dy;
    };
    static constexpr Pass kAdam7[7] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4},
                                        {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
    static constexpr Pass kWhole[1] = {{0, 0, 1, 1}};
    const Pass* const passes = header.interlaced ? kAdam7 : kWhole;
    const size_t passCount = header.interlaced ? 7 : 1;

    PngChunks chunks;
    if (!ReadPngChunks(bytes, header, chunks)) return false;
    const size_t width = header.width, height = header.height;
    const auto columns = [&](const Pass& pass) { return (width + pass.dx - 1 - pass.x) / pass.dx; };
    const auto rows = [&](const Pass& pass) { return (height + pass.dy - 1 - pass.y) / pass.dy; };
    const auto rowBytes = [&](size_t pixels) { return (pixels * header.Bits() + 7) / 8; };
    size_t total = 0;
    for (size_t p = 0; p < passCount; p++) {
        if (columns(passes[p]) != 0) total += (rowBytes(columns(passes[p])) + 1) * rows(passes[p]);
    }
    RayoMd::Inflate::ZlibReader reader;
    if (!reader.Start(Bytes(chunks.data), chunks.data.size(), total, rowBytes(width) + 1)) return false;
    image.width = static_cast<int>(width);
    image.height = static_cast<int>(height);
    image.pixels.resize(width * height);   // PutPngRow writes each
    const size_t bpp = std::max<size_t>(1, header.Bits() / 8);
    std::vector<uint8_t> row(rowBytes(width)), up(rowBytes(width));
    for (size_t p = 0; p < passCount; p++) {
        const Pass& pass = passes[p];
        const size_t across = columns(pass);
        if (across == 0) continue;
        const size_t stored = rowBytes(across);
        std::fill(up.begin(), up.end(), uint8_t(0));
        for (size_t y = pass.y; y < height; y += pass.dy) {
            const uint8_t* const raw = reader.Take(stored + 1);
            if (!raw || !TinyPdf::Internal::UnfilterPngRow(raw[0], raw + 1, up.data(), stored, bpp, row.data())) return false;
            uint32_t* const out = image.pixels.data() + y * width + pass.x;
            if (!PutPngRow(header, chunks, row.data(), across, out, pass.dx)) return false;
            row.swap(up);
        }
    }
    uint32_t all = 0xFF000000;
    for (const uint32_t pixel : image.pixels) all &= pixel;
    image.opaque = all == 0xFF000000;
    return true;
}

bool DecodePng(std::string_view bytes, gfx::Image& image) {
    PngHeader header;
    if (!ReadPngHeader(bytes, header)) return false;
    uint64_t budget = kMaxPicturePixels;
    const uint64_t pixels = static_cast<uint64_t>(header.width) * header.height;
    // No memory for pixels the data cannot hold.
    if (pixels > budget || pixels * header.Bits() / 8 > bytes.size() * kMaxDeflateRatio) return false;
    if (header.interlaced || header.width > kEnginePngSide || header.height > kEnginePngSide) {
        return DecodePngHere(bytes, header, image);
    }
    RayoMd::Raster::Image decoded;
    if (!TinyPdf::Internal::DecodePngPixels(bytes, decoded, budget)) return false;
    image.width = decoded.width;
    image.height = decoded.height;
    image.pixels = std::move(decoded.pixels);
    image.opaque = decoded.opaque;
    // Of two IHDR chunks the engine reads the last.
    return static_cast<uint32_t>(image.width) == header.width && static_cast<uint32_t>(image.height) == header.height;
}

// `image` as the EXIF orientation `turn` shows it, 2 to 8.
gfx::Image Turned(const gfx::Image& image, uint8_t turn) {
    const gfx::Kernels& kernels = gfx::ActiveKernels();
    const size_t width = static_cast<size_t>(image.width), height = static_cast<size_t>(image.height);
    gfx::Image out;
    out.width = SwapsSides(turn) ? image.height : image.width;
    out.height = SwapsSides(turn) ? image.width : image.height;
    out.opaque = image.opaque;
    out.pixels.resize(width * height);
    const uint32_t* const from = image.pixels.data();
    uint32_t* const to = out.pixels.data();
    if (SwapsSides(turn)) {
        // 5 is the plain transpose; the rows of the file are read upwards for 6 and 7, those shown written upwards for 7 and 8.
        const bool readUp = turn == 6 || turn == 7, writeUp = turn == 7 || turn == 8;
        const ptrdiff_t across = static_cast<ptrdiff_t>(width), down = static_cast<ptrdiff_t>(height);
        kernels.transposePixels(readUp ? from + (height - 1) * width : from, readUp ? -across : across,
                                writeUp ? to + (width - 1) * height : to, writeUp ? -down : down, width, height);
        return out;
    }
    for (size_t y = 0; y < height; y++) {
        const uint32_t* const row = from + (turn == 2 ? y : height - 1 - y) * width;
        if (turn == 4) std::memcpy(to + y * width, row, width * sizeof(uint32_t));
        else kernels.reversePixels(to + y * width, row, width);
    }
    return out;
}

} // namespace

PictureType TypeOf(std::string_view bytes) {
    if (StartsWith(bytes, kPngSignature)) return PictureType::Png;
    if (StartsWith(bytes, "\xFF\xD8\xFF")) return PictureType::Jpeg;
    if (StartsWith(bytes, "GIF87a") || StartsWith(bytes, "GIF89a")) return PictureType::Gif;
    if (StartsWith(bytes, "RIFF") && bytes.size() >= 12 && bytes.substr(8, 4) == "WEBP") return PictureType::Webp;
    return IsSvg(bytes) ? PictureType::Svg : PictureType::Unknown;
}

uint8_t PictureTurn(std::string_view bytes) {
    uint32_t width = 0, height = 0;
    uint8_t turn = 1;
    return TinyPdf::Internal::ImagePixelSize(bytes, width, height, turn) ? turn : 1;
}

bool PictureSize(std::string_view bytes, int& width, int& height, uint8_t turn) {
    switch (TypeOf(bytes)) {
    case PictureType::Png: {
        PngHeader header;
        if (!ReadPngHeader(bytes, header)) return false;
        width = static_cast<int>(header.width);
        height = static_cast<int>(header.height);
        return true;
    }
    case PictureType::Jpeg: {
        pdf::JpegInfo info;
        if (!pdf::ReadJpegInfo(Bytes(bytes), bytes.size(), info, nullptr)) return false;
        width = SwapsSides(turn) ? info.height : info.width;
        height = SwapsSides(turn) ? info.width : info.height;
        return true;
    }
    case PictureType::Gif: {
        if (bytes.size() < 10) return false;
        const uint8_t* const p = Bytes(bytes);
        const int across = p[6] | p[7] << 8, down = p[8] | p[9] << 8;
        if (across == 0 || down == 0) return false;
        width = across;
        height = down;
        return true;
    }
    default: return false;
    }
}

bool DecodePicture(std::string_view bytes, int width, int height, gfx::Image& image, uint8_t turn) {
    int fullWidth = 0, fullHeight = 0;
    if (!PictureSize(bytes, fullWidth, fullHeight, turn)) return false;
    if (static_cast<uint64_t>(fullWidth) * static_cast<uint64_t>(fullHeight) > kMaxPicturePixels) return false;
    const int level = width > 0 && height > 0 ? pdf::ImageLevel(fullWidth, fullHeight, width, height) : 0;
    int reduced = 0;   // by the decoder already
    gfx::Image decoded;
    switch (TypeOf(bytes)) {
    case PictureType::Png:
        if (!DecodePng(bytes, decoded)) return false;
        break;
    case PictureType::Jpeg:
        reduced = std::min(level, 3);
        if (!pdf::DecodeJpeg(Bytes(bytes), bytes.size(), decoded, nullptr, reduced)) return false;
        break;
    case PictureType::Gif:
        if (!DecodeGif(bytes, decoded)) return false;
        break;
    default: return false;
    }
    if (level > reduced) decoded = pdf::ReduceImage(decoded, level - reduced);
    if (turn > 1) decoded = Turned(decoded, turn);
    decoded.id = image.id;
    decoded.version = image.version;
    image = std::move(decoded);
    return true;
}

} // namespace rgui::doc
