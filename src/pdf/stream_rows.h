// SPDX-License-Identifier: Apache-2.0
// Images whose samples lie in their stream, as rows: stored ones in place in the file, those whose
// last filter is Flate inflated and their predictor undone as the rows are asked for. What the
// engine only decodes whole (LZW, RunLength, ASCII filters, a predictor of another shape than the
// image) is held whole, at most kMaxWholeBytes.
//
// Data that ends early gives the rows it has, the last with zeros for what it lacks, and sets `damaged`.
// Flate data that breaks is decoded once more by the engine, which keeps what comes before the damage
// to the byte. The engine inflates 32 KB at a time, or two rows, between two looks at the cancel flag, and
// looks itself at least every 64 KB of what is decoded whole.
#pragma once

#include "pdf/filters.h"
#include "pdf/image_rows.h"
#include "pdf/pagework.h"
#include "pdf/reader.h"

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace rgui::pdf {

inline constexpr size_t kMaxWholeBytes = size_t(128) << 20;

// An image where a page names it: an XObject, or an inline image.
struct ImageSource {
    const PdfValue* entry = nullptr;      // the XObject's entry in the resources, or the inline dictionary
    const PdfValue* resources = nullptr;  // what the names of colour spaces are looked up in
    std::string_view inlineData;          // an inline image's bytes
    bool isInline = false;                // its keys and names may be abbreviated
};

// The image's data up to its codec, or to a last Flate (`leaveFlate`): DecodeStream or DecodeInline.
bool DecodeSource(const PdfFile& file, const ImageSource& source, size_t limit, PageWork& work, DecodedStream& out,
                  std::string* reason, bool leaveFlate);

struct RowShape {
    int width = 0;
    int height = 0;
    int components = 1;
    int bits = 8;

    size_t RowBytes() const {
        return (static_cast<size_t>(width) * static_cast<size_t>(components) * static_cast<size_t>(bits) + 7) / 8;
    }
};

// The rows of `source`, whose `data` DecodeSource left at a Flate or at none. nullptr, with `reason`, when
// they cannot be read. `file`, `work` and what `source` points to outlive the rows.
std::unique_ptr<ImageRows> OpenStreamRows(const PdfFile& file, const ImageSource& source, DecodedStream data,
                                          const RowShape& shape, PageWork& work, std::string* reason);

} // namespace rgui::pdf
