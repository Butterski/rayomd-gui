// SPDX-License-Identifier: Apache-2.0
// Streams with their filters undone (ISO 32000-1 section 7.4), through the engine's decoders
// (core/pdf_read/filters.h): Flate, LZW, ASCII85, ASCIIHex, RunLength and the predictors. The
// filters of images (DCT, JPEG 2000, JBIG2, CCITT) end a chain: pdf/images.h decodes them.
#pragma once

#include "pdf/lru.h"
#include "pdf/pagework.h"
#include "pdf/reader.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace rgui::pdf {

// The most a stream may give: what a page's operators and a font's program are read up to, and
// what the tables of functions, colour spaces and CMaps are.
inline constexpr size_t kMaxContentBytes = size_t(64) << 20;
inline constexpr size_t kMaxFontBytes = size_t(64) << 20;
inline constexpr size_t kMaxTableBytes = size_t(4) << 20;

// Bytes that lie in the PdfFile (valid as long as it), or in `owner`.
struct PdfData {
    std::string_view bytes;
    std::shared_ptr<const std::string> owner;
};

enum class ImageCodec : uint8_t { None, Rows, Dct, Jpx, Jbig2, Ccitt };  // Rows: a Flate left to whoever reads its rows

struct DecodedStream {
    PdfData data;
    ImageCodec codec = ImageCodec::None;  // what `data` is still coded with
    const PdfValue* parms = nullptr;      // the codec's /DecodeParms, resolved; nullptr for none
};

// The data of `stream` (or a reference to one) up to an image filter, at most `limit` bytes: more is
// cut, and what comes before damage is kept. A stream without a filter is a view of the file. False,
// with `reason` when given, for no stream ("stream"), a filter not known ("filter:<name>"), data
// that gives nothing ("damaged") and a page out of work ("budget"). With `leaveFlate` a chain's last
// filter, when it is Flate, is left to whoever reads its rows, as an image filter is.
bool DecodeStream(const PdfFile& file, const PdfValue& stream, size_t limit, PageWork& work, DecodedStream& out,
                  std::string* reason, bool leaveFlate = false);
// The same for an inline image, whose dictionary may abbreviate: `data` through the /Filter or /F
// and /DecodeParms or /DP of `dict`. Without a filter `out` views `data`.
bool DecodeInline(const PdfFile& file, const PdfValue& dict, std::string_view data, size_t limit, PageWork& work,
                  DecodedStream& out, std::string* reason, bool leaveFlate = false);

// Undoes TIFF's predictor (2) in a row, each sample the difference to the one of its colour before it.
// False for a shape no image has: 1 to 32 colours, samples of 1, 2, 4, 8 or 16 bits.
bool UndoTiffRow(uint8_t* row, size_t size, int colors, int bits);
// What that costs a byte, in units of PageWork::Pay: samples below a byte are undone one by one.
constexpr uint64_t TiffUnits(int bits) { return bits < 8 ? 32 / static_cast<uint64_t>(bits) : 2; }

// The operators of `stream`, up to kMaxContentBytes: false too for data that an image filter ends
// ("filter:image").
bool DecodeContent(const PdfFile& file, const PdfValue& stream, PageWork& work, PdfData& out, std::string* reason);

// The decoded operators of forms, glyphs and patterns by PdfFile::ValueHash of their entries, so that
// a page drawn again, in another build too, inflates nothing. Streams without a filter, as the
// engine writes a preview's own, never come here.
class StreamCache {
public:
    static constexpr size_t kDefaultBudget = size_t(32) << 20;

    explicit StreamCache(size_t budgetBytes = kDefaultBudget) : cache_(budgetBytes) {}

    // DecodeContent of `entry`, a stream or a reference to one.
    bool Load(const PdfFile& file, const PdfValue& entry, PageWork& work, PdfData& out, std::string* reason);

    size_t Bytes() const { return cache_.Bytes(); }
    size_t Count() const { return cache_.Count(); }

private:
    LruCache<PdfHash, std::string, PdfHashHasher> cache_;
};

// The process's stream cache, which preview builds share.
StreamCache& SharedStreamCache();

} // namespace rgui::pdf
