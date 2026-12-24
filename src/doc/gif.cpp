// SPDX-License-Identifier: Apache-2.0
#include "doc/pictures.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace rgui::doc {
namespace {

constexpr unsigned kMaxCodeBits = 12;
constexpr size_t kMaxCodes = size_t(1) << kMaxCodeBits;

// The bytes of the file from `at` on.
struct Input {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t at = 0;

    size_t Left() const { return size - at; }
    // Passes over the sub-blocks at `at` and the empty one that ends them; false when they do not end.
    bool SkipBlocks() {
        while (at < size) {
            const size_t length = data[at++];
            if (length == 0) return true;
            if (length > Left()) return false;
            at += length;
        }
        return false;
    }
};

// The image data: LZW codes, least significant bit first, in sub-blocks of at most 255 bytes.
class CodeReader {
public:
    explicit CodeReader(const Input& input) : in_(input) {}

    // False when the data ends before `bits` more bits.
    bool Next(unsigned bits, unsigned& code) {
        while (count_ < bits) {
            if (block_ == 0) {
                if (in_.Left() == 0) return false;
                block_ = in_.data[in_.at++];
                if (block_ == 0) return false;
            }
            if (in_.Left() == 0) return false;
            buffer_ |= static_cast<uint32_t>(in_.data[in_.at++]) << count_;
            count_ += 8;
            block_--;
        }
        code = buffer_ & ((1u << bits) - 1);
        buffer_ >>= bits;
        count_ -= bits;
        return true;
    }

private:
    Input in_;
    size_t block_ = 0;      // bytes left in the sub-block
    uint32_t buffer_ = 0;
    unsigned count_ = 0;    // bits in it
};

// The strings of the codes: each but the first ones is an earlier code's and one more index.
struct Strings {
    uint16_t prefix[kMaxCodes];
    uint16_t length[kMaxCodes];
    uint8_t first[kMaxCodes];
    uint8_t last[kMaxCodes];
};

// Gives the frame's `count` rows of `width` colour indices to `put` in the order they come, as far as
// the data has them whole and well formed.
template <typename Put>
void DecodeRows(CodeReader reader, unsigned minimumBits, size_t width, size_t count, Put put) {
    const std::unique_ptr<Strings> strings(new Strings);
    Strings& s = *strings;
    const unsigned clear = 1u << minimumBits;
    for (unsigned code = 0; code < clear; code++) {
        s.length[code] = 1;
        s.first[code] = s.last[code] = static_cast<uint8_t>(code);
    }
    constexpr unsigned kNone = kMaxCodes;
    unsigned bits = minimumBits + 1;
    unsigned next = clear + 2;
    unsigned previous = kNone;
    // A row begun and one string more, which is shorter than the table.
    std::vector<uint8_t> pending(width + kMaxCodes);
    size_t filled = 0;
    size_t done = 0;
    unsigned code = 0;
    while (reader.Next(bits, code)) {
        if (code == clear) {
            bits = minimumBits + 1;
            next = clear + 2;
            previous = kNone;
            continue;
        }
        if (code == clear + 1) return;
        if (previous == kNone) {
            if (code > clear) return;
        } else if (next < kMaxCodes) {
            if (code > next) return;
            // The code may be the one this adds, whose string then ends as it begins.
            s.prefix[next] = static_cast<uint16_t>(previous);
            s.length[next] = static_cast<uint16_t>(s.length[previous] + 1);
            s.first[next] = s.first[previous];
            s.last[next] = code == next ? s.first[previous] : s.first[code];
            next++;
            if (next == (1u << bits) && bits < kMaxCodeBits) bits++;
        }
        previous = code;
        const size_t length = s.length[code];
        uint8_t* const begin = pending.data() + filled;
        for (size_t i = length; i-- > 1; code = s.prefix[code]) begin[i] = s.last[code];
        begin[0] = s.last[code];
        filled += length;
        if (filled < width) continue;
        size_t from = 0;
        for (; filled - from >= width; from += width) {
            put(done, pending.data() + from);
            if (++done == count) return;
        }
        filled -= from;
        std::memmove(pending.data(), pending.data() + from, filled);
    }
}

// The row of the frame that comes `index`th in an interlaced image.
size_t InterlacedRow(size_t index, size_t height) {
    static constexpr struct {
        uint8_t start, step;
    } kPasses[4] = {{0, 8}, {4, 8}, {2, 4}, {1, 2}};
    for (const auto& pass : kPasses) {
        const size_t rows = height > pass.start ? (height - pass.start - 1) / pass.step + 1 : 0;
        if (index < rows) return pass.start + index * pass.step;
        index -= rows;
    }
    return height;
}

} // namespace

bool DecodeGif(std::string_view bytes, gfx::Image& image) {
    int screenWidth = 0, screenHeight = 0;
    if (TypeOf(bytes) != PictureType::Gif || !PictureSize(bytes, screenWidth, screenHeight)) return false;
    if (bytes.size() < 13) return false;
    const size_t width = static_cast<size_t>(screenWidth), height = static_cast<size_t>(screenHeight);
    if (static_cast<uint64_t>(width) * height > kMaxPicturePixels) return false;

    Input in{reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), 13};
    uint32_t colors[256] = {};   // indices past the table stay transparent
    bool table = false;
    const auto readTable = [&](uint8_t flags) {
        if (!(flags & 0x80)) return true;
        const size_t count = size_t(2) << (flags & 7);
        if (in.Left() < 3 * count) return false;
        std::fill(std::begin(colors), std::end(colors), 0u);
        for (size_t i = 0; i < count; i++, in.at += 3) {
            const uint8_t* const rgb = in.data + in.at;
            colors[i] = gfx::PackArgb(255, rgb[0], rgb[1], rgb[2]);
        }
        table = true;
        return true;
    };
    if (!readTable(in.data[10])) return false;

    int transparent = -1;
    for (;;) {
        if (in.Left() < 2) return false;
        const uint8_t kind = in.data[in.at++];
        if (kind == 0x2C) break;
        if (kind != 0x21) return false;
        const uint8_t label = in.data[in.at++];
        if (label == 0xF9 && in.Left() >= 5 && in.data[in.at] >= 4) {
            transparent = in.data[in.at + 1] & 1 ? in.data[in.at + 4] : -1;
        }
        if (!in.SkipBlocks()) return false;
    }
    if (in.Left() < 9) return false;
    const uint8_t* const frame = in.data + in.at;
    in.at += 9;
    const size_t left = static_cast<size_t>(frame[0] | frame[1] << 8), top = static_cast<size_t>(frame[2] | frame[3] << 8);
    const size_t across = static_cast<size_t>(frame[4] | frame[5] << 8), down = static_cast<size_t>(frame[6] | frame[7] << 8);
    const bool interlaced = (frame[8] & 0x40) != 0;
    if (across == 0 || down == 0 || static_cast<uint64_t>(across) * down > kMaxPicturePixels) return false;
    if (!readTable(frame[8]) || !table || in.Left() == 0) return false;
    if (transparent >= 0) colors[transparent] = 0;
    const unsigned minimumBits = in.data[in.at++];
    if (minimumBits < 1 || minimumBits > 8) return false;

    gfx::Image out;
    const size_t shown = left < width ? std::min(across, width - left) : 0;
    uint32_t all = 0xFF000000;   // the pixels' common bits
    size_t rows = 0;
    DecodeRows(CodeReader(in), minimumBits, across, down, [&](size_t index, const uint8_t* row) {
        // Made with the first row: a header alone costs nothing.
        if (rows++ == 0) gfx::Fill(out.pixels, width * height, 0);
        const size_t y = top + (interlaced ? InterlacedRow(index, down) : index);
        if (y >= height) return;
        uint32_t* const pixels = out.pixels.data() + y * width + (shown != 0 ? left : 0);
        for (size_t x = 0; x < shown; x++) all &= pixels[x] = colors[row[x]];
    });
    if (rows == 0) return false;
    out.width = screenWidth;
    out.height = screenHeight;
    out.opaque = all == 0xFF000000 && left == 0 && top == 0 && shown == width && rows == down && down >= height;
    out.id = image.id;
    out.version = image.version;
    image = std::move(out);
    return true;
}

} // namespace rgui::doc
