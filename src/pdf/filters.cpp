// SPDX-License-Identifier: Apache-2.0
#include "pdf/filters.h"

#include "core/pdf_read/filters.h"
#include "gfx/kernels.h"

#include <algorithm>
#include <limits>

namespace rgui::pdf {
namespace {

namespace Filters = RayoPdf::Filters;
using RayoPdf::StreamStatus;

// Longer chains are no stream anybody writes.
constexpr size_t kMaxFilters = 8;
// What a byte that LZW gives costs, against one that Flate gives.
constexpr uint64_t kLzwUnits = 4;
// ... and one that PNG's predictors make.
constexpr uint64_t kPngUnits = 4;
// Bytes of a predictor undone between two looks at the work, or a row.
constexpr size_t kLookedBytes = size_t(1) << 16;
// Columns of TIFF's predictor, more than which no image has.
constexpr int kMaxTiffColumns = 65535;

bool Fail(std::string* reason, std::string what) {
    if (reason) *reason = std::move(what);
    return false;
}

ImageCodec CodecOf(std::string_view name) {
    if (name == "DCTDecode" || name == "DCT") return ImageCodec::Dct;
    if (name == "CCITTFaxDecode" || name == "CCF") return ImageCodec::Ccitt;
    if (name == "JPXDecode") return ImageCodec::Jpx;
    if (name == "JBIG2Decode") return ImageCodec::Jbig2;
    return ImageCodec::None;
}

int IntOf(const PdfFile& file, const PdfValue& dict, std::string_view key, int fallback) {
    const int64_t value = file.Get(dict, key).Int(fallback);
    return static_cast<int>(std::clamp<int64_t>(value, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
}

Filters::Params ReadParams(const PdfFile& file, const PdfValue& parms) {
    Filters::Params out;
    out.predictor = IntOf(file, parms, "Predictor", out.predictor);
    out.colors = IntOf(file, parms, "Colors", out.colors);
    out.bitsPerComponent = IntOf(file, parms, "BitsPerComponent", out.bitsPerComponent);
    out.columns = IntOf(file, parms, "Columns", out.columns);
    out.earlyChange = IntOf(file, parms, "EarlyChange", out.earlyChange);
    return out;
}

// Undoes TIFF's predictor, which the engine leaves to images. False for a shape no image has, and once the work stops.
bool UndoTiffPredictor(const Filters::Params& params, std::string& data, PageWork& work) {
    if (params.colors < 1 || params.colors > 32 || params.columns < 1 || params.columns > kMaxTiffColumns) return false;
    const size_t samples = static_cast<size_t>(params.colors) * static_cast<size_t>(params.columns);
    const size_t rowBytes = (samples * static_cast<size_t>(params.bitsPerComponent) + 7) / 8;
    uint8_t* const bytes = reinterpret_cast<uint8_t*>(&data[0]);
    size_t looked = 0;
    for (size_t start = 0; start < data.size(); start += rowBytes) {
        if (start - looked >= kLookedBytes) {
            if (!work.Poll()) return false;
            looked = start;
        }
        if (!UndoTiffRow(bytes + start, std::min(rowBytes, data.size() - start), params.colors,
                         params.bitsPerComponent)) {
            return false;
        }
    }
    return true;
}

// One filter over `in`.
bool Undo(Filters::Kind kind, Filters::Params params, std::string_view in, size_t limit, PageWork& work, std::string& out,
          std::string* reason) {
    const bool predicted = kind == Filters::Kind::Flate || kind == Filters::Kind::Lzw;
    const bool tiff = predicted && params.predictor == 2;
    if (tiff && (params.bitsPerComponent < 1 || params.bitsPerComponent > 16)) return Fail(reason, "damaged");
    const uint64_t undone = tiff ? TiffUnits(params.bitsPerComponent)
                            : predicted && params.predictor >= 10 ? kPngUnits
                                                                  : 0;
    if (tiff) params.predictor = 1;
    if (kind == Filters::Kind::Lzw && limit > work.decode / kLzwUnits) limit = static_cast<size_t>(work.decode / kLzwUnits) + 1;
    uint64_t units = work.decode;
    const StreamStatus status = Filters::Decode(
        kind, params, in, out, limit, units, {[](void* asked) { return static_cast<PageWork*>(asked)->Poll(); }, &work});
    if (!work.Pay(units + in.size() + undone * out.size())) return Fail(reason, "budget");
    if (status == StreamStatus::Corrupt && !in.empty()) return Fail(reason, "damaged");
    return !tiff || UndoTiffPredictor(params, out, work) || Fail(reason, work.Stopped() ? "budget" : "damaged");
}

// `filters`, a name or an array of names, over the data `out` holds.
bool UndoAll(const PdfFile& file, const PdfValue& filters, const PdfValue& parms, size_t limit, PageWork& work,
             DecodedStream& out, std::string* reason, bool leaveFlate) {
    const bool list = filters.IsArray();
    const size_t count = list ? filters.Array().size() : filters.IsNull() ? 0 : 1;
    if (count > kMaxFilters) return Fail(reason, "filter:chain");
    for (size_t i = 0; i < count; i++) {
        const std::string_view name = (list ? file.Resolve(filters.Array()[i]) : filters).Name();
        const PdfValue* own = &parms;
        if (parms.IsArray()) own = i < parms.Array().size() ? &file.Resolve(parms.Array()[i]) : nullptr;
        if (own && !own->IsDict()) own = nullptr;
        out.codec = CodecOf(name);
        if (out.codec != ImageCodec::None) {
            out.parms = own;
            return i + 1 == count || Fail(reason, "filter:chain");
        }
        const Filters::Kind kind = Filters::KindOf(name);
        if (leaveFlate && kind == Filters::Kind::Flate && i + 1 == count) {
            out.codec = ImageCodec::Rows;
            out.parms = own;
            return true;
        }
        if (kind == Filters::Kind::Unknown || kind == Filters::Kind::Crypt) {
            return Fail(reason, "filter:" + std::string(name.empty() ? std::string_view("?") : name));
        }
        auto decoded = std::make_shared<std::string>();
        if (!Undo(kind, own ? ReadParams(file, *own) : Filters::Params(), out.data.bytes, limit, work, *decoded, reason)) {
            return false;
        }
        out.data = {*decoded, decoded};
    }
    if (count == 0) out.data.bytes = out.data.bytes.substr(0, limit);
    return true;
}

} // namespace

bool DecodeStream(const PdfFile& file, const PdfValue& stream, size_t limit, PageWork& work, DecodedStream& out,
                  std::string* reason, bool leaveFlate) {
    out = DecodedStream();
    PdfRawStream raw;
    if (!file.RawStream(stream, raw)) return Fail(reason, "stream");
    static const PdfValue kNone{};
    out.data.bytes = raw.data;
    return UndoAll(file, raw.filter ? *raw.filter : kNone, raw.decodeParms ? *raw.decodeParms : kNone, limit, work, out,
                   reason, leaveFlate);
}

bool DecodeInline(const PdfFile& file, const PdfValue& dict, std::string_view data, size_t limit, PageWork& work,
                  DecodedStream& out, std::string* reason, bool leaveFlate) {
    const auto either = [&](std::string_view full, std::string_view brief) -> const PdfValue& {
        const PdfValue& value = file.Get(dict, full);
        return value.IsNull() ? file.Get(dict, brief) : value;
    };
    out = DecodedStream();
    out.data.bytes = data;
    return UndoAll(file, either("Filter", "F"), either("DecodeParms", "DP"), limit, work, out, reason, leaveFlate);
}

bool UndoTiffRow(uint8_t* row, size_t size, int colors, int bits) {
    if (colors < 1 || colors > 32) return false;
    const size_t left = static_cast<size_t>(colors);
    if (bits == 8) {
        gfx::ActiveKernels().image.addLeft(row, size, left);
    } else if (bits == 16) {
        for (size_t i = 2 * left; i + 1 < size; i += 2) {
            const unsigned sum = ((row[i] + row[i - 2 * left]) << 8) + row[i + 1] + row[i + 1 - 2 * left];
            row[i] = static_cast<uint8_t>(sum >> 8);
            row[i + 1] = static_cast<uint8_t>(sum);
        }
    } else if (bits == 1 || bits == 2 || bits == 4) {
        const unsigned depth = static_cast<unsigned>(bits), mask = (1u << depth) - 1;
        const auto shift = [&](size_t i) { return 8 - depth - static_cast<unsigned>(i * depth & 7); };
        for (size_t i = left; i < size * 8 / depth; i++) {
            const unsigned before = row[(i - left) * depth >> 3] >> shift(i - left);
            uint8_t& byte = row[i * depth >> 3];
            const unsigned sum = ((byte >> shift(i)) + before) & mask;
            byte = static_cast<uint8_t>((byte & ~(mask << shift(i))) | sum << shift(i));
        }
    } else {
        return false;
    }
    return true;
}

bool DecodeContent(const PdfFile& file, const PdfValue& stream, PageWork& work, PdfData& out, std::string* reason) {
    DecodedStream decoded;
    if (!DecodeStream(file, stream, kMaxContentBytes, work, decoded, reason)) return false;
    if (decoded.codec != ImageCodec::None) return Fail(reason, "filter:image");
    out = std::move(decoded.data);
    return true;
}

bool StreamCache::Load(const PdfFile& file, const PdfValue& entry, PageWork& work, PdfData& out, std::string* reason) {
    const PdfValue& stream = file.Resolve(entry);
    const bool filtered = stream.IsStream() && !file.Get(stream, "Filter").IsNull();
    PdfHash key;
    if (filtered) {
        key = file.ValueHash(entry);
        if (auto found = cache_.Find(key)) {
            out = {*found, found};
            return true;
        }
    }
    if (!DecodeContent(file, stream, work, out, reason)) return false;
    if (filtered && out.owner) {
        out.owner = cache_.Insert(key, out.owner, out.owner->capacity());
        out.bytes = *out.owner;
    }
    return true;
}

StreamCache& SharedStreamCache() {
    static StreamCache cache;
    return cache;
}

} // namespace rgui::pdf
