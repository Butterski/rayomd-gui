// SPDX-License-Identifier: Apache-2.0
#include "pdf/images.h"

#include "gfx/kernels.h"
#include "pdf/ccitt.h"
#include "pdf/jpeg.h"
#include "pdf/jpx.h"
#include "pdf/pixel_rows.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace rgui::pdf {
namespace {

// What stands for the rows an image and a mask lack.
constexpr uint32_t kWhite = 0xFFFFFFFFu, kBlack = 0xFF000000u;
constexpr int kMaxSide = 65535;
// What an image costs beside its rows, in units of PageWork::Decode: its dictionary, its buffers, a place in the lists.
constexpr uint64_t kImageUnits = 10000;

bool Fail(std::string* reason, std::string what) {
    if (reason) *reason = std::move(what);
    return false;
}

// Why an image ends without a picture: the page's work is spent, or its data gives nothing.
bool FailEmpty(const PageWork& work, std::string* reason) {
    return Fail(reason, work.Stopped() ? "budget" : "damaged");
}

struct Size {
    int width = 0, height = 0;
    bool operator==(const Size& o) const { return width == o.width && height == o.height; }
};

// The size an image's dictionary gives; 0 by 0 for none and one too large.
Size ReadSize(const PdfFile& file, const ImageSource& source) {
    const int64_t w = ImageEntry(file, source, "Width", "W").Int(0), h = ImageEntry(file, source, "Height", "H").Int(0);
    if (w <= 0 || h <= 0 || w > kMaxSide || h > kMaxSide) return {};
    return {static_cast<int>(w), static_cast<int>(h)};
}

enum class Role : uint8_t { Image, SoftMask, StencilMask };

struct Mask {
    ImageSource source;
    Role role;
};

// The mask of an image that is a picture of its own: its /SMask, else a /Mask that is a stencil.
std::optional<Mask> MaskOf(const PdfFile& file, const ImageSource& source) {
    if (source.isInline || IsStencil(file, source)) return std::nullopt;
    const PdfValue& dict = file.Resolve(*source.entry);
    for (const Role role : {Role::SoftMask, Role::StencilMask}) {
        const PdfValue* const entry = dict.Find(role == Role::SoftMask ? "SMask" : "Mask");
        if (entry && file.Resolve(*entry).IsStream()) return Mask{{entry, source.resources, {}, false}, role};
    }
    return std::nullopt;
}

struct Sizes {
    Size own, mask;              // the mask's: 0 by 0 without one that has a size
    std::optional<Mask> source;  // the mask
};

bool ReadSizes(const PdfFile& file, const ImageSource& source, Sizes& out) {
    out.own = ReadSize(file, source);
    if (out.own.width == 0) return false;
    out.source = MaskOf(file, source);
    if (out.source) out.mask = ReadSize(file, out.source->source);
    return true;
}

// The numbers of an array of `count`; none for any other value.
std::vector<double> Numbers(const PdfFile& file, const PdfValue& value, size_t count) {
    const auto items = value.Array();
    std::vector<double> numbers(items.size() == count ? count : 0);
    for (size_t i = 0; i < numbers.size(); i++) {
        if (!file.Number(items[i], numbers[i]) || !(numbers[i] > -1e9 && numbers[i] < 1e9)) return {};
    }
    return numbers;
}

bool TooLarge(int width, int height, int shift) {
    return static_cast<uint64_t>(gfx::ReducedSize(width, shift)) *
               static_cast<uint64_t>(gfx::ReducedSize(height, shift)) >
           kMaxDrawnPixels;
}

// What an image's dictionary says of its samples.
struct Samples {
    std::shared_ptr<const ColorSpace> space;  // nullptr where a codec says it alone
    RowShape shape;                           // no components without a space
    std::vector<double> decode;               // empty for the space's own
    std::vector<int> key;                     // empty for none
    bool stencil = false;
    int opacity = 0;                          // /SMaskInData, where it counts
};

bool ReadSamples(const PdfFile& file, const ImageSource& source, Role role, ImageCodec codec, PageWork& work,
                 Samples& out, std::string* reason) {
    static const PdfValue kNone{};
    // The data of these says of itself what it is, and has eight bits a sample.
    const bool own = codec == ImageCodec::Dct || codec == ImageCodec::Jpx;
    out.stencil = role == Role::StencilMask || (role == Role::Image && IsStencil(file, source));
    const PdfValue& named = ImageEntry(file, source, "ColorSpace", "CS");
    if (out.stencil) {
        out.space = ColorSpace::Device(1);
    } else if (!named.IsNull() || !own) {
        out.space = ColorSpace::Read(file, named, source.resources ? *source.resources : kNone, work, reason);
        if (!out.space) return false;
        if (out.space->Kind() == ColorSpace::Family::Pattern) return Fail(reason, "colorspace:Pattern");
    }
    const int64_t bits = out.stencil ? 1 : own ? 8 : ImageEntry(file, source, "BitsPerComponent", "BPC").Int(8);
    if (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 16) return Fail(reason, "bpc");
    out.shape.bits = static_cast<int>(bits);
    out.shape.components = out.space ? out.space->Components() : 0;
    const Size size = ReadSize(file, source);
    if (size.width == 0) return Fail(reason, "dimensions");
    out.shape.width = size.width;
    out.shape.height = size.height;
    const PdfValue& dict = file.Resolve(*source.entry);
    const bool bare = role == Role::Image && !out.stencil && !source.isInline && !file.Get(dict, "SMask").IsStream();
    if (bare && codec == ImageCodec::Jpx) {
        out.opacity = static_cast<int>(std::clamp<int64_t>(file.Get(dict, "SMaskInData").Int(0), 0, 2));
    }
    if (!out.space) return true;

    const size_t pairs = 2 * static_cast<size_t>(out.shape.components);
    std::vector<double> usual(pairs);
    out.space->DefaultDecode(out.shape.bits, usual.data());
    out.decode = Numbers(file, ImageEntry(file, source, "Decode", "D"), pairs);
    if (out.decode == usual) out.decode.clear();
    if (bare) {
        const std::vector<double> range = Numbers(file, file.Get(dict, "Mask"), pairs);
        out.key.assign(range.begin(), range.end());
    }
    return true;
}

// The /DecodeParms of CCITTFaxDecode; no columns for more than are read.
CcittParams ReadCcittParams(const PdfFile& file, const PdfValue& dict) {
    CcittParams out;
    out.k = file.Get(dict, "K").Int(out.k);
    out.endOfLine = file.Get(dict, "EndOfLine").Bool(out.endOfLine);
    out.byteAlign = file.Get(dict, "EncodedByteAlign").Bool(out.byteAlign);
    out.endOfBlock = file.Get(dict, "EndOfBlock").Bool(out.endOfBlock);
    out.blackIs1 = file.Get(dict, "BlackIs1").Bool(out.blackIs1);
    out.rows = file.Get(dict, "Rows").Int(out.rows);
    out.damagedRowsBeforeError = file.Get(dict, "DamagedRowsBeforeError").Int(out.damagedRowsBeforeError);
    const int64_t columns = file.Get(dict, "Columns").Int(out.columns);
    out.columns = columns >= 1 && columns <= kMaxCcittColumns ? static_cast<int>(columns) : 0;
    return out;
}

// The colours of `pixels` under the grays of `mask`; `matte`, when there is one, taken out of them.
void Cover(uint32_t* pixels, const uint32_t* mask, const std::optional<uint32_t>& matte, size_t count) {
    const gfx::ImageKernels& kernels = gfx::ActiveKernels().image;
    if (matte) {
        kernels.premultiplyMatte(pixels, mask, *matte, count);
    } else {
        kernels.premultiply(pixels, mask, count);
    }
}

std::shared_ptr<const Jbig2Globals> LoadGlobals(const PdfFile& file, const PdfValue& entry, Jbig2GlobalsCache* cache,
                                                PageWork& work) {
    PdfHash hash;
    if (cache) {
        hash = file.ValueHash(entry);
        if (auto found = cache->Find(hash)) return found;
    }
    DecodedStream data;
    if (!DecodeStream(file, entry, kMaxWholeBytes, work, data, nullptr) || data.codec != ImageCodec::None) {
        return nullptr;
    }
    const std::string_view bytes = data.data.bytes;
    auto globals = ReadJbig2Globals(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), work);
    return globals && cache ? cache->Insert(hash, globals, BytesOf(*globals)) : globals;
}

// An image on its way from rows to pixels; a mask as a picture in gray, white where it shows the image.
class Picture {
public:
    // Opens `source`, some of whose `level` halvings its codec may make.
    bool Open(const PdfFile& file, const ImageSource& source, Role role, int level, Jbig2GlobalsCache* globals,
              PageWork& work, std::string* reason);

    int Width() const { return rows_->width; }
    int Height() const { return rows_->height; }
    // What its samples are colours of.
    const ColorSpace& Space() const { return *space_; }
    bool Damaged() const { return rows_->damaged; }

    // The next row; false after the last one there is, and once `work` stops.
    bool Next(uint32_t* out, PageWork& work);
    // The whole picture at `level`, that of Open or one above.
    bool Read(int level, gfx::Image& out, PageWork& work, std::string* reason);

private:
    bool OpenRows(const PdfFile& file, const ImageSource& source, DecodedStream data, const Samples& samples, int level,
                  Jbig2GlobalsCache* globals, PageWork& work, std::string* reason);

    PdfData data_;  // what the codec's rows read
    std::unique_ptr<ImageRows> rows_;
    std::shared_ptr<const ColorSpace> space_;
    std::optional<PixelRows> samples_;  // none for rows that are pixels
    std::vector<uint32_t> opacities_;   // of a row, as grays
    uint32_t missing_ = kWhite;
    bool opaque_ = true;
    int applied_ = 0;  // halvings the codec makes
};

bool Picture::OpenRows(const PdfFile& file, const ImageSource& source, DecodedStream data, const Samples& samples,
                       int level, Jbig2GlobalsCache* globals, PageWork& work, std::string* reason) {
    // Three colours of a codec are pixels at once.
    const bool rgb = (!samples.space || samples.space->Kind() == ColorSpace::Family::Rgb) && samples.decode.empty() &&
                     samples.key.empty();
    switch (data.codec) {
        case ImageCodec::None:
        case ImageCodec::Rows:
            rows_ = OpenStreamRows(file, source, std::move(data), samples.shape, work, reason);
            break;
        case ImageCodec::Dct: {
            JpegUse use;
            use.colors = rgb ? JpegColors::Rgb : JpegColors::Samples;
            use.scaleShift = applied_ = std::min(level, 3);
            if (data.parms) {
                use.transform = static_cast<int>(
                    std::clamp<int64_t>(file.Get(*data.parms, "ColorTransform").Int(-1), -1, 1));
            }
            data_ = std::move(data.data);
            rows_ = OpenJpeg(reinterpret_cast<const uint8_t*>(data_.bytes.data()), data_.bytes.size(), use, work,
                             reason);
            break;
        }
        case ImageCodec::Jpx: {
            JpxUse use;
            use.components = samples.shape.components;
            use.indexed = samples.space && samples.space->Kind() == ColorSpace::Family::Indexed;
            use.rgb = rgb;
            use.opacity = samples.opacity;
            use.level = level;
            data_ = std::move(data.data);
            rows_ = OpenJpx(reinterpret_cast<const uint8_t*>(data_.bytes.data()), data_.bytes.size(), use, work,
                            applied_, reason);
            break;
        }
        case ImageCodec::Jbig2: {
            std::shared_ptr<const Jbig2Globals> shared;
            const PdfValue* const entry = data.parms ? file.Resolve(*data.parms).Find("JBIG2Globals") : nullptr;
            if (entry && !(shared = LoadGlobals(file, *entry, globals, work))) return FailEmpty(work, reason);
            data_ = std::move(data.data);
            rows_ = OpenJbig2(reinterpret_cast<const uint8_t*>(data_.bytes.data()), data_.bytes.size(), shared.get(),
                              samples.shape, work, reason);
            break;
        }
        case ImageCodec::Ccitt: {
            const CcittParams params = data.parms ? ReadCcittParams(file, *data.parms) : CcittParams();
            if (params.columns < 1) return Fail(reason, "dimensions");
            data_ = std::move(data.data);
            rows_ = OpenCcitt(reinterpret_cast<const uint8_t*>(data_.bytes.data()), data_.bytes.size(), params,
                              samples.shape, work);
            break;
        }
    }
    return rows_ != nullptr;
}

bool Picture::Open(const PdfFile& file, const ImageSource& source, Role role, int level, Jbig2GlobalsCache* globals,
                   PageWork& work, std::string* reason) {
    DecodedStream data;
    Samples samples;
    if (!DecodeSource(file, source, kMaxWholeBytes, work, data, reason, true) ||
        !ReadSamples(file, source, role, data.codec, work, samples, reason) ||
        !OpenRows(file, source, std::move(data), samples, level, globals, work, reason)) {
        return false;
    }
    if (static_cast<uint64_t>(rows_->width) * static_cast<uint64_t>(rows_->height) << 2 * applied_ > kMaxImagePixels) {
        return Fail(reason, "too-large");
    }
    if (rows_->components != samples.shape.components) {
        // What the data says of itself goes before a space it does not fit.
        samples.space = ColorSpace::Device(rows_->components);
        samples.decode.clear();
        samples.key.clear();
    }
    space_ = samples.space;
    if (role != Role::Image) missing_ = kBlack;
    opaque_ = rows_->opacity == ImageRows::Opacity::None;
    if (rows_->pixels) return true;
    std::vector<double>& decode = samples.decode;
    if (samples.stencil && role == Role::Image) {
        if (rows_->bits != 1) return Fail(reason, "bpc");
        // A 0 paints, unless /Decode turns the bits around.
        samples_ = PixelRows::Stencil(decode.empty() || decode[0] <= decode[1] ? 0 : 1);
        missing_ = 0;
    } else {
        if (samples.stencil) {
            decode = decode.empty() ? std::vector<double>{1, 0} : std::vector<double>{1 - decode[0], 1 - decode[1]};
        }
        samples_.emplace(space_, rows_->bits, decode.empty() ? nullptr : decode.data(),
                         samples.key.empty() ? nullptr : samples.key.data(), work);
    }
    opaque_ = opaque_ && missing_ != 0 && samples.key.empty();
    return true;
}

bool Picture::Next(uint32_t* out, PageWork& work) {
    const size_t width = static_cast<size_t>(rows_->width);
    if (samples_) {
        const uint8_t* const row = rows_->Next();
        if (!row || !samples_->Row(row, width, out, work)) return false;
    } else if (!rows_->NextPixels(out) || !work.Decode(width + PixelRows::kRowUnits)) {
        return false;
    }
    if (rows_->opacity != ImageRows::Opacity::None) {
        opacities_.resize(width);
        gfx::ActiveKernels().image.grayToPixels(rows_->OpacityRow(), opacities_.data(), width);
        // Colours multiplied already are those blended with black.
        const bool multiplied = rows_->opacity == ImageRows::Opacity::Multiplied;
        Cover(out, opacities_.data(), multiplied ? std::optional<uint32_t>(0) : std::nullopt, width);
    }
    return true;
}

// False too once `work` stops.
bool AllOpaque(const gfx::Image& image, PageWork& work) {
    constexpr size_t kStep = size_t(1) << 16;
    for (size_t at = 0; at < image.pixels.size(); at += kStep) {
        const size_t count = std::min(kStep, image.pixels.size() - at);
        if (gfx::ActiveKernels().image.commonBits(image.pixels.data() + at, count) >> 24 != 255 || !work.Poll()) {
            return false;
        }
    }
    return true;
}

bool Picture::Read(int level, gfx::Image& out, PageWork& work, std::string* reason) {
    const int shift = level - applied_, width = rows_->width, height = rows_->height;
    if (TooLarge(width, height, shift)) return Fail(reason, "size");
    int read = 0;
    const auto fill = [&](auto& reducer) {
        while (read > 0 && read < height && work.Decode(static_cast<uint64_t>(out.width)) &&
               reducer.FillRow(missing_)) {}
    };
    if (const uint32_t* const colors = samples_ ? samples_->BitColors() : nullptr; colors && shift > 0) {
        gfx::BitReducer reducer(width, height, shift, colors, out);
        const uint64_t units = static_cast<uint64_t>(width) / 8 + PixelRows::kRowUnits;
        for (; read < height; read++) {
            const uint8_t* const row = rows_->Next();
            if (!row || !work.Decode(units)) break;
            reducer.Add(row);
        }
        fill(reducer);
    } else {
        gfx::Reducer reducer(width, height, shift, out);
        for (; read < height; read++) {
            uint32_t* const room = reducer.Room();
            if (!Next(room, work)) break;
            reducer.Add(room);
        }
        fill(reducer);
    }
    if (read == 0) return FailEmpty(work, reason);
    out.opaque = opaque_ || AllOpaque(out, work);
    return !work.Stopped() || FailEmpty(work, reason);
}

// Where the centre of pixel `i` of `to` lies among `from`: the pixel before it, and the weight, of 256, of the
// one after.
void Place(int i, int from, int to, int& at, uint32_t& weight) {
    const int64_t step = (static_cast<int64_t>(from) << 16) / to;
    const int64_t place = std::clamp<int64_t>(step * i + step / 2 - 32768, 0, static_cast<int64_t>(from - 1) << 16);
    at = static_cast<int>(place >> 16);
    weight = static_cast<uint32_t>(place >> 8 & 255);
}

// `image` at another size, bilinear with its edges clamped; not whole once `work` stops.
gfx::Image Stretched(gfx::Image&& image, int width, int height, PageWork& work) {
    if (image.width == width && image.height == height) return std::move(image);
    gfx::Image out;
    out.width = width;
    out.height = height;
    out.pixels.resize(static_cast<size_t>(width) * static_cast<size_t>(height));
    const size_t across = static_cast<size_t>(width), columns = static_cast<size_t>(image.width);
    const bool plain = image.pixels.size() == 1;  // a colour for its mask alone
    // The kernel reads pairs of columns: the last column is the second of its pair, a lone one twice there.
    uint32_t lone[4];
    std::vector<int32_t> xs(across);
    std::vector<uint32_t> ws(across);
    for (int x = 0; x < width; x++) {
        int at = 0;
        uint32_t weight = 0;
        Place(x, image.width, width, at, weight);
        const bool last = at > 0 && at == image.width - 1;
        xs[static_cast<size_t>(x)] = last ? at - 1 : at;
        ws[static_cast<size_t>(x)] = last ? 256u << 16 : (256 - weight) | weight << 16;
    }
    for (int y = 0; y < height && work.Decode(across); y++) {
        uint32_t* const row = out.pixels.data() + static_cast<size_t>(y) * across;
        if (plain) {
            std::fill_n(row, across, image.pixels[0]);
            continue;
        }
        int at = 0;
        uint32_t weight = 0;
        Place(y, image.height, height, at, weight);
        const uint32_t* above = image.pixels.data() + static_cast<size_t>(at) * columns;
        const uint32_t* below = at + 1 < image.height ? above + columns : above;
        if (columns == 1) {
            lone[0] = lone[1] = *above;
            lone[2] = lone[3] = *below;
            above = lone;
            below = lone + 2;
        }
        gfx::ActiveKernels().bilinearRow(above, below, weight, xs.data(), ws.data(), across, row);
    }
    return out;
}

// An image and a mask of one size, read together, so that what is reduced is premultiplied.
bool ReadTogether(Picture& colors, Picture& mask, const std::optional<uint32_t>& matte, int level, gfx::Image& out,
                  PageWork& work, std::string* reason) {
    const int width = colors.Width(), height = colors.Height();
    if (TooLarge(width, height, level)) return Fail(reason, "size");
    gfx::Reducer reducer(width, height, level, out);
    std::vector<uint32_t> grays(static_cast<size_t>(width));
    for (int y = 0; y < height; y++) {
        uint32_t* const row = reducer.Room();
        if (!colors.Next(row, work)) {
            if (y == 0 || work.Stopped()) return FailEmpty(work, reason);
            std::fill_n(row, width, kWhite);
        }
        if (!mask.Next(grays.data(), work)) {
            if (work.Stopped()) return FailEmpty(work, reason);
            std::fill(grays.begin(), grays.end(), kBlack);
        }
        Cover(row, grays.data(), matte, grays.size());
        reducer.Add(row);
        if (!work.Decode(grays.size())) return FailEmpty(work, reason);
    }
    return true;
}

// The same of two of different sizes: each at a level of its own, then as large as they are drawn.
bool ReadApart(Picture& colors, int colorsLevel, Picture& mask, int maskLevel, const std::optional<uint32_t>& matte,
               Size drawn, gfx::Image& out, PageWork& work, std::string* reason) {
    if (TooLarge(drawn.width, drawn.height, 0)) return Fail(reason, "size");
    gfx::Image grays;
    if (!colors.Read(colorsLevel, out, work, reason) || !mask.Read(maskLevel, grays, work, reason)) return false;
    out = Stretched(std::move(out), drawn.width, drawn.height, work);
    grays = Stretched(std::move(grays), drawn.width, drawn.height, work);
    const size_t across = static_cast<size_t>(drawn.width);
    for (size_t at = 0; at < out.pixels.size() && work.Decode(across); at += across) {
        Cover(out.pixels.data() + at, grays.pixels.data() + at, matte, across);
    }
    return true;
}

// The colour that the image under `mask` was blended with, if any.
std::optional<uint32_t> ReadMatte(const PdfFile& file, const Mask& mask, const ColorSpace& space) {
    const PdfValue& blended = file.Get(file.Resolve(*mask.source.entry), "Matte");
    const std::vector<double> color = Numbers(file, blended, static_cast<size_t>(space.Components()));
    return color.empty() ? std::nullopt : std::optional<uint32_t>(space.Rgb(color.data()));
}

} // namespace

int ImageLevel(int width, int height, double deviceWidth, double deviceHeight) {
    if (width <= 0 || height <= 0 || !(deviceWidth >= 0 && deviceWidth < 1e9) ||
        !(deviceHeight >= 0 && deviceHeight < 1e9)) {
        return 0;
    }
    int level = 0;
    while (level < kMaxImageLevel) {
        const int next = level + 1;
        if (gfx::ReducedSize(width, next) < deviceWidth || gfx::ReducedSize(height, next) < deviceHeight) break;
        level = next;
    }
    return level;
}

gfx::Image ReduceImage(const gfx::Image& image, int shift, PageWork* work) {
    if (shift <= 0 || image.width <= 0 || image.height <= 0) return image;
    gfx::Image out;
    out.opaque = image.opaque;
    gfx::Reducer reducer(image.width, image.height, shift, out);
    for (int y = 0; y < image.height && (!work || work->Poll()); y++) {
        reducer.Add(image.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(image.width));
    }
    return out;
}

const PdfValue& ImageEntry(const PdfFile& file, const ImageSource& source, std::string_view key,
                           std::string_view brief) {
    const PdfValue& dict = file.Resolve(*source.entry);
    const PdfValue& value = file.Get(dict, key);
    return value.IsNull() && source.isInline ? file.Get(dict, brief) : value;
}

bool IsStencil(const PdfFile& file, const ImageSource& source) {
    return ImageEntry(file, source, "ImageMask", "IM").Bool(false);
}

bool ImageSize(const PdfFile& file, const ImageSource& source, int& width, int& height) {
    Sizes sizes;
    if (!ReadSizes(file, source, sizes)) return false;
    width = std::max(sizes.own.width, sizes.mask.width);
    height = std::max(sizes.own.height, sizes.mask.height);
    return true;
}

bool DecodeImage(const PdfFile& file, const ImageSource& source, gfx::Image& out, std::string* reason, int level,
                 PageWork& work, Jbig2GlobalsCache* globals) {
    if (!work.Decode(kImageUnits)) return FailEmpty(work, reason);
    level = std::clamp(level, 0, kMaxImageLevel);
    Sizes sizes;
    if (!ReadSizes(file, source, sizes)) return Fail(reason, "dimensions");
    const Size drawn = {gfx::ReducedSize(std::max(sizes.own.width, sizes.mask.width), level),
                        gfx::ReducedSize(std::max(sizes.own.height, sizes.mask.height), level)};

    // The mask first: an image without one reads its data at another level.
    Picture colors, alpha;
    const bool same = sizes.own == sizes.mask;
    const int maskLevel = same ? 0 : ImageLevel(sizes.mask.width, sizes.mask.height, drawn.width, drawn.height);
    const bool masked = sizes.mask.width > 0 &&
                        alpha.Open(file, sizes.source->source, sizes.source->role, maskLevel, globals, work, nullptr);
    const int ownLevel = same && masked ? 0
                                        : std::min(level, ImageLevel(sizes.own.width, sizes.own.height, drawn.width,
                                                                     drawn.height));
    const bool opened = !work.Stopped() && colors.Open(file, source, Role::Image, ownLevel, globals, work, reason);
    if (work.Stopped()) return FailEmpty(work, reason);
    if (!opened) return false;

    gfx::Image image;
    if (!masked) {
        if (!colors.Read(ownLevel, image, work, reason)) return false;
        if (sizes.source) Fail(reason, "smask");
    } else {
        const std::optional<uint32_t> matte = ReadMatte(file, *sizes.source, colors.Space());
        if (same && colors.Width() == alpha.Width() && colors.Height() == alpha.Height()) {
            if (!ReadTogether(colors, alpha, matte, level, image, work, reason)) return false;
        } else {
            // Of one size by their dictionaries, but not by their data: nothing of the level is taken yet.
            const int left = same ? level : 0;
            if (!ReadApart(colors, ownLevel + left, alpha, maskLevel + left, matte, drawn, image, work, reason)) {
                return false;
            }
        }
        image.opaque = AllOpaque(image, work);
        if (work.Stopped()) return FailEmpty(work, reason);
    }
    if (colors.Damaged() || (masked && alpha.Damaged())) Fail(reason, "damaged");
    out = std::move(image);
    return true;
}

std::shared_ptr<const gfx::Image> ImageCache::Load(const PdfFile& file, const ImageSource& source, std::string* reason,
                                                   int level, PageWork& work, bool* kept) {
    level = std::clamp(level, 0, kMaxImageLevel);
    if (kept) *kept = !source.isInline;
    PdfHash hash;
    std::shared_ptr<Kept> made;
    const auto handOut = [&](const std::shared_ptr<const Kept>& from) {
        if (!from->lacks.empty()) Fail(reason, from->lacks);
        return std::shared_ptr<const gfx::Image>(from, &from->image);
    };
    if (!source.isInline) {
        hash = file.ValueHash(*source.entry);
        if (const auto found = cache_.Find({hash, level})) return handOut(found);
        // A finer level kept: reduced from it, no decoding.
        for (int finer = level - 1; finer >= 0 && !made; finer--) {
            const auto fine = cache_.Find({hash, finer});
            if (fine) made = std::make_shared<Kept>(Kept{ReduceImage(fine->image, level - finer, &work), fine->lacks});
        }
        if (work.Stopped()) {
            Fail(reason, "budget");
            return nullptr;
        }
    }
    if (!made) {
        made = std::make_shared<Kept>();
        std::string why;
        const bool decoded = DecodeImage(file, source, made->image, &why, level, work, &globals_);
        if (!decoded) {
            Fail(reason, std::move(why));
            return nullptr;
        }
        made->lacks = std::move(why);
    }
    if (source.isInline) return handOut(made);
    made->image.id = hash.lo ^ (static_cast<uint64_t>(level) << 56);
    const size_t bytes = gfx::HeldBytes(made->image.pixels) + sizeof(Kept);
    return handOut(cache_.Insert({hash, level}, std::move(made), bytes, kept));
}

ImageCache& SharedImageCache() {
    static ImageCache cache;
    return cache;
}

} // namespace rgui::pdf
