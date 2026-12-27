// SPDX-License-Identifier: Apache-2.0
// The JPEG 2000 decoder: codestreams that OpenJPEG 2.5.4 made of a synthetic image, one a feature (tests/data/jpx, from
// RayoPDF's tests), whose components have the hash of those OpenJPEG decodes, at full size and reduced; the transforms
// against plain lifting; the channels of JP2 files built here; opacity in a PDF's image; and damage.
#include "runner.h"

#include "jpx_encoder.h"
#include "pdf_testing.h"

#include "common/file_io.h"
#include "pdf/images.h"
#include "pdf/jpx.h"
#include "pdf/jpx_internal.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using namespace rgui::pdf::jpx;
namespace jpxtest = rgui::jpxtest;
namespace jbig2test = rgui::jbig2test;
using rgui::pdf::ImageRows;
using rgui::pdf::JpxUse;
using rgui::pdf::PageWork;

struct Vector {
    const char* name;
    bool lossless;     // decodes to the synthetic image
    uint64_t hash[3];  // of OpenJPEG's components at 1/1, 1/2 and 1/4 (0: it has no such resolution)
};
constexpr Vector kVectors[] = {
    {"rev_gray", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"rev_rgb", true, {0xa2f0ad0124ffabd0, 0xb7070d5098593f84, 0x7583d3e8b61c5f9d}},
    {"irr_rgb", false, {0x6473fcb6427a3b12, 0x01737085f04d7117, 0x701c7547c7ba8cad}},
    {"irr_gray_layers", false, {0xec691ece1ffa8c19, 0x25e68c3062b88fb8, 0x44b421403cb14952}},
    {"lrcp", true, {0xa2f0ad0124ffabd0, 0xb7070d5098593f84, 0x7583d3e8b61c5f9d}},
    {"rlcp", true, {0xa2f0ad0124ffabd0, 0xb7070d5098593f84, 0x7583d3e8b61c5f9d}},
    {"rpcl", true, {0xa2f0ad0124ffabd0, 0xb7070d5098593f84, 0x7583d3e8b61c5f9d}},
    {"pcrl", true, {0xa2f0ad0124ffabd0, 0xb7070d5098593f84, 0x7583d3e8b61c5f9d}},
    {"cprl", true, {0xa2f0ad0124ffabd0, 0xb7070d5098593f84, 0x7583d3e8b61c5f9d}},
    {"bypass", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"reset", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"termall", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"causal", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"predictable", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"segmentation", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"all_styles", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"all_styles_irr", false, {0x4b3121af2566fa25, 0x8019d076f78c1cff, 0x2ba2f1afe1e21875}},
    {"tiles", true, {0xa2f0ad0124ffabd0, 0xdbc7d1b726d2ea09, 0}},
    {"sop_eph", true, {0xa2f0ad0124ffabd0, 0xb7070d5098593f84, 0x7583d3e8b61c5f9d}},
    {"poc", true, {0xa2f0ad0124ffabd0, 0xb7070d5098593f84, 0x7583d3e8b61c5f9d}},
    {"roi", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"plt_tlm", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"gray16", true, {0x9a7671d118dee2bc, 0xcfa0b974e325effb, 0x69b442799ae06c45}},
    {"gray12_irr", false, {0xc0c60238b7129e9f, 0x81a9f8e318e11eb5, 0x599d7322c631f5e6}},
    {"gray4", true, {0x7d606c836ababd4b, 0x7fc495368c53ae67, 0x19d6cd514a60b3de}},
    {"signed", true, {0xad653a638c56f7d3, 0x5e6c7d91e4ffbf4b, 0xd575435888f63367}},
    {"levels0", true, {0x6f3037de3c83799b, 0, 0}},
    {"block_wide", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0}},
    {"guard1", false, {0x6b8df55d11f86660, 0xee04ebce622638f2, 0xf2055b2472b5753c}},
    {"subsampled", true, {0x3544c1ed26ffded5, 0xb710aafea55bdbaa, 0xaa9fad1ecb237f23}},
    {"layers_gray", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    // Blocks of 16 x 16, so of more than one stripe (OpenJPEG 2.5.0): contexts that end with a stripe, all styles.
    {"causal_stripes", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"all_styles_stripes", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    // Images and tiles off the grid's origin, with precincts, regions, guard bits and chroma (OpenJPEG 2.5.4).
    {"offset_chroma", false, {0x8bd2c0e305acf9e9, 0x11736cb0d768844f, 0xb55ba2b6fe637cca}},
    {"offset_cprl", false, {0x0e75b732429af204, 0x86a24c81fecb44de, 0x9537316648599102}},
    {"offset_pcrl", false, {0x3b101de94af2602f, 0x60492a9373a9f073, 0}},
    {"offset_rpcl", false, {0x915470d1c0d77938, 0, 0}},
    {"offset_sop", false, {0xe612d62f75addb65, 0xba6fb9545fef7d85, 0xb107d98ad6813965}},
    {"coc_qcc", false, {0x7ccd0eb2a3851808, 0, 0}},
    {"ppm", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"ppt", true, {0x6f3037de3c83799b, 0x1bc485fbaf7ccc5b, 0x4223a1023433da1f}},
    {"derived", false, {0x12642380cc8c3bee, 0x7572c77dcf814250, 0xf2055b2472b5753c}},
};

std::string Load(const std::string& name) {
    std::string bytes;
    CHECK(RayoMd::File::ReadAll(
        RayoMd::File::PathFromUtf8(std::string(rgui::test::SourceDir()) + "/tests/data/jpx/" + name), 1u << 20, bytes));
    return bytes;
}

const uint8_t* Bytes(const std::string& data) { return reinterpret_cast<const uint8_t*>(data.data()); }

// The synthetic image of the vectors (make_jpx_vectors.py's sample()), at component coordinates.
int32_t Sample(int x, int y, int c, int bits, bool isSigned) {
    const int32_t v = (x * 13 + y * 7 + c * 61 + ((x * y) >> 2) + ((x ^ (y * 3)) & 15) * 9) % (int32_t(1) << bits);
    return isSigned ? v - (int32_t(1) << (bits - 1)) : v;
}

struct Component {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<int32_t> samples;
};

// The components as they are decoded.
class Components final : public TileSink {
public:
    explicit Components(const CodestreamInfo& info, int reduce) {
        const auto ceil = [&](uint32_t v, uint32_t by) { return ((v + by - 1) / by + (1u << reduce) - 1) >> reduce; };
        for (const ComponentInfo& c : info.components) {
            x0.push_back(ceil(info.x0, c.dx));
            y0.push_back(ceil(info.y0, c.dy));
            Component out;
            out.width = ceil(info.x1, c.dx) - x0.back();
            out.height = ceil(info.y1, c.dy) - y0.back();
            out.samples.resize(static_cast<size_t>(out.width) * out.height);
            all.push_back(out);
        }
    }
    bool Tile(const TileComponent* components) override {
        for (size_t c = 0; c < all.size(); c++) {
            const TileComponent& t = components[c];
            for (uint32_t j = 0; j < t.height; j++) {
                t.Row(j, t.width,
                      all[c].samples.data() + static_cast<size_t>(t.y0 - y0[c] + j) * all[c].width + (t.x0 - x0[c]));
            }
        }
        return true;
    }
    // FNV-1a over each component's width, height and samples.
    uint64_t Hash() const {
        uint64_t h = 0xCBF29CE484222325ull;
        const auto mix = [&h](uint32_t v) {
            for (int i = 0; i < 4; i++) h = (h ^ ((v >> (8 * i)) & 0xFF)) * 0x100000001B3ull;
        };
        for (const Component& c : all) {
            mix(c.width);
            mix(c.height);
            for (const int32_t v : c.samples) mix(static_cast<uint32_t>(v));
        }
        return h;
    }

    std::vector<Component> all;
    std::vector<uint32_t> x0, y0;
};

std::string Two(uint32_t v) { return std::string{static_cast<char>(v >> 8), static_cast<char>(v)}; }
std::string Four(uint32_t v) { return Two(v >> 16) + Two(v & 0xFFFF); }

std::string Box(const char* type, const std::string& body) {
    return Four(static_cast<uint32_t>(body.size() + 8)) + type + body;
}

std::string Enumerated(uint32_t space) { return Box("colr", std::string("\x01\x00\x00", 3) + Four(space)); }

// A JP2 file: signature, file type, header (image header, `header` boxes), `after` boxes, then the
// codestream.
std::string Jp2(const std::string& codestream, uint32_t width, uint32_t height, int components,
                const std::string& header, const std::string& after = std::string()) {
    const std::string ihdr = Box("ihdr", Four(height) + Four(width) + Two(static_cast<uint32_t>(components)) +
                                             std::string("\x07\x07\x00\x00", 4));
    return std::string("\x00\x00\x00\x0cjP  \r\n\x87\n", 12) + Box("ftyp", std::string("jp2 \0\0\0\0jp2 ", 12)) +
           Box("jp2h", ihdr + header) + after + Box("jp2c", codestream);
}

struct Picture {
    std::unique_ptr<ImageRows> rows;
    std::string reason;
    std::vector<uint8_t> samples;    // all rows
    std::vector<uint8_t> opacities;
    int applied = 0;
};

Picture Open(const std::string& data, const JpxUse& use = {}) {
    Picture out;
    static PageWork work;
    work = PageWork();
    out.rows = rgui::pdf::OpenJpx(Bytes(data), data.size(), use, work, out.applied, &out.reason);
    if (!out.rows) return out;
    CHECK(!out.rows->pixels && out.rows->bits == 8);
    const size_t width = static_cast<size_t>(out.rows->width);
    while (const uint8_t* const row = out.rows->Next()) {
        out.samples.insert(out.samples.end(), row, row + width * static_cast<size_t>(out.rows->components));
        if (out.rows->opacity != ImageRows::Opacity::None) {
            out.opacities.insert(out.opacities.end(), out.rows->OpacityRow(), out.rows->OpacityRow() + width);
        }
    }
    CHECK(out.samples.size() ==
          width * static_cast<size_t>(out.rows->height) * static_cast<size_t>(out.rows->components));
    return out;
}

// Whether channel `c` of the 19 x 15 picture is what `expected` says of each pixel.
template <class Expected>
bool Is(const Picture& picture, size_t c, Expected expected) {
    if (!picture.rows || picture.rows->width != 19 || picture.rows->height != 15) return false;
    const size_t channels = static_cast<size_t>(picture.rows->components);
    for (int i = 0; i < 19 * 15; i++) {
        if (picture.samples[static_cast<size_t>(i) * channels + c] != expected(i % 19, i / 19)) return false;
    }
    return true;
}

// A palette of 256 entries with three 8-bit columns.
std::string Palette() {
    std::string body = Two(256) + std::string("\x03\x07\x07\x07", 4);
    for (int i = 0; i < 256; i++) {
        body += static_cast<char>(i);
        body += static_cast<char>(255 - i);
        body += static_cast<char>((i * 7) & 255);
    }
    return Box("pclr", body);
}

std::string Mapping(int type1, int column1, int type2, int column2) {
    return Box("cmap", std::string("\x00\x00\x01\x00", 4) + std::string("\x00\x00", 2) + static_cast<char>(type1) +
                           static_cast<char>(column1) + std::string("\x00\x00", 2) + static_cast<char>(type2) +
                           static_cast<char>(column2));
}

} // namespace

RGUI_TEST("jpx.vectors") {
    for (const Vector& v : kVectors) {
        const std::string data = Load(std::string(v.name) + ".j2k");
        PageWork work;
        CodestreamInfo info;
        CHECK(ReadMainHeader(Bytes(data), data.size(), info, work) == Result::Ok);
        for (int reduce = 0; reduce < 3; reduce++) {
            if (v.hash[reduce] == 0) continue;
            Components components(info, reduce);
            bool damaged = false;
            const Result result = DecodeCodestream(Bytes(data), data.size(), reduce, work, components, damaged);
            if (result != Result::Ok || damaged || components.Hash() != v.hash[reduce]) {
                std::printf("  %s at 1/%d\n", v.name, 1 << reduce);
            }
            CHECK(result == Result::Ok && !damaged);
            CHECK_EQ(components.Hash(), v.hash[reduce]);
            bool same = true;
            for (size_t c = 0; reduce == 0 && v.lossless && c < components.all.size(); c++) {
                const Component& comp = components.all[c];
                for (size_t i = 0; i < comp.samples.size(); i++) {
                    same = same && comp.samples[i] == Sample(static_cast<int>(i % comp.width),
                                                             static_cast<int>(i / comp.width), static_cast<int>(c),
                                                             info.components[c].precision, info.components[c].isSigned);
                }
            }
            CHECK(same);
        }
    }
}

// Codestreams of every option, made by the tests' own encoder without loss: the samples come back, and at half the size
// and less the lowest bands, whatever the order, the tiles and the headers' place.
RGUI_TEST("jpx.encoded") {
    for (uint32_t seed = 0; seed < 250; seed++) {
        jbig2test::g_seed = seed * 7919 + 1;
        const jpxtest::Options o = jpxtest::RandomOptions();
        const uint32_t noise = jpxtest::Any(3) == 0 ? 0 : jpxtest::Any(65536);
        const jpxtest::Coded coded = jpxtest::Encode(o, [&](int x, int y, int c) {
            const jpxtest::CodedComponent& s = o.components[static_cast<size_t>(c)];
            return ((Sample(x, y, c, 16, false) + static_cast<int32_t>(jpxtest::Any(noise + 1))) &
                    ((1 << s.precision) - 1)) -
                   (s.isSigned ? 1 << (s.precision - 1) : 0);
        });
        PageWork work;
        CodestreamInfo info;
        const Result read = ReadMainHeader(Bytes(coded.data), coded.data.size(), info, work);
        CHECK(read == Result::Ok);
        if (read != Result::Ok) continue;
        CHECK_EQ(static_cast<size_t>(info.levels) + 1, coded.pictures.size());
        for (size_t reduce = 0; reduce < coded.pictures.size(); reduce++) {
            Components components(info, static_cast<int>(reduce));
            bool damaged = false;
            bool same = DecodeCodestream(Bytes(coded.data), coded.data.size(), static_cast<int>(reduce), work,
                                         components, damaged) == Result::Ok;
            for (size_t c = 0; same && c < o.components.size(); c++) {
                same = components.all[c].samples == coded.pictures[reduce][c].v;
            }
            if (!same || damaged) std::printf("  seed %u at 1/%d%s\n", seed, 1 << reduce, damaged ? ", damaged" : "");
            CHECK(same && !damaged);
        }
    }
}

// The transforms of eight lines against lifting one line at a time, for every small size and parity.
RGUI_TEST("jpx.transforms") {
    uint32_t state = 7;
    const auto random = [&] { return static_cast<int32_t>((state = state * 1103515245 + 12345) >> 8) % 2000 - 1000; };
    PageWork work;
    SampleBuffer<int32_t> ints;

    for (const uint32_t width : {1u, 2u, 3u, 7u, 8u, 9u, 33u}) {
        for (const uint32_t height : {1u, 2u, 5u, 8u, 17u, 40u}) {
            for (int parity = 0; parity < 4; parity++) {
                const bool xOdd = (parity & 1) != 0, yOdd = (parity & 2) != 0;
                const Step step{width, height, (width + (xOdd ? 0 : 1)) / 2, (height + (yOdd ? 0 : 1)) / 2, xOdd, yOdd};
                std::vector<int32_t> data(static_cast<size_t>(width) * height);
                for (int32_t& v : data) v = random();
                std::vector<float> real(data.begin(), data.end());
                std::vector<int32_t> expect = data;
                std::vector<float> expectReal = real;
                // T.800 annex F.3 on one line of n samples, `stride` apart, low ones first, extended by reflection;
                // OpenJPEG's scales.
                const auto one = [](auto* from, size_t stride, uint32_t n, uint32_t low, bool odd) {
                    using T = std::remove_reference_t<decltype(*from)>;
                    std::vector<T> x(n);
                    for (uint32_t i = 0; i < n; i++) {
                        x[i < low ? 2 * i + (odd ? 1 : 0) : 2 * (i - low) + (odd ? 0 : 1)] = from[i * stride];
                    }
                    const int last = static_cast<int>(n) - 1;
                    const auto sum = [&](int i, int bias) {
                        const int l = i > 0 ? i - 1 : 1, r = i < last ? i + 1 : last - 1;
                        return x[static_cast<size_t>(l)] + x[static_cast<size_t>(r)] + static_cast<T>(bias);
                    };
                    const int lows = odd ? 1 : 0, highs = 1 - lows;
                    if (n == 1) {
                        if constexpr (std::is_same_v<T, int32_t>) x[0] = odd ? x[0] / 2 : x[0];
                    } else if constexpr (std::is_same_v<T, int32_t>) {
                        for (int i = lows; i <= last; i += 2) x[static_cast<size_t>(i)] -= sum(i, 2) >> 2;
                        for (int i = highs; i <= last; i += 2) x[static_cast<size_t>(i)] += sum(i, 0) >> 1;
                    } else {
                        for (int i = 0; i <= last; i++) {
                            x[static_cast<size_t>(i)] *= i % 2 == lows ? 1.230174105f : 1.625732422f;
                        }
                        const float factors[4] = {-0.443506852f, -0.882911075f, 0.052980118f, 1.586134342f};
                        for (int s = 0; s < 4; s++) {
                            for (int i = s % 2 == 0 ? lows : highs; i <= last; i += 2) {
                                x[static_cast<size_t>(i)] += sum(i, 0) * factors[s];
                            }
                        }
                    }
                    for (uint32_t i = 0; i < n; i++) from[i * stride] = x[i];
                };
                for (uint32_t y = 0; y < height; y++) {
                    one(expect.data() + y * width, 1, width, step.lowWidth, xOdd);
                    one(expectReal.data() + y * width, 1, width, step.lowWidth, xOdd);
                }
                for (uint32_t x = 0; x < width; x++) {
                    one(expect.data() + x, width, height, step.lowHeight, yOdd);
                    one(expectReal.data() + x, width, height, step.lowHeight, yOdd);
                }
                CHECK(Inverse53(data.data(), width, step, ints, work) && data == expect);
                CHECK(Inverse97(real.data(), width, step, ints, work) &&
                      std::memcmp(real.data(), expectReal.data(), 4 * real.size()) == 0);
            }
        }
    }
    // The rows of samples: many at once as one at a time, past every limit.
    constexpr size_t kCount = 4099;
    std::vector<int32_t> in(kCount), a(kCount), b(kCount);
    std::vector<float> real(kCount), c(kCount), d(kCount);
    std::vector<uint8_t> bytes(kCount), singles(kCount);
    for (size_t i = 0; i < kCount; i++) {
        in[i] = i % 5 == 0 ? static_cast<int32_t>(state = state * 1103515245 + 12345) : random() / 4;
        real[i] = i % 7 == 0 ? static_cast<float>(random()) * 1e8f : static_cast<float>(random()) / 6.0f;
    }
    std::memset(&real[33], 0xFF, 4);  // no number
    const auto both = [&](auto&& call) {
        call(size_t(0), kCount, a.data(), c.data(), bytes.data());
        for (size_t i = 0; i < kCount; i++) call(i, size_t(1), b.data() + i, d.data() + i, singles.data() + i);
        CHECK(a == b && std::memcmp(c.data(), d.data(), 4 * kCount) == 0 && bytes == singles);
    };
    both([&](size_t i, size_t n, int32_t* out, float*, uint8_t*) { ShiftClamp(&in[i], out, n, 2048, 0, 4095); });
    both([&](size_t i, size_t n, int32_t* out, float*, uint8_t*) { ShiftClampFloat(&real[i], out, n, 0, -128, 127); });
    both([&](size_t i, size_t n, int32_t*, float*, uint8_t* out) { ShiftClampBytes(&in[i], out, n); });
    both([&](size_t i, size_t n, int32_t*, float*, uint8_t* out) { ShiftClampFloatBytes(&real[i], out, n); });
    both([&](size_t i, size_t n, int32_t* out, float*, uint8_t*) { Dequantize53(&in[i], out, n); });
    both([&](size_t i, size_t n, int32_t*, float* out, uint8_t*) { Dequantize97(&in[i], out, n, 0.37f); });
    std::vector<int32_t> planes[2][3];
    std::vector<float> realPlanes[2][3];
    for (int k = 0; k < 2; k++) {
        for (int p = 0; p < 3; p++) {
            for (size_t i = 0; i < kCount; i++) {
                planes[k][p].push_back(in[(i * 7 + static_cast<size_t>(p)) % kCount] >> 12);
            }
            realPlanes[k][p].assign(planes[k][p].begin(), planes[k][p].end());
        }
    }
    InverseRct(planes[0][0].data(), planes[0][1].data(), planes[0][2].data(), kCount);
    InverseIct(realPlanes[0][0].data(), realPlanes[0][1].data(), realPlanes[0][2].data(), kCount);
    for (size_t i = 0; i < kCount; i++) {
        InverseRct(&planes[1][0][i], &planes[1][1][i], &planes[1][2][i], 1);
        InverseIct(&realPlanes[1][0][i], &realPlanes[1][1][i], &realPlanes[1][2][i], 1);
    }
    for (int p = 0; p < 3; p++) CHECK(planes[0][p] == planes[1][p] && realPlanes[0][p] == realPlanes[1][p]);
}

RGUI_TEST("jpx.samples") {
    const auto sample = [](int c, int bits, bool isSigned = false) {
        return [=](int x, int y) { return Sample(x, y, c, bits, isSigned); };
    };
    const Picture rgb = Open(Load("rev_rgb.j2k"));
    CHECK(rgb.rows && rgb.rows->components == 3 && !rgb.rows->damaged);
    for (int c = 0; c < 3; c++) CHECK(Is(rgb, static_cast<size_t>(c), sample(c, 8)));
    CHECK(Open(Load("jp2_rgb.jp2")).samples == rgb.samples);
    // As pixels at once.
    JpxUse pixels;
    pixels.rgb = true;
    PageWork work;
    int applied = 0;
    const std::string file = Load("rev_rgb.j2k");
    const auto rows = rgui::pdf::OpenJpx(Bytes(file), file.size(), pixels, work, applied, nullptr);
    std::vector<uint32_t> row(19);
    CHECK(rows && rows->pixels && rows->NextPixels(row.data()));
    CHECK_EQ(row[3], rgui::gfx::PackArgb(255, rgb.samples[9], rgb.samples[10], rgb.samples[11]));
    // Other depths scaled to eight bits, signed ones from their lowest value on; indices as they are.
    CHECK(Is(Open(Load("gray16.j2k")), 0, [&](int x, int y) { return Sample(x, y, 0, 16, false) >> 8; }));
    CHECK(Is(Open(Load("gray4.j2k")), 0, [&](int x, int y) { return Sample(x, y, 0, 4, false) * 17; }));
    CHECK(Is(Open(Load("signed.j2k")), 0, [&](int x, int y) { return Sample(x, y, 0, 8, true) + 128; }));
    JpxUse indices;
    indices.indexed = true;
    indices.components = 1;
    CHECK(Is(Open(Load("gray4.j2k"), indices), 0, sample(0, 4)));
    // Smaller, as far as there are resolutions.
    JpxUse smaller;
    smaller.level = 1;
    const Picture half = Open(Load("rev_rgb.j2k"), smaller);
    CHECK(half.rows && half.rows->width == 10 && half.rows->height == 8 && half.applied == 1);
    smaller.level = 6;
    const Picture quarter = Open(Load("rev_rgb.j2k"), smaller);
    CHECK(quarter.rows && quarter.rows->width == 5 && quarter.rows->height == 4 && quarter.applied == 2);
    // Chroma of half the size without a word on colour is sYCC, as with the word.
    const std::string subsampled = Load("subsampled.j2k");
    const Picture ycc = Open(subsampled);
    CHECK(ycc.rows && ycc.rows->width == 20 && ycc.rows->height == 16 && ycc.rows->components == 3);
    CHECK(Open(Jp2(subsampled, 20, 16, 3, Enumerated(18))).samples == ycc.samples);
    CodestreamInfo info;
    CHECK(ReadMainHeader(Bytes(subsampled), subsampled.size(), info, work) == Result::Ok);
    Components planes(info, 0);
    bool damaged = false;
    CHECK(DecodeCodestream(Bytes(subsampled), subsampled.size(), 0, work, planes, damaged) == Result::Ok);
    double most = 0;
    for (size_t i = 0; i < 20 * 16 && ycc.samples.size() == 960; i++) {
        const size_t chroma = i / 20 / 2 * 10 + i % 20 / 2;
        const double y = planes.all[0].samples[i], cb = planes.all[1].samples[chroma] - 128,
                     cr = planes.all[2].samples[chroma] - 128;
        const double expected[3] = {y + 1.402 * cr, y - 0.344 * cb - 0.714 * cr, y + 1.772 * cb};
        for (size_t c = 0; c < 3; c++) {
            most = std::max(most, std::abs(std::clamp(expected[c], 0.0, 255.0) - ycc.samples[3 * i + c]));
        }
    }
    CHECK(most < 1.5);
}

// Components of other sizes than the image's, away from the origin and at every level: each pixel has the sample over
// it.
RGUI_TEST("jpx.places") {
    int compared = 0;
    for (uint32_t seed = 0; seed < 150; seed++) {
        jbig2test::g_seed = seed * 104729 + 3;
        jpxtest::Options o = jpxtest::RandomOptions();
        if (o.components.size() == 3 || o.colours) continue;  // three may be colours to convert
        for (jpxtest::CodedComponent& c : o.components) c.precision = 8, c.isSigned = false;
        for (jpxtest::Coding& c : o.main) c.region = 0;
        for (std::vector<jpxtest::Coding>& tile : o.tiles) {
            for (jpxtest::Coding& c : tile) c.region = 0;
        }
        const jpxtest::Coded coded = jpxtest::Encode(o, [](int x, int y, int c) { return Sample(x, y, c, 8, false); });
        JpxUse use;
        use.components = static_cast<int>(o.components.size());
        use.level = static_cast<int>(jpxtest::Any(4));
        const Picture picture = Open(coded.data, use);
        CHECK(picture.rows && !picture.rows->damaged && picture.applied <= use.level);
        if (!picture.rows) continue;
        const int left = jpxtest::CeilShift(o.x0, picture.applied), top = jpxtest::CeilShift(o.y0, picture.applied);
        bool same = picture.rows->width == jpxtest::CeilShift(o.x1, picture.applied) - left &&
                    picture.rows->height == jpxtest::CeilShift(o.y1, picture.applied) - top;
        for (size_t i = 0; same && i < picture.samples.size(); i++) {
            const size_t c = i % o.components.size(), at = i / o.components.size(),
                         width = static_cast<size_t>(picture.rows->width);
            jpxtest::Samples s = coded.pictures[static_cast<size_t>(picture.applied)][c];
            const int x = (left + static_cast<int>(at % width)) / o.components[c].dx,
                      y = (top + static_cast<int>(at / width)) / o.components[c].dy;
            same = picture.samples[i] == s.At(std::clamp(x, s.x0, s.x1 - 1), std::clamp(y, s.y0, s.y1 - 1));
        }
        if (!same) std::printf("  seed %u at 1/%d\n", seed, 1 << picture.applied);
        CHECK(same);
        compared++;
    }
    CHECK(compared > 50);
}

// A picture of `components` channels of eight bits, in one tile or, 32 pixels wide, two.
std::string Channels(int components, int tileWidth = 64) {
    jpxtest::Options o;
    o.x1 = 32;
    o.y1 = 16;
    o.tileWidth = tileWidth;
    o.tileHeight = 16;
    o.components.resize(static_cast<size_t>(components));
    o.main.resize(static_cast<size_t>(components));
    jbig2test::g_seed = 1;
    return jpxtest::Encode(o, [](int x, int y, int c) { return Sample(x, y, c, 8, false); }).data;
}

RGUI_TEST("jpx.channels") {
    const auto shown = [](const Picture& p) {
        const char* const opacity = !p.rows ? "" : p.rows->opacity == ImageRows::Opacity::None ? "" : "+";
        return p.rows ? std::to_string(p.rows->components) + opacity : p.reason;
    };
    const auto file = [](int components, const std::string& header) {
        return Jp2(Channels(components), 32, 16, components, header);
    };
    const auto profile = [](const char* space) {
        return Box("colr", std::string("\2\0\0", 3) + std::string(16, '\0') + space + std::string(8, '\0'));
    };
    JpxUse clear;
    clear.opacity = 1;
    // Two channels without a name are gray and another; with an opacity that the PDF speaks of, the last one is that.
    CHECK_EQ(shown(Open(Channels(2))), std::string("1"));
    CHECK_EQ(shown(Open(Channels(2), clear)), std::string("1+"));
    CHECK_EQ(shown(Open(Channels(4), clear)), std::string("3+"));
    CHECK_EQ(shown(Open(Channels(3), clear)), std::string("3"));
    CHECK_EQ(shown(Open(Channels(4))), std::string("4"));
    CHECK_EQ(shown(Open(Channels(5))), std::string("filter:JPXDecode"));
    // By number and by profile; a profile nobody knows says nothing.
    for (const auto& [space, channels] :
         {std::pair(12u, "4"), std::pair(13u, "4"), std::pair(16u, "3"), std::pair(17u, "1")}) {
        CHECK_EQ(shown(Open(file(5, Enumerated(space)))), std::string(channels));
    }
    for (const auto& [space, channels] : {std::pair("CMYK", "4"), std::pair("GRAY", "1"), std::pair("RGB ", "3")}) {
        CHECK_EQ(shown(Open(file(5, profile(space)))), std::string(channels));
    }
    CHECK_EQ(shown(Open(file(4, profile("abcd")))), std::string("4"));
    // A box whose length is 64 bits; one shorter than its own header ends the boxes.
    const std::string gray = std::string("\1\0\0", 3) + Four(17);
    CHECK_EQ(shown(Open(file(3, Four(1) + "colr" + Four(0) + Four(23) + gray))), std::string("1"));
    CHECK_EQ(shown(Open(file(3, Four(4) + "colr" + gray))), std::string("3"));
    CHECK_EQ(shown(Open(file(3, Four(1) + "colr" + Four(0) + Four(15) + gray))), std::string("3"));
    // A palette of signed numbers, and samples past its end: the last entry.
    std::string entries = Two(3) + std::string("\2\x87\7", 3);
    for (const int v : {-128, 10, 127}) entries += std::string{static_cast<char>(v), static_cast<char>(50)};
    const Picture picture = Open(file(1, Box("pclr", entries) + Box("cmap", std::string("\0\0\1\0\0\0\1\1", 8))));
    CHECK_EQ(shown(picture), std::string("1"));
    bool same = picture.samples.size() == 512;
    for (int i = 0; same && i < 512; i++) {
        const int v = Sample(i % 32, i / 32, 0, 8, false);
        same = picture.samples[static_cast<size_t>(i)] == (v == 0 ? 0 : v == 1 ? 138 : 255);
    }
    CHECK(same);
    // Where a tile is missing there is white, in inks and in light.
    for (const int channels : {1, 4}) {
        std::string half = Channels(channels, 16);
        const size_t cut = half.rfind("\xFF\x90"), missing = static_cast<size_t>(half[cut + 5]);
        half.resize(cut);
        JpxUse use;
        use.components = channels;
        const Picture left = Open(half, use);
        CHECK(left.rows && left.rows->damaged);
        CHECK(left.samples.size() == 512u * static_cast<size_t>(channels) &&
              left.samples[missing * 16 * static_cast<size_t>(channels)] == (channels == 4 ? 0 : 255));
    }
}

RGUI_TEST("jpx.jp2") {
    const std::string gray = Load("rev_gray.j2k"), rgb = Load("rev_rgb.j2k");
    // A palette with its mapping, the mapping behind the header, and one that maps wrongly, repaired as OpenJPEG does.
    const std::string whole = Jp2(gray, 19, 15, 1, Enumerated(16) + Palette() + Mapping(1, 1, 1, 2));
    for (const std::string& file : {whole, Jp2(gray, 19, 15, 1, Enumerated(16) + Palette(), Mapping(1, 1, 1, 2)),
                                    Jp2(gray, 19, 15, 1, Enumerated(16) + Palette() + Mapping(0, 0, 0, 0))}) {
        const Picture picture = Open(file);
        CHECK(picture.rows && picture.rows->components == 3);
        CHECK(Is(picture, 0, [](int x, int y) { return Sample(x, y, 0, 8, false); }));
        CHECK(Is(picture, 1, [](int x, int y) { return 255 - Sample(x, y, 0, 8, false); }));
        CHECK(Is(picture, 2, [](int x, int y) { return Sample(x, y, 0, 8, false) * 7 & 255; }));
    }
    JpxUse indices;
    indices.indexed = true;
    indices.components = 1;
    CHECK(Is(Open(whole, indices), 0, [](int x, int y) { return Sample(x, y, 0, 8, false); }));
    // Colours by their definitions, in reverse.
    const std::string reverse = Box(
        "cdef", Two(3) + Two(0) + Two(0) + Two(3) + Two(1) + Two(0) + Two(2) + Two(2) + Two(0) + Two(1));
    const Picture turned = Open(Jp2(rgb, 19, 15, 3, Enumerated(16) + reverse));
    for (int c = 0; c < 3; c++) {
        CHECK(Is(turned, static_cast<size_t>(c), [&](int x, int y) { return Sample(x, y, 2 - c, 8, false); }));
    }
    // Gray with an opacity, which counts only when the PDF says so.
    for (int type = 1; type <= 2; type++) {
        const std::string defs = Box("cdef", Two(3) + Two(0) + Two(0) + Two(1) + Two(1) +
                                                 Two(static_cast<uint32_t>(type)) + Two(0) + Two(2) + Two(0) +
                                                 Two(65535));
        const std::string file = Jp2(rgb, 19, 15, 3, Enumerated(17) + defs);
        const Picture plain = Open(file);
        CHECK(plain.rows && plain.rows->components == 1 && plain.rows->opacity == ImageRows::Opacity::None);
        JpxUse use;
        use.opacity = 1;
        const Picture clear = Open(file, use);
        CHECK(clear.rows && clear.rows->components == 1 && clear.samples == plain.samples);
        CHECK(clear.rows &&
              clear.rows->opacity == (type == 2 ? ImageRows::Opacity::Multiplied : ImageRows::Opacity::Straight));
        bool same = clear.opacities.size() == 19 * 15;
        for (int i = 0; same && i < 19 * 15; i++) {
            same = clear.opacities[static_cast<size_t>(i)] == Sample(i % 19, i / 19, 1, 8, false);
        }
        CHECK(same);
    }
}

RGUI_TEST("jpx.images") {
    // In a PDF: without a space of its own, and gray with the second channel as its opacity.
    const std::string rgb = Load("rev_rgb.j2k");
    const auto decode = [](const std::string& data, const std::string& entries, int level, rgui::gfx::Image& image) {
        const auto file = rgui::pdf::PdfFile::Parse(
            rgui::pdftest::PagePdf(
                "", "<< >>", 100, 100,
                {rgui::pdftest::Stream(data, " /Subtype /Image /Width 19 /Height 15 /Filter /JPXDecode " + entries)}),
            nullptr);
        std::string reason;
        PageWork work;
        const bool ok = rgui::pdf::DecodeImage(*file, {&file->Object(5), nullptr, {}, false}, image, &reason, level,
                                               work);
        return ok ? reason : "failed: " + reason;
    };
    rgui::gfx::Image image;
    CHECK_EQ(decode(rgb, "", 0, image), std::string());
    bool same = image.width == 19 && image.height == 15 && image.opaque;
    for (int i = 0; same && i < 19 * 15; i++) {
        const auto s = [&](int c) { return static_cast<uint8_t>(Sample(i % 19, i / 19, c, 8, false)); };
        same = image.pixels[static_cast<size_t>(i)] == rgui::gfx::PackArgb(255, s(0), s(1), s(2));
    }
    CHECK(same);
    for (const int kind : {1, 2}) {
        CHECK_EQ(decode(rgb, "/ColorSpace /DeviceGray /SMaskInData " + std::to_string(kind), 0, image), std::string());
        same = !image.opaque;
        for (int i = 0; same && i < 19 * 15; i++) {
            const uint32_t gray = static_cast<uint32_t>(Sample(i % 19, i / 19, 0, 8, false)),
                           alpha = static_cast<uint32_t>(Sample(i % 19, i / 19, 1, 8, false));
            const uint32_t under = kind == 1 ? rgui::gfx::Mul255(gray, alpha) : std::min(gray, alpha);
            same = image.pixels[static_cast<size_t>(i)] == (alpha << 24 | under * 0x010101u);
        }
        CHECK(same);
    }
    // Drawn smaller than it has resolutions: those, then means.
    CHECK_EQ(decode(rgb, "", 3, image), std::string());
    CHECK(image.width == 3 && image.height == 2);
}

// Segments of a main header in the place of others, or before the first tile-part.
RGUI_TEST("jpx.headers") {
    const auto hash = [](const std::string& data) {
        PageWork work;
        CodestreamInfo info;
        CHECK(ReadMainHeader(Bytes(data), data.size(), info, work) == Result::Ok);
        Components components(info, 0);
        bool damaged = false;
        CHECK(DecodeCodestream(Bytes(data), data.size(), 0, work, components, damaged) == Result::Ok);
        return components.Hash();
    };
    // Steps derived from the first (T.800 E.5: of a band that l decompositions gave, the exponent is l - N_L + that of
    // the first) are the same as those steps written out.
    const std::string layers = Load("irr_gray_layers.j2k");
    const size_t at = layers.find("\xFF\x5C");
    CHECK(at != std::string::npos);
    const size_t length = static_cast<size_t>(static_cast<uint8_t>(layers[at + 2]) << 8 |
                                              static_cast<uint8_t>(layers[at + 3]));
    const int guard = static_cast<uint8_t>(layers[at + 4]) & 0xE0, exponent = 11, mantissa = 0x123,
              bands = static_cast<int>(length - 3) / 2;
    std::string written = Two(static_cast<uint32_t>(length)) + static_cast<char>(guard | 2);
    for (int band = 0; band < bands; band++) {
        const int resolution = (band + 2) / 3;
        written += Two(static_cast<uint32_t>((exponent - std::max(0, resolution - 1)) << 11 | mantissa));
    }
    const std::string derived = Two(5) + static_cast<char>(guard | 1) +
                                Two(static_cast<uint32_t>(exponent << 11 | mantissa));
    const std::string before = layers.substr(0, at + 2), after = layers.substr(at + 2 + length);
    CHECK(bands >= 7);
    CHECK_EQ(hash(before + derived + after), hash(before + written + after));
    // The first layer in another order than the rest, which for one layer is the same.
    const std::string gray = Load("layers_gray.j2k");
    const size_t tile = gray.find("\xFF\x90");
    std::string changes = "\xFF\x5F" + Two(2 + 2 * 7);
    changes += std::string("\0\0\0\1\x21\1\1", 7) + std::string("\0\0\xFF\xFF\x21\1\0", 7);
    CHECK_EQ(hash(gray.substr(0, tile) + changes + gray.substr(tile)), uint64_t(0x6f3037de3c83799b));
}

// Codestreams made by hand, for what headers alone can ask.
std::string Segment(uint32_t marker, const std::string& body) {
    return Two(marker) + Two(static_cast<uint32_t>(body.size() + 2)) + body;
}

// The main header up to the first tile-part: the image's area, square tiles, three bytes a component, blocks of 4 x 4.
std::string MainHeader(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t tile, const std::string& components,
                       int levels, uint32_t layers = 1) {
    return Two(0xFF4F) +
           Segment(0xFF51, Two(0) + Four(x1) + Four(y1) + Four(x0) + Four(y0) + Four(tile) + Four(tile) + Four(0) +
                               Four(0) + Two(static_cast<uint32_t>(components.size() / 3)) + components) +
           Segment(0xFF52, Two(0) + Two(layers) + std::string{0, static_cast<char>(levels), 0, 0, 0, 1}) +
           Segment(0xFF5C, std::string(1, 0x40) + std::string(static_cast<size_t>(3 * levels + 1), 0x40));
}

std::string TilePart(uint32_t tile, const std::string& data, const std::string& header = std::string()) {
    return Segment(0xFF90, Two(tile) + Four(static_cast<uint32_t>(14 + header.size() + data.size())) + Two(1)) +
           header + Two(0xFF93) + data;
}

std::string Repeated(const std::string& part, int count) {
    std::string out;
    for (int i = 0; i < count; i++) out += part;
    return out;
}

RGUI_TEST("jpx.made") {
    const std::string none(1, 0), plain("\7\1\1", 3);
    const auto open = [](const std::string& data, const JpxUse& use, uint64_t most, uint64_t& cost) {
        PageWork work;
        work.decode = most;
        Picture out;
        out.rows = rgui::pdf::OpenJpx(Bytes(data), data.size(), use, work, out.applied, &out.reason);
        cost = most - work.decode;
        return out;
    };
    uint64_t cost = 0;
    JpxUse use;
    // Progression changes that ask for resolutions no component they name has: every layer of each is paid.
    use.components = 1;
    const std::string deep = Segment(0xFF53, std::string{0, 0, 32, 0, 0, 0, 1}),
                      idle = std::string{1, 1} + Two(65535) + std::string{33, 0, 0};
    CHECK_EQ(open(MainHeader(0, 0, 64, 64, 64, plain + plain, 0, 65535) + deep +
                      Segment(0xFF5C, std::string(1, 0x40) + std::string(97, 0x40)) +
                      Segment(0xFF5F, Repeated(idle, 1000)) + TilePart(0, none), use, 1u << 24, cost).reason,
             std::string("budget"));
    // Changes and tile-parts that hold nothing are paid each time they are looked at.
    const std::string changes = Segment(0xFF5F, Repeated(std::string{1, 1, 0, 1, 1, 1, 0}, 1000));
    std::string tiles = MainHeader(0, 0, 64, 64, 4, plain, 0) + changes;
    for (uint32_t i = 0; i < 256; i++) tiles += TilePart(i, none);
    CHECK(open(tiles, {}, 1u << 30, cost).rows && cost > 256 * 1000 * 8);
    CHECK(open(MainHeader(0, 0, 64, 64, 64, plain, 0) + Repeated(TilePart(0, ""), 4000), {}, 1u << 30, cost).rows &&
          cost > 4000 * 100);
    // More inks than are held at that size, before room is made for any; one tile too large likewise.
    use.components = 32;
    CHECK_EQ(open(MainHeader(0, 0, 8192, 4096, 1024, Repeated(plain, 32), 0) + TilePart(0, none), use, 1u << 30,
                  cost).reason, std::string("size"));
    CHECK(cost < 1u << 20);
    // Beside the end of the reference grid, where a component of every 255th column has two.
    const Picture far = open(MainHeader(0xFFFFFF00u, 0, 0xFFFFFFFFu, 1, 0xFFFFFFFFu, std::string("\7\xFF\1", 3), 0) +
                                 TilePart(0, none), {}, 1u << 30, cost);
    CHECK(far.rows && far.rows->width == 255 && far.rows->height == 1 && cost < 1u << 20);
    // A tile of fewer resolutions than the main header says, and a row between those of the coarser grids: the
    // coarsest picture that there is.
    use.components = 0;
    use.level = 3;
    const std::string own = Segment(0xFF52, Two(0) + Two(1) + std::string{0, 1, 0, 0, 0, 1});
    const Picture shallow = open(MainHeader(0, 0, 64, 64, 32, plain, 5) +
                                     TilePart(0, none, own) +
                                     TilePart(1, none) + TilePart(2, none) + TilePart(3, none), use, 1u << 30, cost);
    CHECK(shallow.rows && shallow.applied == 1 && shallow.rows->width == 32 && !shallow.rows->damaged);
    const Picture thin = open(MainHeader(0, 1, 256, 2, 256, plain, 5) + TilePart(0, none), use, 1u << 30, cost);
    CHECK(thin.rows && thin.applied == 0 && thin.rows->width == 256 && thin.rows->height == 1);
    // 1,024 blocks of a packet, each with zero bit-planes without end: they are counted once.
    std::string bits = "1";
    std::vector<bool> seen[6];
    for (size_t at = 0; at < 1024; at++) {
        for (size_t level = 6; level-- > 0;) {
            const size_t side = size_t(32) >> level, node = (at / 32 >> level) * side + (at % 32 >> level);
            seen[level].resize(side * side);
            if (!seen[level][node]) bits += '1';
            seen[level][node] = true;
        }
        bits += std::string(at == 0 ? 999 : 0, '0') + "00000";
    }
    std::string packet;
    for (size_t at = 0; at < bits.size();) {
        int byte = 0;
        for (int i = !packet.empty() && packet.back() == '\xFF' ? 6 : 7; i >= 0; i--) {
            byte |= (at < bits.size() && bits[at] == '1') << i;
            at++;
        }
        packet += static_cast<char>(byte);
    }
    const Picture zeros = open(MainHeader(0, 0, 128, 128, 128, plain, 0) + TilePart(0, packet), {}, 1u << 30, cost);
    CHECK(zeros.rows && cost < 3u << 20);
    // Packet headers in two segments, the second one first: their indices say the order.
    for (const auto& [name, marker] : {std::pair("ppm.j2k", 0xFF60u), std::pair("ppt.j2k", 0xFF61u)}) {
        const std::string whole = Load(name);
        const size_t from = whole.find(Two(marker));
        const size_t length = static_cast<size_t>(static_cast<uint8_t>(whole[from + 2]) << 8 |
                                                  static_cast<uint8_t>(whole[from + 3]));
        const std::string headers = whole.substr(from + 5, length - 3);
        std::string split = whole.substr(0, from) + Segment(marker, "\1" + headers.substr(20)) +
                            Segment(marker, none + headers.substr(0, 20)) + whole.substr(from + 2 + length);
        const size_t part = split.find("\xFF\x90");
        split.replace(part + 6, 4, Four(0));  // the tile-part is as long as the file
        const Picture picture = Open(split);
        CHECK(picture.rows && !picture.rows->damaged && picture.samples == Open(whole).samples);
    }
    // A file moved by 2^31 on the reference grid, where every partition begins anew, is the same picture; without a
    // decomposition its bands lie there too.
    for (const char* name : {"levels0.j2k", "rev_gray.j2k"}) {
        std::string moved = Load(name);
        for (const size_t at : {8u, 12u, 16u, 20u, 32u, 36u}) moved[at] = static_cast<char>(moved[at] | 0x80);
        CHECK(Open(moved).samples == Open(Load(name)).samples);
    }
    // Across 2^31, and at the end of the grid, no sample is left as memory was: all are gray.
    for (const int levels : {0, 1, 3}) {
        for (const uint32_t from : {0x7FFFFFF0u, 0xFFFFFFC0u}) {
            const Picture gray = Open(MainHeader(from, from, from + 32, from + 32, 0xFFFFFFFFu, plain, levels) +
                                      TilePart(0, none));
            CHECK(gray.samples == std::vector<uint8_t>(32 * 32, 128));
        }
    }
    // What is only claimed is paid too: boxes, columns and definitions without their numbers, segments of a tile-part's
    // header, packed headers.
    use = JpxUse();
    const std::string single = MainHeader(0, 0, 64, 64, 64, plain, 0) + TilePart(0, none);
    uint64_t least = 0;
    CHECK(open(single, use, 1u << 30, least).rows);
    const std::string boxes = Repeated(Box("free", ""), 1000);
    CHECK(open(Jp2(single, 64, 64, 1, boxes), use, 1u << 30, cost).rows && cost > least + 1000 * 100);
    CHECK(open(Jp2(single, 64, 64, 1, "", boxes), use, 1u << 30, cost).rows && cost > least + 1000 * 100);
    const std::string columns = Box("pclr", Two(1024) + std::string(256, '\xFF'));
    CHECK(open(Jp2(single, 64, 64, 1, Repeated(columns, 100)), use, 1u << 30, cost).rows &&
          cost > least + 100 * 255 * 8);
    CHECK(open(Jp2(single, 64, 64, 1, Repeated(Box("cdef", Two(65535)), 4)), use, 1u << 30, cost).rows &&
          cost > least + 4 * 65535 * 8);
    CHECK(open(MainHeader(0, 0, 64, 64, 64, plain, 0) + TilePart(0, none, Repeated(Segment(0xFF64, ""), 1000)), use,
               1u << 30, cost).rows && cost > least + 3 * 1000 * 64);
    CHECK(open(MainHeader(0, 0, 64, 64, 64, plain, 0) + Segment(0xFF60, none + Four(60000) + std::string(60000, 0)) +
                   TilePart(0, none), use, 1u << 30, cost).rows && cost > least + 4 * 60000);
    // More progression changes than any file has.
    CHECK_EQ(open(MainHeader(0, 0, 64, 64, 64, plain, 0) + Repeated(changes, 70) +
                      TilePart(0, none), use, 1u << 30, cost).reason, std::string("damaged"));
    // The tiles of a file in another order, the first parts of all before the second ones.
    const std::string file = Load("tiles.j2k");
    std::string turned[2];
    size_t at = file.find("\xFF\x90");
    const std::string main = file.substr(0, at);
    while (at + 12 < file.size()) {
        size_t length = 0;
        for (size_t i = 6; i < 10; i++) length = length << 8 | static_cast<uint8_t>(file[at + i]);
        std::string& parts = turned[file[at + 10] & 1];
        parts = file.substr(at, length) + parts;
        at += length;
    }
    CHECK(Open(main + turned[0] + turned[1]).samples == Open(file).samples);
}

// What a header may ask, and what is too much, is told apart before anything is made for it.
RGUI_TEST("jpx.limits") {
    const std::string none(1, 0), plain("\7\1\1", 3);
    const auto why = [](const std::string& data, uint64_t* cost = nullptr) {
        PageWork work;
        work.decode = uint64_t(1) << 30;
        int applied = 0;
        std::string reason;
        const auto rows = rgui::pdf::OpenJpx(Bytes(data), data.size(), {}, work, applied, &reason);
        if (cost) *cost = (uint64_t(1) << 30) - work.decode;
        return rows ? std::string(rows->damaged ? "damaged rows" : "rows") : reason;
    };
    // One component of blocks of 2^(w + 2) x 2^(h + 2) in `style`, of precincts of `sizes`.
    const auto coded = [&](uint32_t side, uint32_t tile, int w, int h, int style, const std::string& sizes = "",
                           const std::string& data = std::string(1, 0)) {
        const std::string whole = MainHeader(0, 0, side, side, tile, plain, sizes.empty() ? 0 : int(sizes.size()) - 1);
        const size_t at = whole.find("\xFF\x52");
        const std::string own = Segment(0xFF52, std::string{static_cast<char>(sizes.empty() ? 0 : 1), 0, 0, 1, 0,
                                                            whole[at + 9], static_cast<char>(w), static_cast<char>(h),
                                                            static_cast<char>(style), 1} + sizes);
        return whole.substr(0, at) + own + whole.substr(at + 14) + TilePart(0, data);
    };
    CHECK_EQ(why(coded(64, 64, 4, 4, 0)), std::string("rows"));
    CHECK_EQ(why(coded(64, 64, 4, 4, 0x80)), std::string("filter:JPXDecode"));
    CHECK_EQ(why(coded(64, 64, 4, 4, 0x40)), std::string("filter:JPXDecode"));
    CHECK_EQ(why(coded(64, 64, 5, 4, 0)), std::string("damaged"));
    CHECK_EQ(why(coded(64, 64, 9, 0, 0)), std::string("damaged"));
    CHECK_EQ(why(coded(64, 64, 4, 4, 0, "\x10\x11")), std::string("rows"));
    CHECK_EQ(why(coded(64, 64, 4, 4, 0, "\x11\x10")), std::string("damaged"));
    // More tiles than their number says, more blocks and more precincts than a tile has.
    uint64_t cost = 0;
    CHECK_EQ(why(coded(256, 1, 4, 4, 0), &cost), std::string("damaged"));
    CHECK(cost < 10000);
    // Too wide at its size, which another level may mend while there is one.
    const std::string wide = MainHeader(0, 0, 70000, 1, 70000, plain, 0) + TilePart(0, none);
    CHECK_EQ(Open(wide).reason, std::string("size"));
    JpxUse coarser;
    coarser.level = 1;
    CHECK_EQ(Open(wide, coarser).reason, std::string("too-large"));
    CHECK_EQ(why(coded(4096, 4096, 0, 0, 0)), std::string("too-large"));
    CHECK_EQ(why(coded(1024, 1024, 4, 4, 0, std::string(1, 0)), &cost), std::string("too-large"));
    CHECK(cost < 10000);
    // Codeword segments below the last bit-plane, whose passes do nothing, are paid.
    const auto idle = [&](uint32_t segments) {
        jpxtest::Bits bits;
        bits.Put(3, 2);
        bits.Put(1, 10);  // all nine bit-planes left out
        if (segments == 1) bits.Put(0, 1);
        else bits.Put(511 << 7 | (segments - 37), 16);
        bits.Put(0, 1);
        for (uint32_t i = 0; i < segments; i++) bits.Put(0, 3);
        const std::string data = bits.Finish(true);
        std::string tiles = coded(128, 16, 4, 4, 4, "", data);
        for (uint32_t i = 1; i < 64; i++) tiles += TilePart(i, data);
        uint64_t paid = 0;
        CHECK_EQ(why(tiles, &paid), std::string("rows"));
        return paid;
    };
    CHECK(idle(100) >= idle(1) + 64 * 99 * 64 - (1u << 16));  // but for a last step
    // A length of 34 bits, and more codeword segments than a block may have passes for.
    jpxtest::Bits lengths;
    lengths.Put(15, 4);  // a packet, a block in it, no bit-plane left out, one pass
    lengths.Put(0, 1);
    for (int i = 0; i < 31; i++) lengths.Put(1, 1);
    lengths.Put(0, 1);
    lengths.Put(0, 32);
    lengths.Put(1, 2);
    CHECK_EQ(why(coded(16, 16, 4, 4, 0, "", lengths.Finish(true) + std::string(8, 'x'))), std::string("damaged rows"));
    jpxtest::Bits passes;
    passes.Put(7, 3);
    passes.Put(0xFFFF, 16);
    passes.Put(0, 1);
    for (int i = 0; i < 164; i++) passes.Put(0, 3);
    CHECK_EQ(why(coded(16, 16, 4, 4, 4, "", passes.Finish(true) + std::string(8, 'x'))), std::string("damaged rows"));
    // A tile-part up to the end of the file has the marker of the end in it, which is no packet, and one with a length
    // may end with the file.
    jpxtest::Options o;
    o.x1 = o.y1 = o.tileWidth = o.tileHeight = 16;
    o.components.resize(1);
    o.main.resize(1);
    for (const bool open : {true, false}) {
        o.openEnd = open;
        jbig2test::g_seed = 5;
        std::string data = jpxtest::Encode(o, [](int x, int y, int c) { return Sample(x, y, c, 8, false); }).data;
        const std::string samples = [&] {
            const Picture p = Open(data);
            return std::string(p.samples.begin(), p.samples.end());
        }();
        CHECK_EQ(samples.size(), size_t(256));
        data[data.find("\xFF\x52") + 7] = 2;  // one layer more than there is
        if (!open) data.resize(data.size() - 2);
        const Picture picture = Open(data);
        CHECK(picture.rows && !picture.rows->damaged &&
              std::string(picture.samples.begin(), picture.samples.end()) == samples);
    }
    // The component transform where one of the three is of the other kind: none.
    std::string mixed = MainHeader(0, 0, 16, 16, 16, plain + plain + plain, 0) +
                        Segment(0xFF53, std::string{2, 0, 0, 0, 0, 0, 0}) + TilePart(0, none);
    mixed[mixed.find("\xFF\x52") + 8] = 1;
    CHECK_EQ(why(mixed), std::string("rows"));
}

// Blocks whose samples have thirty bits with a region's, and whose data has a carry behind a byte of ones: the bytes
// from 0x80 on that are no marker yet.
RGUI_TEST("jpx.blocks") {
    const auto decoded = [](const std::vector<int32_t>& v, int planes, int region, const std::string& data) {
        std::string bytes = data + "xx";
        const uint32_t length = static_cast<uint32_t>(data.size()), passes = static_cast<uint32_t>(3 * planes - 2);
        CodeBlockJob job;
        job.data = reinterpret_cast<uint8_t*>(&bytes[0]);
        job.segmentLengths = &length;
        job.segmentPasses = &passes;
        job.segments = 1;
        job.width = job.height = 16;
        job.bitplanes = planes - region;
        job.roiShift = region;
        std::vector<int32_t> out(256);
        PageWork work;
        T1Decoder decoder;
        if (decoder.Decode(job, out.data(), work) != Result::Ok) return false;
        for (size_t i = 0; i < 256; i++) out[i] /= 2;
        return out == v;
    };
    const auto noise = [](uint32_t seed) {
        jbig2test::g_seed = seed;
        std::vector<int32_t> v(256);
        for (int32_t& x : v) x = static_cast<int32_t>(jpxtest::Any(256)) - 128;
        return v;
    };
    for (const uint32_t seed : {37u, 97u, 114u}) {
        const std::vector<int32_t> v = noise(seed);
        const std::string data = jpxtest::BlockCoder(16, 16, 0, 0, v).Code(8)[0].data;
        size_t carries = 0;
        for (size_t i = 1; i < data.size(); i++) carries += data[i - 1] == '\xFF' && (data[i] & 0x80);
        CHECK(carries > 0 && decoded(v, 8, 0, data));
    }
    std::vector<int32_t> v = noise(1), shifted(256);
    for (size_t i = 0; i < 256; i++) {
        v[i] *= 1 << 7;
        if (i % 3 == 0) v[i] = (i % 2 ? 1 : -1) * (1 << 14);
        shifted[i] = i % 3 ? v[i] : v[i] * (1 << 15);
    }
    CHECK(decoded(v, 30, 15, jpxtest::BlockCoder(16, 16, 0, 0, shifted).Code(30)[0].data));
    CHECK(!decoded(v, 31, 15, std::string(8, 'x')));
}

// What decoding costs is paid: the passes, a picture that no data covers, and none too large is begun.
RGUI_TEST("jpx.costs") {
    const auto cost = [](const std::string& data) {
        PageWork work;
        int applied = 0;
        std::string reason;
        const auto rows = rgui::pdf::OpenJpx(Bytes(data), data.size(), {}, work, applied, &reason);
        CHECK(rows != nullptr);
        return PageWork::kUnlimited - work.decode;
    };
    // At least 15 passes over 19 x 15 coefficients, beside what a file without them costs.
    const std::string gray = Load("rev_gray.j2k");
    CHECK(cost(gray) > cost(gray.substr(0, 160)) + 15 * 2 * 19 * 15);
    const auto sized = [](std::string data, uint32_t width, uint32_t height) {
        for (const size_t at : {size_t(8), size_t(24)}) data.replace(at, 8, Four(width) + Four(height));
        data.replace(data.find("\xFF\x52") + 10, 2, "\4\4");  // blocks of 64 x 64
        return data;
    };
    // Cleared, transformed, taken as bytes: each pixel pays for all of it, 4.2 units.
    const std::string empty = gray.substr(0, 160);
    const uint64_t small = cost(sized(empty, 1000, 1000)), large = cost(sized(empty, 4000, 4000));
    CHECK(large > 15 * small && large > uint64_t(4000) * 4000 * 4);
    PageWork work;
    int applied = 0;
    std::string reason;
    const std::string wide = sized(Load("rev_rgb.j2k"), 5000, 5000);
    CHECK(!rgui::pdf::OpenJpx(Bytes(wide), wide.size(), {}, work, applied, &reason) && reason == "size");
}

RGUI_TEST("jpx.damage") {
    CHECK_EQ(Open("").reason, std::string("damaged"));
    CHECK_EQ(Open("not jpeg 2000").reason, std::string("damaged"));
    CHECK_EQ(Open(std::string("\x00\x00\x00\x0cjP  \r\n\x87\n", 12) + Box("jp2h", Enumerated(16))).reason,
             std::string("damaged"));
    // A codestream cut anywhere: rows of the picture's size, or a reason.
    const std::string layers = Load("lrcp.j2k");
    CHECK(Open(layers.substr(0, layers.size() * 3 / 5)).rows != nullptr);
    for (const char* name : {"rev_rgb", "tiles", "sop_eph", "all_styles_irr", "ppm", "coc_qcc"}) {
        const std::string full = Load(std::string(name) + ".j2k");
        for (size_t n = 0; n < full.size(); n++) {
            const Picture picture = Open(full.substr(0, n));
            CHECK(picture.rows || !picture.reason.empty());
        }
    }
    // Tiles that are missing are white.
    const std::string tiles = Load("tiles.j2k");
    const Picture part = Open(tiles.substr(0, tiles.size() / 2));
    CHECK(part.rows && part.rows->damaged && part.samples.back() == 0xFF);
    // HTJ2K, samples of 17 bits, a capabilities marker of Part 2.
    const std::string gray = Load("rev_gray.j2k");
    std::string other = gray;
    other[6] = static_cast<char>(other[6] | 0x40);
    CHECK_EQ(Open(other).reason, std::string("filter:JPXDecode"));
    other = gray;
    other[42] = 16;
    CHECK_EQ(Open(other).reason, std::string("filter:JPXDecode"));
    other = gray;
    other.insert(45, std::string("\xff\x50\x00\x06\x00\x00\x00\x00", 8));
    CHECK_EQ(Open(other).reason, std::string("filter:JPXDecode"));
    // A shift of a region of interest past 31 bits leaves nothing of its tile.
    other = Load("roi.j2k");
    const size_t region = other.find(std::string("\xFF\x5E\0\5", 4));
    CHECK(region != std::string::npos);
    other[region + 6] = 40;
    const Picture shifted = Open(other);
    CHECK_EQ(shifted.reason, std::string("damaged"));
    // Packets that end early are told, and every layer before them is drawn: the picture is nearer to the whole one.
    const std::string lossy = Load("layers_gray.j2k");
    const Picture whole = Open(lossy);
    double before = 1e9;
    for (const size_t tenths : {4, 6, 8}) {
        const Picture picture = Open(lossy.substr(0, lossy.size() * tenths / 10));
        CHECK(picture.rows && picture.rows->damaged);
        double sum = 0;
        for (size_t i = 0; i < picture.samples.size(); i++) sum += std::abs(picture.samples[i] - whole.samples[i]);
        CHECK(sum < before);
        before = sum;
    }
    // Bits turned around anywhere in them, too.
    size_t broken = 0;
    for (size_t at = 160; at < gray.size() - 2; at++) {
        other = gray;
        other[at] = static_cast<char>(other[at] ^ 0xFF);
        const Picture picture = Open(other);
        broken += picture.rows && picture.rows->damaged &&
                  std::count(picture.samples.begin(), picture.samples.end(), 0xFF) < 19 * 15;
    }
    CHECK(broken > 0);
    uint32_t seed = 1;
    for (const Vector& v : kVectors) {
        std::string damaged = Load(std::string(v.name) + ".j2k");
        for (int round = 0; round < 40; round++) {
            seed = seed * 1103515245u + 12345u;
            damaged[(seed >> 8) % damaged.size()] = static_cast<char>(seed >> 24);
            const Picture picture = Open(damaged);
            CHECK(picture.rows || !picture.reason.empty());
        }
    }
}
