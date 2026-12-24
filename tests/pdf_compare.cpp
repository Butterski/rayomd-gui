// SPDX-License-Identifier: Apache-2.0
#include "pdf_compare.h"

#include "common/file_io.h"
#include "core/inflate.h"
#include "core/png_filter.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace rgui::pdftest {
namespace {

uint32_t Be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) | (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

// `value` under opacity `alpha` over white.
uint8_t OverWhite(uint8_t value, uint8_t alpha) {
    return static_cast<uint8_t>(255 - gfx::Mul255(255u - value, alpha));
}

} // namespace

bool ReadPng(const std::string& path, gfx::Image& out) {
    std::string file;
    if (!RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(path), 1u << 28, file) || file.size() < 8 ||
        file.compare(0, 8, "\x89PNG\r\n\x1a\n") != 0) {
        return false;
    }
    const uint8_t* data = reinterpret_cast<const uint8_t*>(file.data());
    size_t at = 8;
    int width = 0, height = 0;
    size_t channels = 0;
    std::string idat;
    while (at + 12 <= file.size()) {
        const uint32_t length = Be32(data + at);
        const std::string_view type(file.data() + at + 4, 4);
        if (length > file.size() - at - 12) return false;
        const uint8_t* body = data + at + 8;
        if (type == "IHDR" && length >= 13) {
            width = static_cast<int>(Be32(body));
            height = static_cast<int>(Be32(body + 4));
            if (body[8] != 8 || body[12] != 0 || (body[9] != 2 && body[9] != 6)) return false;
            channels = body[9] == 2 ? 3 : 4;
        } else if (type == "IDAT") {
            idat.append(reinterpret_cast<const char*>(body), length);
        } else if (type == "IEND") {
            break;
        }
        at += 12 + size_t(length);
    }
    if (width <= 0 || height <= 0 || width > 65536 || height > 65536) return false;
    const size_t columns = static_cast<size_t>(width), rows = static_cast<size_t>(height), rowBytes = columns * channels;
    RayoMd::Inflate::ZlibReader reader;
    if (!reader.Start(reinterpret_cast<const uint8_t*>(idat.data()), idat.size(), (rowBytes + 1) * rows, rowBytes + 1)) {
        return false;
    }
    std::vector<uint8_t> up(rowBytes, 0), row(rowBytes);
    out.width = width;
    out.height = height;
    out.opaque = true;
    out.pixels.resize(columns * rows);
    uint32_t* pixel = out.pixels.data();
    for (size_t y = 0; y < rows; y++) {
        const uint8_t* raw = reader.Take(rowBytes + 1);
        if (!raw || !TinyPdf::Internal::UnfilterPngRow(raw[0], raw + 1, up.data(), rowBytes, channels, row.data())) {
            return false;
        }
        for (const uint8_t* p = row.data(); p < row.data() + rowBytes; p += channels) {
            const uint8_t alpha = channels == 4 ? p[3] : 255;
            *pixel++ = gfx::PackArgb(255, OverWhite(p[0], alpha), OverWhite(p[1], alpha), OverWhite(p[2], alpha));
        }
        up.swap(row);
    }
    return reader.Finish();
}

bool Compare(const gfx::Image& a, const gfx::Image& b, Difference& out) {
    if (std::abs(a.width - b.width) > 1 || std::abs(a.height - b.height) > 1) return false;
    const int columns = std::min(a.width, b.width) / 4, rows = std::min(a.height, b.height) / 4;
    if (columns <= 0 || rows <= 0) return false;
    uint64_t sum = 0, far = 0;
    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < columns; x++) {
            int square[3] = {};  // the sums of a's 16 pixels less b's
            for (int dy = 0; dy < 4; dy++) {
                const uint32_t* p = a.pixels.data() + static_cast<ptrdiff_t>(4 * y + dy) * a.width + 4 * x;
                const uint32_t* q = b.pixels.data() + static_cast<ptrdiff_t>(4 * y + dy) * b.width + 4 * x;
                for (int dx = 0; dx < 4; dx++) {
                    for (int c = 0; c < 3; c++) {
                        square[c] += static_cast<int>(p[dx] >> (8 * c) & 255) - static_cast<int>(q[dx] >> (8 * c) & 255);
                    }
                }
            }
            int most = 0;
            for (const int channel : square) {
                sum += static_cast<uint64_t>(std::abs(channel));
                most = std::max(most, std::abs(channel));
            }
            far += most > 16 * Difference::kFar;
        }
    }
    const double squares = static_cast<double>(columns) * rows;
    out.mean = static_cast<double>(sum) / (squares * 3 * 16);
    out.farPercent = 100.0 * static_cast<double>(far) / squares;
    return true;
}

} // namespace rgui::pdftest
