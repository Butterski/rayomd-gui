// SPDX-License-Identifier: Apache-2.0
#include "pdf/stream_rows.h"

#include "core/inflate.h"
#include "core/png_filter.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace rgui::pdf {
namespace {

// What a byte that Flate gives costs, with its predictor, in units of PageWork::Decode.
constexpr uint64_t kFlateUnits = 3;
// ... and a stream of it, whose window and tables are made anew.
constexpr uint64_t kStreamUnits = 50000;

class StoredRows final : public ImageRows {
public:
    // The rows from `first` on.
    StoredRows(PdfData data, const RowShape& shape, int first = 0)
        : data_(std::move(data)),
          rowBytes_(shape.RowBytes()),
          at_(static_cast<size_t>(first) * rowBytes_),
          left_(shape.height - first) {
        width = shape.width;
        height = shape.height;
        components = shape.components;
        bits = shape.bits;
    }

    const uint8_t* Next() override {
        if (left_ == 0) return nullptr;
        const size_t there = data_.bytes.size() - std::min(at_, data_.bytes.size());
        damaged = there < rowBytes_;
        left_ = damaged ? 0 : left_ - 1;
        if (there == 0) return nullptr;
        const uint8_t* const row = reinterpret_cast<const uint8_t*>(data_.bytes.data()) + at_;
        at_ += rowBytes_;
        if (!damaged) return row;
        last_.resize(rowBytes_);
        std::memcpy(last_.data(), row, there);
        return last_.data();
    }

private:
    const PdfData data_;
    const size_t rowBytes_;
    size_t at_;
    int left_;
    std::vector<uint8_t> last_;
};

class FlateRows final : public ImageRows {
public:
    enum class Predictor : uint8_t { None, Tiff, Png };

    FlateRows(const PdfFile& file, const ImageSource& source, DecodedStream data, const RowShape& shape,
              Predictor predictor, PageWork& work)
        : file_(file),
          source_(source),
          data_(std::move(data)),
          shape_(shape),
          predictor_(predictor),
          rowBytes_(shape.RowBytes()),
          work_(work) {
        width = shape.width;
        height = shape.height;
        components = shape.components;
        bits = shape.bits;
        if (predictor != Predictor::None) rows_.resize((predictor == Predictor::Png ? 3 : 1) * rowBytes_);
        // The output may be longer than the image, which only the rows tell. A stream of nothing but code tables is
        // left to what decodes it whole, and counts them.
        const uint64_t tables = uint64_t(rowBytes_) * static_cast<uint64_t>(shape.height) / 256 + 64;
        const std::string_view bytes = data_.data.bytes;
        broken_ = !work.Decode(kStreamUnits) ||
                  !reader_.Start(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(),
                                 std::numeric_limits<size_t>::max(), 2 * (rowBytes_ + 1),
                                 static_cast<uint32_t>(std::min<uint64_t>(tables, UINT32_MAX)));
    }

    const uint8_t* Next() override {
        if (next_ == height) return nullptr;
        if (rest_) return Rest();
        if (waiting_) {
            waiting_ = false;
            next_++;
            return up_;
        }
        const uint8_t* const row = broken_ ? nullptr : predictor_ == Predictor::Png ? PngRow() : PlainRow();
        if (work_.Stopped()) return nullptr;
        if (row) {
            next_++;
            return row;
        }
        const uint8_t* const last = broken_ ? nullptr : LastRow();
        return last ? last : Rest();
    }

private:
    const uint8_t* PlainRow() {
        const uint8_t* const stored = reader_.Take(rowBytes_);
        const uint64_t undone = predictor_ == Predictor::Tiff ? TiffUnits(bits) : 0;
        if (!stored || !work_.Decode((kFlateUnits + undone) * rowBytes_)) return nullptr;
        if (predictor_ == Predictor::None) return stored;
        std::memcpy(rows_.data(), stored, rowBytes_);
        UndoTiffRow(rows_.data(), rowBytes_, components, bits);
        return rows_.data();
    }

    // Two rows at a time where there are two, which the engine undoes together.
    const uint8_t* PngRow() {
        bool two = next_ + 1 < height;
        const uint8_t* stored = reader_.Take((two ? 2 : 1) * (rowBytes_ + 1));
        if (!stored && two && reader_.Left() > rowBytes_) {
            two = false;  // the data ends within the second
            stored = reader_.Take(rowBytes_ + 1);
        }
        if (!stored || !work_.Decode((two ? 2 : 1) * kFlateUnits * rowBytes_)) return nullptr;
        uint8_t* const base = rows_.data();
        if (!up_) up_ = base;
        uint8_t* const first = up_ == base ? base + rowBytes_ : base;
        uint8_t* const second = up_ == base + 2 * rowBytes_ ? base + rowBytes_ : base + 2 * rowBytes_;
        const size_t pixelBytes = PixelBytes();
        const uint8_t* const next = stored + rowBytes_ + 1;
        if (two ? !TinyPdf::Internal::UnfilterPngRows(stored[0], stored + 1, next[0], next + 1, up_, rowBytes_,
                                                      pixelBytes, first, second)
                : !TinyPdf::Internal::UnfilterPngRow(stored[0], stored + 1, up_, rowBytes_, pixelBytes, first)) {
            broken_ = true;  // a filter there is none of: these rows are taken, what is left is not the next
            return nullptr;
        }
        up_ = two ? second : first;
        waiting_ = two;
        return first;
    }

    // The row that whole data end in, with zeros for what it lacks; nullptr where they broke or have no more of it.
    const uint8_t* LastRow() {
        const size_t lead = predictor_ == Predictor::Png ? 1 : 0, left = reader_.Left();
        if (left <= lead || left > rowBytes_ || !work_.Decode(kFlateUnits * rowBytes_)) return nullptr;
        const uint8_t* const stored = reader_.Take(left);
        last_.resize(rowBytes_);
        const size_t there = left - lead;
        if (lead == 0) {
            std::memcpy(last_.data(), stored, there);
            if (predictor_ == Predictor::Tiff) UndoTiffRow(last_.data(), there, components, bits);
        } else {
            const size_t pixelBytes = PixelBytes();
            if (!up_) up_ = rows_.data();
            if (!TinyPdf::Internal::UnfilterPngRow(stored[0], stored + 1, up_, there, pixelBytes, last_.data())) {
                return nullptr;
            }
        }
        damaged = true;
        next_ = height;
        return last_.data();
    }

    // Of a predictor.
    size_t PixelBytes() const {
        return (static_cast<size_t>(components) * static_cast<size_t>(bits) + 7) / 8;
    }

    // The rows after damage, or where the data ended with a row, from a stream decoded whole.
    const uint8_t* Rest() {
        if (!rest_) {
            DecodedStream whole;
            // Room for the image, and for what a filter before the last gives.
            const size_t limit = std::min(kMaxWholeBytes,
                                          rowBytes_ * static_cast<size_t>(height) + 4 * data_.data.bytes.size());
            const bool read = work_.Decode(kStreamUnits) &&
                              DecodeSource(file_, source_, limit, work_, whole, nullptr, false);
            rest_ = std::make_unique<StoredRows>(read ? std::move(whole.data) : PdfData(), shape_, next_);
        }
        const uint8_t* const row = rest_->Next();
        damaged = rest_->damaged;
        next_ = row ? next_ + 1 : height;
        return row;
    }

    const PdfFile& file_;
    const ImageSource source_;
    const DecodedStream data_;
    const RowShape shape_;
    const Predictor predictor_;
    const size_t rowBytes_;
    PageWork& work_;
    RayoMd::Inflate::ZlibReader reader_;
    bool broken_ = false;
    int next_ = 0;
    std::vector<uint8_t> last_;      // LastRow
    std::vector<uint8_t> rows_;      // Png: the row above and the two being undone
    uint8_t* up_ = nullptr;          // Png: the last row undone
    bool waiting_ = false;           // Png: up_ is still to be given
    std::unique_ptr<StoredRows> rest_;
};

} // namespace

bool DecodeSource(const PdfFile& file, const ImageSource& source, size_t limit, PageWork& work, DecodedStream& out,
                  std::string* reason, bool leaveFlate) {
    return source.isInline ? DecodeInline(file, file.Resolve(*source.entry), source.inlineData, limit, work, out,
                                          reason, leaveFlate)
                           : DecodeStream(file, *source.entry, limit, work, out, reason, leaveFlate);
}

std::unique_ptr<ImageRows> OpenStreamRows(const PdfFile& file, const ImageSource& source, DecodedStream data,
                                          const RowShape& shape, PageWork& work, std::string* reason) {
    if (data.codec == ImageCodec::None) return std::make_unique<StoredRows>(std::move(data.data), shape);
    const auto number = [&](std::string_view key, int64_t fallback) {
        return data.parms ? file.Get(*data.parms, key).Int(fallback) : fallback;
    };
    const int64_t predictor = number("Predictor", 1);
    const bool predicted = predictor == 2 || predictor >= 10;
    if (!predicted || (number("Colors", 1) == shape.components && number("BitsPerComponent", 8) == shape.bits &&
                       number("Columns", 1) == shape.width)) {
        const auto kind = !predicted       ? FlateRows::Predictor::None
                          : predictor == 2 ? FlateRows::Predictor::Tiff
                                           : FlateRows::Predictor::Png;
        return std::make_unique<FlateRows>(file, source, std::move(data), shape, kind, work);
    }
    DecodedStream whole;
    if (!DecodeSource(file, source, kMaxWholeBytes, work, whole, reason, false)) return nullptr;
    return std::make_unique<StoredRows>(std::move(whole.data), shape);
}

} // namespace rgui::pdf
