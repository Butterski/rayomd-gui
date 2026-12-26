// SPDX-License-Identifier: Apache-2.0
// The images of the preview, XObjects and inline ones: decoded to premultiplied pixels at about the
// size they are drawn and kept in a cache shared by every preview build and thread.
//
// - Data: stored or through any chain of the general filters (pdf/stream_rows.h), or /DCTDecode
//   (pdf/jpeg.h), /JPXDecode (pdf/jpx.h), /CCITTFaxDecode (pdf/ccitt.h) or /JBIG2Decode (pdf/jbig2.h). Another
//   filter fails with "filter:<name>".
// - Samples: 1, 2, 4, 8 and 16 bits (16: the upper byte) in every space of pdf/colorspace.h but
//   Pattern, through /Decode (pdf/pixel_rows.h).
// - Transparency: the opacity of a JPEG 2000 image, by /SMaskInData; an /SMask, its /Matte undone; a /Mask
//   that is a stencil or a range of colours. One of another size than its image: the picture has the larger
//   size, the smaller enlarged. One that cannot be read is left out ("smask").
// - An /ImageMask becomes black whose alpha is 255 where it paints, for Canvas::DrawStencil.
//
// An image is read a row at a time straight into the picture drawn: level l is the image reduced by 2^l
// per axis, each pixel the mean of the premultiplied pixels of its square (gfx/reduce.h; a JPEG
// decodes itself reduced up to 1/8). So what is held is the size of the picture, not of the image, but for
// the data that stream_rows.h and jpeg.h say they hold whole.
// The renderer draws the coarsest level that still has at least one image pixel per device pixel
// (ImageLevel).
//
// Rows that damaged or short data lacks are white, in a mask transparent, and "damaged" is named. An
// image fails with a reason ("filter:<name>", "colorspace:<name>", "dimensions", "too-large", "size", "bpc", "budget",
// "jpeg-...") which the renderer reports as image:<reason>. Of these "size" alone may be mended by a coarser level.
#pragma once

#include "gfx/reduce.h"
#include "gfx/surface.h"
#include "pdf/jbig2.h"
#include "pdf/lru.h"
#include "pdf/pagework.h"
#include "pdf/reader.h"
#include "pdf/stream_rows.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace rgui::pdf {

// Images with more pixels than this fail ("too-large"), and pictures of them, at the level drawn, with more
// than kMaxDrawnPixels ("size").
inline constexpr uint64_t kMaxImagePixels = uint64_t(1) << 28;
inline constexpr uint64_t kMaxDrawnPixels = uint64_t(1) << 25;
// The coarsest level: 1/64 per axis.
inline constexpr int kMaxImageLevel = gfx::kMaxReduceShift;

// The level to draw a `width` x `height` image whose pixels' columns and rows span `deviceWidth`
// and `deviceHeight` device pixels: the largest l <= kMaxImageLevel with ceil(width / 2^l) >=
// deviceWidth and ceil(height / 2^l) >= deviceHeight (0 when none, or for sizes not finite).
int ImageLevel(int width, int height, double deviceWidth, double deviceHeight);

// Reduces `image` by 2^shift per axis (shift 0: a copy): each pixel the rounded mean of its
// square's pixels within the image. With `work`, whose cancel flag a row looks at, the picture is not whole
// when that is stopped.
gfx::Image ReduceImage(const gfx::Image& image, int shift, PageWork* work = nullptr);

// The value of a key that inline images may abbreviate ("Width", "W"), resolved.
const PdfValue& ImageEntry(const PdfFile& file, const ImageSource& source, std::string_view key, std::string_view brief);
// An /ImageMask: decoded to black whose alpha is 255 where it paints, for Canvas::DrawStencil.
bool IsStencil(const PdfFile& file, const ImageSource& source);
// The size whose halvings the levels are: of the image or, per axis, of its mask when that is larger.
// False when the image has none.
bool ImageSize(const PdfFile& file, const ImageSource& source, int& width, int& height);

// Decoded /JBIG2Globals by PdfFile::ValueHash of their entries.
using Jbig2GlobalsCache = LruCache<PdfHash, Jbig2Globals, PdfHashHasher>;

// Decodes `source` at `level`. False, with `reason`, when it cannot, and with "budget" once `work`, which
// every row pays, stops. True with a `reason` for a picture that lacks something: "damaged", "smask".
// `globals`: what is kept of /JBIG2Globals, which the images of a document share; nullptr decodes them for this one.
bool DecodeImage(const PdfFile& file, const ImageSource& source, gfx::Image& out, std::string* reason, int level,
                 PageWork& work, Jbig2GlobalsCache* globals = nullptr);

// Decoded images keyed by PdfFile::ValueHash of the image's entry (its dictionary, data and
// soft mask, whatever the object numbers) and the level, least recently used evicted beyond a
// byte budget; an image bigger than the budget is handed out but not kept. Safe to use from any
// number of threads at once; images handed out stay valid as long as their holders keep them,
// evicted or not.
class ImageCache {
public:
    static constexpr size_t kDefaultBudget = 128u << 20;

    static constexpr size_t kGlobalsBudget = 8u << 20;

    explicit ImageCache(size_t budgetBytes = kDefaultBudget) : cache_(budgetBytes), globals_(kGlobalsBudget) {}

    // `source` at `level`: from the cache, reduced from a finer level in the cache, or decoded now
    // (DecodeImage); kept when it fits, but for an inline image, which has no hash of its own.
    // What a picture lacks is said each time. Nullptr, with `reason`, when it does not decode; failures are not kept.
    // `kept` (may be nullptr) tells whether the cache holds the image handed out.
    std::shared_ptr<const gfx::Image> Load(const PdfFile& file, const ImageSource& source, std::string* reason, int level,
                                           PageWork& work, bool* kept = nullptr);

    size_t Bytes() const { return cache_.Bytes(); }
    size_t Count() const { return cache_.Count(); }
    void Clear() {
        cache_.Clear();
        globals_.Clear();
    }

private:
    struct Key {
        PdfHash hash;
        int level = 0;
        bool operator==(const Key& o) const { return hash == o.hash && level == o.level; }
    };
    struct KeyHasher {
        size_t operator()(const Key& k) const {
            return PdfHashHasher()(k.hash) ^ static_cast<size_t>(static_cast<uint64_t>(k.level) * 0x9E3779B97F4A7C15ull);
        }
    };

    struct Kept {
        gfx::Image image;
        std::string lacks;  // the reason DecodeImage gives with a picture; empty for a whole one
    };

    LruCache<Key, Kept, KeyHasher> cache_;
    Jbig2GlobalsCache globals_;
};

// The process's image cache, which preview builds share.
ImageCache& SharedImageCache();

} // namespace rgui::pdf
