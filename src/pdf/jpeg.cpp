// SPDX-License-Identifier: Apache-2.0
// The JPEG decoder (see jpeg.h). Written from ITU-T T.81 (the marker syntax of annex B, the
// Huffman decoding of annex F and the progressive procedures of annex G), with libjpeg's
// conventions where T.81 leaves a choice: the Adobe APP14 colour transform, refusing a Huffman
// table that uses an all-ones code, quantization tables latched at a component's first scan.
#include "pdf/jpeg.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

#include "gfx/kernels.h"
#include "gfx/reduce.h"
#include "pdf/room.h"

namespace rgui::pdf {
namespace {

// The natural (row-major) index of the k-th coefficient in zigzag order.
constexpr uint8_t kNaturalOrder[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

constexpr int kMaxDimension = 65535;
constexpr uint64_t kMaxPixels = uint64_t(1) << 28;
// More scans than any encoder writes (a fully successive-approximated progressive image has a
// few dozen).
constexpr int kMaxScans = 1000;
// The scans of a frame together visit at most this many times each of its coefficients (a
// sequential frame visits each once, libjpeg's progressive script about 4 times): progressive
// scans cost their band in every block whatever their data size, which bounds the work of a
// hostile file.
constexpr int kMaxPasses = 32;
constexpr int kLookupBits = 9;
constexpr int kJoinedBits = 10;
// What decoding costs in units of PageWork::Decode: a block of a sequential scan with its transform, a
// block of a progressive scan beside a unit for each coefficient it visits, the transform alone.
constexpr uint64_t kBlockUnits = 300;
constexpr uint64_t kScanBlockUnits = 16;
constexpr uint64_t kTransformUnits = 150;
// Paid at a time: MCUs, and blocks of a transform.
constexpr int kPaidMcus = 64;
constexpr int kPaidBlocks = 512;
constexpr size_t kPaidFill = size_t(1) << 18;
// A segment beside its bytes, and a Huffman table: one of a single code is made whole.
constexpr uint64_t kSegmentUnits = 1024;
constexpr uint64_t kTableUnits = 8192;
// Bytes passed over on the way to a marker between two looks at the work.
constexpr size_t kPassedBytes = size_t(1) << 18;

int16_t Saturate16(int32_t v) {
    return static_cast<int16_t>(v < -32768 ? -32768 : (v > 32767 ? 32767 : v));
}

// T.81 F.2.2.1 EXTEND: the s-bit magnitude v as a signed value.
int Extend(int v, int s) {
    return v < (1 << (s - 1)) ? v - (1 << s) + 1 : v;
}

// The mean of a block from its first coefficient, dequantized: every sample of one that has no other, as the inverse
// transform gives it.
uint8_t MeanOf(int dc) { return static_cast<uint8_t>(std::clamp(((dc + 4) >> 3) + 128, 0, 255)); }
// The same as reduceBlock rounds it.
uint8_t ReducedMeanOf(int dc) {
    const int down = std::clamp((dc * 11585 + (1 << 10)) >> 11, -32768, 32767);
    return static_cast<uint8_t>(std::clamp(((down * 11585 + (1 << 18)) >> 19) + 128, 0, 255));
}

struct HuffmanTable {
    bool defined = false;
    int total = 0;
    // (length << 8) | symbol for every 9-bit prefix that starts with a code of length <= 9;
    // 0 where the code is longer.
    uint16_t lookup[1 << kLookupBits] = {};
    int32_t maxCode[17] = {};      // the largest code of each length, -1 when there is none
    int32_t valueOffset[17] = {};  // values[code + valueOffset[length]]
    uint8_t values[256] = {};
    // An AC code with the value after it, where both lie in the first kJoinedBits bits: value << 16 | run << 8 | bits;
    // else 0.
    int32_t joined[1 << kJoinedBits] = {};
};

// Builds the canonical code of T.81 C.2 from the 16 counts. False for a table whose codes do
// not fit their lengths or use an all-ones code (libjpeg refuses those too).
bool BuildHuffman(const uint8_t* counts, const uint8_t* symbols, int total, HuffmanTable& table) {
    table = HuffmanTable{};
    int32_t code = 0;
    int k = 0;
    for (int length = 1; length <= 16; length++) {
        const int n = counts[length - 1];
        table.valueOffset[length] = k - code;
        table.maxCode[length] = n ? code + n - 1 : -1;
        for (int i = 0; i < n; i++, k++, code++) {
            if (length <= kLookupBits) {
                const int shift = kLookupBits - length;
                const int base = code << shift;
                if (base + (1 << shift) > (1 << kLookupBits)) return false;
                for (int j = 0; j < (1 << shift); j++) {
                    table.lookup[base + j] = static_cast<uint16_t>((length << 8) | symbols[k]);
                }
            }
        }
        if (code >= (int32_t(1) << length)) return false;
        code <<= 1;
    }
    std::memcpy(table.values, symbols, static_cast<size_t>(total));
    table.total = total;
    table.defined = true;
    return true;
}

// Fills the `joined` of a table of AC codes.
void JoinValues(HuffmanTable& table) {
    for (int bits = 0; bits < 1 << kJoinedBits; bits++) {
        const uint16_t entry = table.lookup[bits >> (kJoinedBits - kLookupBits)];
        const int length = entry >> 8, size = entry & 15, run = entry >> 4 & 15;
        if (!entry || size == 0 || length + size > kJoinedBits) continue;
        const int value = Extend(bits >> (kJoinedBits - length - size) & ((1 << size) - 1), size);
        table.joined[bits] = static_cast<int32_t>(static_cast<uint32_t>(value) << 16) | run << 8 | (length + size);
    }
}

// Reads the entropy-coded data of a scan: removes the stuffed zero after each 0xFF and stops at
// a marker. Past the marker (or the end of the data) it supplies zero bits and counts them; a
// decoder that consumed any of them ran past its data.
struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;     // the next byte to read; at the 0xFF of the marker once `marker` is set
    uint64_t buffer = 0;  // left-aligned
    int count = 0;        // valid bits in `buffer`
    int fake = 0;         // how many of them, at the end, are padding past the data
    bool marker = false;

    void Start(size_t at) {
        pos = at;
        buffer = 0;
        count = 0;
        fake = 0;
        marker = false;
    }

    void Fill() {
        if (!marker && size - pos >= 8) {
            uint64_t next;
            std::memcpy(&next, data + pos, 8);
            // Without a 0xFF among the next eight bytes as many as there is room for go in at once.
            if (((~next - 0x0101010101010101ull) & next & 0x8080808080808080ull) == 0) {
                const int bytes = (63 - count) >> 3;
                buffer |= __builtin_bswap64(next) >> count;
                pos += static_cast<size_t>(bytes);
                count += 8 * bytes;
                buffer &= ~uint64_t(0) << (64 - count);
                return;
            }
        }
        while (count <= 56) {
            uint32_t byte = 0;
            if (!marker && pos < size) {
                byte = data[pos];
                if (byte == 0xFF) {
                    size_t next = pos + 1;
                    while (next < size && data[next] == 0xFF) next++;
                    if (next < size && data[next] == 0x00) {
                        pos = next + 1;
                    } else {
                        marker = true;
                        pos = next - 1;
                        byte = 0;
                        fake += 8;
                    }
                } else {
                    pos++;
                }
            } else {
                fake += 8;
            }
            buffer |= static_cast<uint64_t>(byte) << (56 - count);
            count += 8;
        }
    }

    bool Overrun() const { return count < fake; }

    uint32_t Peek16() {
        if (count < 16) Fill();
        return static_cast<uint32_t>(buffer >> 48);
    }

    void Consume(int n) {
        buffer <<= n;
        count -= n;
    }

    // n in [0, 16].
    int Bits(int n) {
        if (n == 0) return 0;
        if (count < n) Fill();
        const int v = static_cast<int>(buffer >> (64 - n));
        Consume(n);
        return v;
    }

    int Bit() { return Bits(1); }
    void Skip(int n) {
        if (count < n) Fill();
        Consume(n);
    }

    // The symbol of the next code, -1 for a code the table does not have.
    int Decode(const HuffmanTable& table) {
        const uint32_t bits16 = Peek16();
        const uint16_t entry = table.lookup[bits16 >> (16 - kLookupBits)];
        if (entry) {
            Consume(entry >> 8);
            return entry & 0xFF;
        }
        for (int length = kLookupBits + 1; length <= 16; length++) {
            const int32_t code = static_cast<int32_t>(bits16 >> (16 - length));
            if (code <= table.maxCode[length]) {
                const int32_t index = code + table.valueOffset[length];
                if (index < 0 || index >= table.total) return -1;
                Consume(length);
                return table.values[index];
            }
        }
        return -1;
    }
};

struct Component {
    int id = 0;
    int h = 1;
    int v = 1;
    int quantSlot = 0;
    int widthBlocks = 0;   // blocks a non-interleaved scan codes: ceil(component width / 8)
    int heightBlocks = 0;
    int blocksW = 0;       // blocks of the MCU-padded component (planes and coefficients)
    int blocksH = 0;
    bool latched = false;  // quantization table taken (at the component's first scan)
    uint16_t quant[64] = {};  // natural order
    int dcTable = 0;
    int acTable = 0;
    int dcPredictor = 0;
    Room<int16_t> coefficients;  // progressive: blocksW * blocksH blocks of 64
    Room<uint8_t> plane;         // blocksW * side by blocksH * side samples, or the rows of an MCU's
    int shift = 0;               // each block keeps side = 8 >> shift samples per axis

    int Side() const { return 8 >> shift; }
    size_t Kept() const { return shift == 3 ? 1 : 64; }  // coefficients of a block
    size_t PlaneStride() const { return static_cast<size_t>(blocksW) * static_cast<size_t>(Side()); }
};

enum class ScanMode { Sequential, DcFirst, DcRefine, AcFirst, AcRefine };

class Decoder final : public ImageRows {
public:
    Decoder(const uint8_t* data, size_t size, const JpegUse& use, PageWork& work)
        : data_(data), size_(size), use_(use), work_(work) {
        bits_.data = data;
        bits_.size = size;
    }

    // Reads up to the frame header.
    bool ReadHeader() { return Read(Until::Frame); }
    // Reads up to the first row: all of the file unless its rows can be decoded as they are asked for.
    bool Open();
    const uint8_t* Next() override;
    bool NextPixels(uint32_t* out) override;
    // After the last row: whether the file goes on to its end as it should.
    bool Finish() { return !streaming_ || (FinishScan() && Read(Until::End)); }

    const std::string& Reason() const { return reason_; }
    JpegInfo Info() const {
        JpegInfo info;
        info.width = width_;
        info.height = height_;
        info.components = componentCount_;
        info.progressive = progressive_;
        return info;
    }

private:
    bool Fail(const char* reason) {
        reason_ = reason;
        return false;
    }
    enum class Until { Frame, Scan, End };
    enum class Model { Gray, YCbCr, Rgb, Cmyk, Ycck };

    bool Read(Until until);
    bool Pay(uint64_t units) { return work_.Decode(units) || Fail("budget"); }
    bool NextMarker(int& marker);
    bool Segment(const uint8_t*& segment, size_t& length);
    bool ReadFrame(int marker, const uint8_t* s, size_t n);
    bool ReadQuant(const uint8_t* s, size_t n);
    bool ReadHuffman(const uint8_t* s, size_t n);
    bool ReadScan(const uint8_t* s, size_t n);
    bool Allocate();
    bool BeginScan();
    bool DecodeMcuRow(int row);
    bool DecodeScan();
    // Goes to the marker that ends a scan nothing of which is kept.
    bool PassScan();
    bool Restart();
    bool FinishScan();
    bool DecodeBlock(Component& c, int bx, int by);
    bool DecodeSequential(Component& c, int bx, int by);
    bool DecodeDcFirst(Component& c, int16_t* block);
    bool DecodeDcRefine(int16_t* block);
    bool DecodeAcFirst(const Component& c, int16_t* block);
    bool DecodeAcRefine(const Component& c, int16_t* block);
    bool TransformMcuRow(int row);
    Model OwnModel() const;
    bool PlaneRows(const uint8_t* (&rows)[4]);
    void Colors(const uint8_t* const (&rows)[4], uint32_t* out) const;
    // The dequantized block at (bx, by) of `c` transformed into its plane, reduced by c.shift, at most 2.
    static void Store(Component& c, const int16_t* block, int bx, int by);

    const uint8_t* data_;
    size_t size_;
    const JpegUse use_;
    PageWork& work_;
    size_t pos_ = 0;
    std::string reason_;

    bool frame_ = false;
    bool progressive_ = false;
    int width_ = 0;
    int height_ = 0;
    int componentCount_ = 0;
    int hMax_ = 1;
    int vMax_ = 1;
    int mcusX_ = 0;
    int mcusY_ = 0;
    Component components_[4];
    bool allocated_ = false;
    int scans_ = 0;
    // Coefficients the scans visit, each scan its blocks times its band (Se - Ss + 1), and the
    // most allowed: kMaxPasses passes over every coefficient of the frame.
    uint64_t visited_ = 0;
    uint64_t maxVisited_ = 0;
    // The rows: the planes hold bandRows_ of them, those of a row of MCUs, which are decoded as they are asked for
    // (streaming_) or made of a progressive frame's coefficients then; or all, with 0.
    bool streaming_ = false;
    int bandRows_ = 0;
    int row_ = 0;  // the next one
    Model model_ = Model::Gray;
    std::vector<uint8_t> widened_[4];  // a row of a component that has fewer columns
    std::vector<uint32_t> colors_;     // a row's pixels on their way to samples_
    std::vector<uint8_t> samples_;

    bool jfif_ = false;
    bool adobe_ = false;
    int adobeTransform_ = -1;

    bool quantDefined_[4] = {};
    uint16_t quant_[4][64] = {};  // natural order
    HuffmanTable dc_[4];
    HuffmanTable ac_[4];
    int restartInterval_ = 0;

    // The current scan.
    int scanCount_ = 0;
    int scanMcusX_ = 0;
    int scanMcusY_ = 0;
    uint64_t mcuUnits_ = 0;
    int restartsLeft_ = 0;
    int scanComponents_[4] = {};
    int ss_ = 0;
    int se_ = 63;
    int ah_ = 0;
    int al_ = 0;
    ScanMode mode_ = ScanMode::Sequential;
    int eobRun_ = 0;
    int nextRestart_ = 0;
    BitReader bits_;
};

bool Decoder::NextMarker(int& marker) {
    // Skip anything before the 0xFF (libjpeg does the same, with a warning), then fill bytes.
    const void* const next = pos_ < size_ ? std::memchr(data_ + pos_, 0xFF, size_ - pos_) : nullptr;
    if (!next) return false;
    pos_ = static_cast<size_t>(static_cast<const uint8_t*>(next) - data_);
    while (pos_ < size_ && data_[pos_] == 0xFF) pos_++;
    if (pos_ >= size_) return false;
    marker = data_[pos_++];
    return true;
}

bool Decoder::Segment(const uint8_t*& segment, size_t& length) {
    if (size_ - pos_ < 2) return Fail("jpeg-truncated");
    const size_t total = (static_cast<size_t>(data_[pos_]) << 8) | data_[pos_ + 1];
    if (total < 2) return Fail("jpeg-corrupt");
    if (size_ - pos_ < total) return Fail("jpeg-truncated");
    segment = data_ + pos_ + 2;
    length = total - 2;
    pos_ += total;
    return Pay(kSegmentUnits + total);
}

bool Decoder::Read(Until until) {
    if (pos_ == 0) {
        if (size_ < 4 || data_[0] != 0xFF || data_[1] != 0xD8) return Fail("jpeg-not-jpeg");
        pos_ = 2;
    }
    for (;;) {
        int marker = 0;
        if (!NextMarker(marker)) return Fail("jpeg-truncated");
        if (marker == 0xD9) {  // EOI
            if (!frame_) return Fail("jpeg-no-frame");
            return scans_ > 0 || Fail("jpeg-no-scan");
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;  // TEM, stray RSTn
        if (marker == 0xD8) return Fail("jpeg-corrupt");
        if (marker == 0xDC) return Fail("jpeg-dnl");
        if (marker == 0xCC) return Fail("jpeg-arithmetic");  // DAC
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4) {
            if (marker >= 0xC9) return Fail("jpeg-arithmetic");
            if (marker == 0xC3 || marker == 0xC7) return Fail("jpeg-lossless");
            if (marker >= 0xC5) return Fail("jpeg-hierarchical");
            if (marker == 0xC8) return Fail("jpeg-unsupported-frame");
        }
        const uint8_t* s = nullptr;
        size_t n = 0;
        if (!Segment(s, n)) return false;
        switch (marker) {
        case 0xC0:
        case 0xC1:
        case 0xC2:
            if (!ReadFrame(marker, s, n)) return false;
            if (until == Until::Frame) return true;
            break;
        case 0xC4:
            if (!ReadHuffman(s, n)) return false;
            break;
        case 0xDB:
            if (!ReadQuant(s, n)) return false;
            break;
        case 0xDD:
            if (n != 2) return Fail("jpeg-corrupt");
            restartInterval_ = (s[0] << 8) | s[1];
            break;
        case 0xDA:
            if (!ReadScan(s, n)) return false;
            if (until == Until::Scan) return true;
            // The rows of a frame decoded as they were asked for are gone: no scan may follow them.
            if (streaming_) return Fail("jpeg-corrupt");
            if (!DecodeScan()) return false;
            break;
        case 0xE0:  // APP0
            jfif_ = jfif_ || (n >= 5 && std::memcmp(s, "JFIF", 5) == 0);
            break;
        case 0xEE:  // APP14
            if (n >= 12 && std::memcmp(s, "Adobe", 5) == 0) {
                adobe_ = true;
                adobeTransform_ = s[11];
            }
            break;
        default:  // APPn, COM and reserved markers: skipped
            break;
        }
    }
}

bool Decoder::ReadFrame(int marker, const uint8_t* s, size_t n) {
    if (frame_) return Fail("jpeg-corrupt");
    if (n < 6) return Fail("jpeg-corrupt");
    if (s[0] == 12) return Fail("jpeg-12-bit");
    if (s[0] != 8) return Fail("jpeg-precision");
    height_ = (s[1] << 8) | s[2];
    width_ = (s[3] << 8) | s[4];
    componentCount_ = s[5];
    if (height_ == 0) return Fail("jpeg-dnl");  // the height comes in a DNL marker
    if (width_ == 0 || width_ > kMaxDimension || height_ > kMaxDimension) return Fail("jpeg-dimensions");
    if (static_cast<uint64_t>(width_) * static_cast<uint64_t>(height_) > kMaxPixels) return Fail("jpeg-too-large");
    if (componentCount_ != 1 && componentCount_ != 3 && componentCount_ != 4) return Fail("jpeg-components");
    if (n != 6 + 3 * static_cast<size_t>(componentCount_)) return Fail("jpeg-corrupt");
    progressive_ = marker == 0xC2;
    hMax_ = 1;
    vMax_ = 1;
    for (int i = 0; i < componentCount_; i++) {
        Component& c = components_[i];
        c.id = s[6 + 3 * i];
        c.h = s[7 + 3 * i] >> 4;
        c.v = s[7 + 3 * i] & 15;
        c.quantSlot = s[8 + 3 * i];
        if (c.h < 1 || c.h > 2 || c.v < 1 || c.v > 2) return Fail("jpeg-sampling");
        if (c.quantSlot > 3) return Fail("jpeg-corrupt");
        for (int j = 0; j < i; j++) {
            if (components_[j].id == c.id) return Fail("jpeg-corrupt");
        }
        if (c.h > hMax_) hMax_ = c.h;
        if (c.v > vMax_) vMax_ = c.v;
    }
    mcusX_ = (width_ + 8 * hMax_ - 1) / (8 * hMax_);
    mcusY_ = (height_ + 8 * vMax_ - 1) / (8 * vMax_);
    for (int i = 0; i < componentCount_; i++) {
        Component& c = components_[i];
        const int w = (width_ * c.h + hMax_ - 1) / hMax_;
        const int h = (height_ * c.v + vMax_ - 1) / vMax_;
        c.widthBlocks = (w + 7) / 8;
        c.heightBlocks = (h + 7) / 8;
        c.blocksW = mcusX_ * c.h;
        c.blocksH = mcusY_ * c.v;
        // One that has half the columns and rows already is halved once less, and so comes out as large as the others.
        c.shift = use_.scaleShift - (use_.scaleShift > 0 && c.h < hMax_ && c.v < vMax_ ? 1 : 0);
    }
    frame_ = true;
    return true;
}

bool Decoder::ReadQuant(const uint8_t* s, size_t n) {
    size_t i = 0;
    while (i < n) {
        const int precision = s[i] >> 4;
        const int slot = s[i] & 15;
        if (precision > 1 || slot > 3) return Fail("jpeg-corrupt");
        const size_t bytes = precision ? 128 : 64;
        if (n - i - 1 < bytes) return Fail("jpeg-corrupt");
        const uint8_t* q = s + i + 1;
        for (int k = 0; k < 64; k++) {
            quant_[slot][kNaturalOrder[k]] =
                precision ? static_cast<uint16_t>((q[2 * k] << 8) | q[2 * k + 1]) : q[k];
        }
        quantDefined_[slot] = true;
        i += 1 + bytes;
    }
    return true;
}

bool Decoder::ReadHuffman(const uint8_t* s, size_t n) {
    size_t i = 0;
    while (i < n) {
        const int tableClass = s[i] >> 4;
        const int slot = s[i] & 15;
        if (tableClass > 1 || slot > 3) return Fail("jpeg-corrupt");
        if (n - i - 1 < 16) return Fail("jpeg-corrupt");
        const uint8_t* counts = s + i + 1;
        int total = 0;
        for (int k = 0; k < 16; k++) total += counts[k];
        if (total > 256 || n - i - 17 < static_cast<size_t>(total)) return Fail("jpeg-corrupt");
        if (!Pay(kTableUnits)) return false;
        HuffmanTable& table = tableClass ? ac_[slot] : dc_[slot];
        if (!BuildHuffman(counts, counts + 16, total, table)) return Fail("jpeg-corrupt");
        if (tableClass) JoinValues(table);
        i += 17 + static_cast<size_t>(total);
    }
    return true;
}

bool Decoder::ReadScan(const uint8_t* s, size_t n) {
    if (!frame_) return Fail("jpeg-corrupt");
    if (++scans_ > kMaxScans) return Fail("jpeg-too-many-scans");
    if (n < 1) return Fail("jpeg-corrupt");
    scanCount_ = s[0];
    if (scanCount_ < 1 || scanCount_ > componentCount_ || n != 4 + 2 * static_cast<size_t>(scanCount_)) {
        return Fail("jpeg-corrupt");
    }
    int blocksPerMcu = 0;
    for (int i = 0; i < scanCount_; i++) {
        const int id = s[1 + 2 * i];
        int index = -1;
        for (int j = 0; j < componentCount_; j++) {
            if (components_[j].id == id) index = j;
        }
        if (index < 0) return Fail("jpeg-corrupt");
        for (int j = 0; j < i; j++) {
            if (scanComponents_[j] == index) return Fail("jpeg-corrupt");
        }
        scanComponents_[i] = index;
        Component& c = components_[index];
        c.dcTable = s[2 + 2 * i] >> 4;
        c.acTable = s[2 + 2 * i] & 15;
        if (c.dcTable > 3 || c.acTable > 3) return Fail("jpeg-corrupt");
        blocksPerMcu += c.h * c.v;
    }
    if (scanCount_ > 1 && blocksPerMcu > 10) return Fail("jpeg-corrupt");
    const uint8_t* p = s + 1 + 2 * scanCount_;
    ss_ = p[0];
    se_ = p[1];
    ah_ = p[2] >> 4;
    al_ = p[2] & 15;
    if (!progressive_) {
        // libjpeg ignores Ss, Se, Ah and Al of a sequential scan; so do we.
        ss_ = 0;
        se_ = 63;
        ah_ = 0;
        al_ = 0;
        mode_ = ScanMode::Sequential;
    } else {
        if (ss_ > se_ || se_ > 63 || al_ > 13) return Fail("jpeg-corrupt");
        if (ss_ == 0 && se_ != 0) return Fail("jpeg-corrupt");
        if (ss_ > 0 && scanCount_ != 1) return Fail("jpeg-corrupt");
        if (ah_ != 0 && al_ != ah_ - 1) return Fail("jpeg-corrupt");
        if (ss_ == 0) {
            mode_ = ah_ == 0 ? ScanMode::DcFirst : ScanMode::DcRefine;
        } else {
            mode_ = ah_ == 0 ? ScanMode::AcFirst : ScanMode::AcRefine;
        }
    }
    for (int i = 0; i < scanCount_; i++) {
        Component& c = components_[scanComponents_[i]];
        const bool needsDc = mode_ == ScanMode::Sequential || mode_ == ScanMode::DcFirst;
        const bool needsAc = mode_ == ScanMode::Sequential || mode_ == ScanMode::AcFirst ||
                             mode_ == ScanMode::AcRefine;
        if (needsDc && !dc_[c.dcTable].defined) return Fail("jpeg-corrupt");
        if (needsAc && !ac_[c.acTable].defined) return Fail("jpeg-corrupt");
        if (!c.latched) {
            if (!quantDefined_[c.quantSlot]) return Fail("jpeg-corrupt");
            std::memcpy(c.quant, quant_[c.quantSlot], sizeof(c.quant));
            c.latched = true;
        }
    }
    return true;
}

bool Decoder::Allocate() {
    if (allocated_) return true;
    // Every block of every component is coded by at least one Huffman code of at least one bit
    // (a sequential scan or the first DC scan), so a frame cannot have more blocks than eight
    // times the bytes after its first scan header. This refuses a forged size before the buffers
    // it would need are allocated.
    uint64_t blocks = 0;
    for (int i = 0; i < componentCount_; i++) {
        blocks += static_cast<uint64_t>(components_[i].widthBlocks) * static_cast<uint64_t>(components_[i].heightBlocks);
    }
    if (blocks > 8 * static_cast<uint64_t>(size_ - pos_)) return Fail("jpeg-truncated");
    const auto samplesOf = [&](const Component& c) {
        return static_cast<size_t>(c.blocksW) *
               static_cast<size_t>((bandRows_ > 0 ? c.v : c.blocksH) * c.Side() * c.Side());
    };
    const auto coefficientsOf = [&](const Component& c) {
        return progressive_ ? static_cast<size_t>(c.blocksW) * static_cast<size_t>(c.blocksH) * c.Kept() : 0;
    };
    size_t bytes = 0;
    for (int i = 0; i < componentCount_; i++) {
        bytes += samplesOf(components_[i]) + coefficientsOf(components_[i]) * sizeof(int16_t);
    }
    if (bytes > kMaxWholeJpegBytes) return Fail("jpeg-too-large");
    for (int i = 0; i < componentCount_; i++) {
        Component& c = components_[i];
        const size_t samples = samplesOf(c);
        c.plane = NewRoom<uint8_t>(samples);
        if (!c.plane) return Fail("jpeg-too-large");
        if (progressive_) {
            c.coefficients = ClearedRoom<int16_t>(coefficientsOf(c));
            if (!c.coefficients) return Fail("jpeg-too-large");
        }
        // Gray for what no scan gives.
        for (size_t at = 0; bandRows_ == 0 && at < samples; at += kPaidFill) {
            if (!Pay(kPaidFill / 8)) return false;
            std::memset(c.plane.get() + at, 128, std::min(kPaidFill, samples - at));
        }
        maxVisited_ += static_cast<uint64_t>(kMaxPasses) * 64 * static_cast<uint64_t>(c.blocksW) *
                       static_cast<uint64_t>(c.blocksH);
    }
    allocated_ = true;
    return true;
}

// Makes ready for the first MCU of the scan ReadScan read.
bool Decoder::BeginScan() {
    scanMcusX_ = mcusX_;
    scanMcusY_ = mcusY_;
    uint64_t perMcu = 0;
    for (int i = 0; i < scanCount_; i++) {
        Component& c = components_[scanComponents_[i]];
        perMcu += static_cast<uint64_t>(c.h * c.v);
        c.dcPredictor = 0;
    }
    if (scanCount_ == 1) {
        scanMcusX_ = components_[scanComponents_[0]].widthBlocks;
        scanMcusY_ = components_[scanComponents_[0]].heightBlocks;
        perMcu = 1;
    }
    // The coefficients this scan visits. A progressive scan costs its band in every block whatever
    // its data says (an end-of-band run of 32767 blocks is a few bits), so the sum over the scans is
    // what bounds the work, not the data size.
    const uint64_t band = static_cast<uint64_t>(se_ - ss_ + 1);
    visited_ += static_cast<uint64_t>(scanMcusX_) * static_cast<uint64_t>(scanMcusY_) * perMcu * band;
    if (visited_ > maxVisited_) return Fail("jpeg-too-much-work");
    mcuUnits_ = perMcu * (progressive_ ? kScanBlockUnits + band : kBlockUnits);
    eobRun_ = 0;
    nextRestart_ = 0;
    restartsLeft_ = restartInterval_;
    bits_.Start(pos_);
    return true;
}

// The next row of the scan's MCUs, into row `row` of those the planes hold.
bool Decoder::DecodeMcuRow(int row) {
    for (int mx = 0; mx < scanMcusX_; mx++) {
        if (mx % kPaidMcus == 0 && !Pay(static_cast<uint64_t>(std::min(kPaidMcus, scanMcusX_ - mx)) * mcuUnits_)) {
            return false;
        }
        if (restartInterval_) {
            if (restartsLeft_ == 0) {
                if (!Restart()) return false;
                restartsLeft_ = restartInterval_;
            }
            restartsLeft_--;
        }
        if (scanCount_ == 1) {
            if (!DecodeBlock(components_[scanComponents_[0]], mx, row)) return false;
        } else {
            for (int i = 0; i < scanCount_; i++) {
                Component& c = components_[scanComponents_[i]];
                for (int y = 0; y < c.v; y++) {
                    for (int x = 0; x < c.h; x++) {
                        if (!DecodeBlock(c, mx * c.h + x, row * c.v + y)) return false;
                    }
                }
            }
        }
        if (bits_.Overrun()) return Fail("jpeg-truncated");
    }
    return true;
}

bool Decoder::DecodeScan() {
    if (!Allocate()) return false;
    if (ss_ > 0 && components_[scanComponents_[0]].shift == 3) return PassScan();
    if (!BeginScan()) return false;
    for (int my = 0; my < scanMcusY_; my++) {
        if (!DecodeMcuRow(my)) return false;
    }
    return FinishScan();
}

// The place of the first marker from `pos` on: a 0xFF that no zero and no other follows; `size` without one.
static size_t MarkerFrom(const uint8_t* data, size_t size, size_t pos) {
    while (pos + 1 < size) {
        const void* const next = std::memchr(data + pos, 0xFF, size - 1 - pos);
        if (!next) break;
        pos = static_cast<size_t>(static_cast<const uint8_t*>(next) - data);
        if (data[pos + 1] != 0x00 && data[pos + 1] != 0xFF) return pos;
        pos++;
    }
    return size;
}

// Leaves the entropy-coded data of an interval at its marker: what is left in the bit buffer is
// padding. Bytes before the marker that no MCU used are skipped (libjpeg does the same).
static size_t SkipToMarker(const uint8_t* data, size_t size, const BitReader& bits) {
    return bits.marker ? bits.pos : MarkerFrom(data, size, bits.pos);
}

bool Decoder::PassScan() {
    while (pos_ < size_) {
        const size_t end = std::min(size_, pos_ + kPassedBytes), marker = MarkerFrom(data_, end, pos_);
        if (!Pay((marker - pos_) / 8 + 1)) return false;
        const bool restart = marker < end && data_[marker + 1] >= 0xD0 && data_[marker + 1] <= 0xD7;
        // The last byte may be the first of a marker.
        pos_ = restart ? marker + 2 : marker < end || end == size_ ? marker : end - 1;
        if (marker < end && !restart) break;
    }
    return true;
}

bool Decoder::Restart() {
    if (bits_.Overrun()) return Fail("jpeg-truncated");
    size_t pos = SkipToMarker(data_, size_, bits_);
    while (pos < size_ && data_[pos] == 0xFF) pos++;
    if (pos >= size_) return Fail("jpeg-truncated");
    if (data_[pos] != 0xD0 + (nextRestart_ & 7)) return Fail("jpeg-corrupt");
    nextRestart_++;
    for (int i = 0; i < scanCount_; i++) components_[scanComponents_[i]].dcPredictor = 0;
    eobRun_ = 0;
    bits_.Start(pos + 1);
    return true;
}

bool Decoder::FinishScan() {
    if (bits_.Overrun()) return Fail("jpeg-truncated");
    pos_ = SkipToMarker(data_, size_, bits_);
    return true;
}

bool Decoder::DecodeBlock(Component& c, int bx, int by) {
    if (mode_ == ScanMode::Sequential) return DecodeSequential(c, bx, by);
    int16_t* block = c.coefficients.get() +
                     (static_cast<size_t>(by) * static_cast<size_t>(c.blocksW) + static_cast<size_t>(bx)) * c.Kept();
    switch (mode_) {
    case ScanMode::DcFirst: return DecodeDcFirst(c, block);
    case ScanMode::DcRefine: return DecodeDcRefine(block);
    case ScanMode::AcFirst: return DecodeAcFirst(c, block);
    default: return DecodeAcRefine(c, block);
    }
}

// A sequential block: decoded, dequantized and transformed into the component plane.
bool Decoder::DecodeSequential(Component& c, int bx, int by) {
    int16_t block[64] = {};
    const int s = bits_.Decode(dc_[c.dcTable]);
    if (s < 0 || s > 15) return Fail("jpeg-corrupt");
    const int diff = s ? Extend(bits_.Bits(s), s) : 0;
    const int dc = c.dcPredictor + diff;
    if (dc < -32768 || dc > 32767) return Fail("jpeg-corrupt");
    c.dcPredictor = dc;
    block[0] = Saturate16(dc * static_cast<int32_t>(c.quant[0]));
    const HuffmanTable& ac = ac_[c.acTable];
    if (c.shift == 3) {
        for (int k = 1; k < 64; k++) {
            const int rs = bits_.Decode(ac);
            if (rs < 0) return Fail("jpeg-corrupt");
            const int size = rs & 15;
            if (size == 0 && rs != 0xF0) break;
            k += rs >> 4;
            if (k > 63 && size > 0) return Fail("jpeg-corrupt");
            bits_.Skip(size);
        }
        c.plane[static_cast<size_t>(by) * c.PlaneStride() + static_cast<size_t>(bx)] = MeanOf(block[0]);
        return true;
    }
    bool flat = true;
    for (int k = 1; k < 64; k++) {
        if (bits_.count < 32) bits_.Fill();
        if (const int32_t joined = ac.joined[bits_.buffer >> (64 - kJoinedBits)]) {
            k += joined >> 8 & 15;
            if (k > 63) return Fail("jpeg-corrupt");
            bits_.Consume(joined & 255);
            flat = false;
            const int natural = kNaturalOrder[k];
            block[natural] = Saturate16((joined >> 16) * static_cast<int32_t>(c.quant[natural]));
            continue;
        }
        const int rs = bits_.Decode(ac);
        if (rs < 0) return Fail("jpeg-corrupt");
        const int r = rs >> 4;
        const int size = rs & 15;
        if (size == 0) {
            if (r != 15) break;
            k += 15;
            continue;
        }
        k += r;
        if (k > 63) return Fail("jpeg-corrupt");
        flat = false;
        const int natural = kNaturalOrder[k];
        block[natural] = Saturate16(Extend(bits_.Bits(size), size) * static_cast<int32_t>(c.quant[natural]));
    }
    if (flat) {
        const size_t stride = c.PlaneStride(), side = static_cast<size_t>(c.Side());
        uint8_t* out = c.plane.get() + static_cast<size_t>(by) * side * stride + static_cast<size_t>(bx) * side;
        const int mean = side == 8 ? MeanOf(block[0]) : ReducedMeanOf(block[0]);
        for (size_t y = 0; y < side; y++) std::memset(out + y * stride, mean, side);
        return true;
    }
    Store(c, block, bx, by);
    return true;
}

bool Decoder::DecodeDcFirst(Component& c, int16_t* block) {
    const int s = bits_.Decode(dc_[c.dcTable]);
    if (s < 0 || s > 15) return Fail("jpeg-corrupt");
    const int diff = s ? Extend(bits_.Bits(s), s) : 0;
    const int dc = c.dcPredictor + diff;
    if (dc < -32768 || dc > 32767) return Fail("jpeg-corrupt");
    c.dcPredictor = dc;
    block[0] = Saturate16(dc * (int32_t(1) << al_));
    return true;
}

bool Decoder::DecodeDcRefine(int16_t* block) {
    if (bits_.Bit()) block[0] = static_cast<int16_t>(block[0] | (1 << al_));
    return true;
}

bool Decoder::DecodeAcFirst(const Component& c, int16_t* block) {
    if (eobRun_ > 0) {
        eobRun_--;
        return true;
    }
    const HuffmanTable& ac = ac_[c.acTable];
    for (int k = ss_; k <= se_; k++) {
        const int rs = bits_.Decode(ac);
        if (rs < 0) return Fail("jpeg-corrupt");
        const int r = rs >> 4;
        const int s = rs & 15;
        if (s == 0) {
            if (r < 15) {
                eobRun_ = (1 << r) - 1;
                if (r) eobRun_ += bits_.Bits(r);
                break;
            }
            k += 15;
            continue;
        }
        k += r;
        if (k > se_) return Fail("jpeg-corrupt");
        block[kNaturalOrder[k]] = Saturate16(Extend(bits_.Bits(s), s) * (int32_t(1) << al_));
    }
    return true;
}

// T.81 G.1.2.3, in libjpeg's formulation (decode_mcu_AC_refine).
bool Decoder::DecodeAcRefine(const Component& c, int16_t* block) {
    const int p1 = 1 << al_;
    const int m1 = -p1;
    int k = ss_;
    auto refine = [&](int16_t& coefficient) {
        if (bits_.Bit() && (coefficient & p1) == 0) {
            coefficient = Saturate16(coefficient + (coefficient >= 0 ? p1 : m1));
        }
    };
    if (eobRun_ == 0) {
        const HuffmanTable& ac = ac_[c.acTable];
        for (; k <= se_; k++) {
            const int rs = bits_.Decode(ac);
            if (rs < 0) return Fail("jpeg-corrupt");
            int r = rs >> 4;
            int s = rs & 15;
            if (s) {
                if (s != 1) return Fail("jpeg-corrupt");
                s = bits_.Bit() ? p1 : m1;
            } else if (r != 15) {
                eobRun_ = 1 << r;
                if (r) eobRun_ += bits_.Bits(r);
                break;  // the rest of this block is handled with the end-of-band run below
            }
            // Skip r zero coefficients (refining the nonzero ones passed on the way), then
            // place the new coefficient, if any.
            for (; k <= se_; k++) {
                int16_t& coefficient = block[kNaturalOrder[k]];
                if (coefficient != 0) {
                    refine(coefficient);
                } else {
                    if (r == 0) break;
                    r--;
                }
            }
            if (s) {
                if (k > se_) return Fail("jpeg-corrupt");
                block[kNaturalOrder[k]] = static_cast<int16_t>(s);
            }
        }
    }
    if (eobRun_ > 0) {
        for (; k <= se_; k++) {
            int16_t& coefficient = block[kNaturalOrder[k]];
            if (coefficient != 0) refine(coefficient);
        }
        eobRun_--;
    }
    return true;
}

void Decoder::Store(Component& c, const int16_t* block, int bx, int by) {
    const size_t stride = c.PlaneStride();
    const int side = c.Side();
    uint8_t* out = c.plane.get() + static_cast<size_t>(by) * static_cast<size_t>(side) * stride +
                   static_cast<size_t>(bx) * static_cast<size_t>(side);
    if (c.shift == 0) {
        gfx::IdctBlock(block, out, stride);
    } else {
        gfx::ActiveKernels().image.reduceBlock(block, out, stride, c.shift);
    }
}

// Row `row` of a progressive frame's MCUs, from the coefficients its scans gave into the planes.
bool Decoder::TransformMcuRow(int row) {
    const auto dequantize = gfx::ActiveKernels().image.dequantize;
    for (int i = 0; i < componentCount_; i++) {
        Component& c = components_[i];
        const int16_t* levels = c.coefficients.get() +
                                static_cast<size_t>(row * c.v) * static_cast<size_t>(c.blocksW) * c.Kept();
        int16_t block[64];
        for (int y = 0; y < c.v; y++) {
            for (int bx = 0; bx < c.blocksW; bx++, levels += c.Kept()) {
                if (bx % kPaidBlocks == 0 &&
                    !Pay(static_cast<uint64_t>(std::min(kPaidBlocks, c.blocksW - bx)) * kTransformUnits)) {
                    return false;
                }
                if (c.shift == 3) {
                    c.plane[static_cast<size_t>(y) * c.PlaneStride() + static_cast<size_t>(bx)] = MeanOf(
                        Saturate16(levels[0] * static_cast<int32_t>(c.quant[0])));
                    continue;
                }
                dequantize(levels, c.quant, block);
                Store(c, block, bx, y);
            }
        }
    }
    return true;
}

Decoder::Model Decoder::OwnModel() const {
    if (componentCount_ == 1) return Model::Gray;
    const int transform = adobe_ ? adobeTransform_ : use_.transform;
    if (componentCount_ == 4) return transform == (adobe_ ? 2 : 1) ? Model::Ycck : Model::Cmyk;
    const bool named = !adobe_ && !jfif_ && components_[0].id == 'R' && components_[1].id == 'G' &&
                       components_[2].id == 'B';
    return transform == 0 || named ? Model::Rgb : Model::YCbCr;
}

bool Decoder::Open() {
    if (!Read(Until::Scan)) return false;
    width = gfx::ReducedSize(width_, use_.scaleShift);
    height = gfx::ReducedSize(height_, use_.scaleShift);
    components = componentCount_;
    model_ = OwnModel();
    pixels = use_.colors == JpegColors::Own || (use_.colors == JpegColors::Rgb && componentCount_ == 3);
    streaming_ = !progressive_ && scanCount_ == componentCount_;
    for (int i = 0; i < componentCount_; i++) {
        if (components_[i].h != hMax_ && components_[i].shift == use_.scaleShift) {
            widened_[i].resize(static_cast<size_t>(width));
        }
    }
    if (streaming_ || progressive_) bandRows_ = (8 >> use_.scaleShift) * (streaming_ && scanCount_ == 1 ? 1 : vMax_);
    if (streaming_) return Allocate() && BeginScan();
    if (!DecodeScan() || !Read(Until::End)) {
        // What the scans gave until the damage, unless they gave nothing.
        if (!allocated_ || work_.Stopped()) return false;
        damaged = true;
    }
    return true;
}

// The planes' rows for the next row of the image, at its width; false at the end and at damage.
bool Decoder::PlaneRows(const uint8_t* (&rows)[4]) {
    if (row_ == height) return false;
    const int row = bandRows_ > 0 ? row_ % bandRows_ : row_;
    if (bandRows_ > 0 && row == 0 && !(streaming_ ? DecodeMcuRow(0) : TransformMcuRow(row_ / bandRows_))) {
        damaged = true;
        row_ = height;
        return false;
    }
    row_++;
    for (int i = 0; i < componentCount_; i++) {
        const Component& c = components_[i];
        const bool finer = c.shift < use_.scaleShift;
        rows[i] = c.plane.get() + static_cast<size_t>(c.v == vMax_ || finer ? row : row / 2) * c.PlaneStride();
        if (c.h == hMax_ || finer) continue;
        gfx::ActiveKernels().image.doubleSamples(rows[i], widened_[i].data(), widened_[i].size());
        rows[i] = widened_[i].data();
    }
    return true;
}

// A row in the file's own colours.
void Decoder::Colors(const uint8_t* const (&rows)[4], uint32_t* dst) const {
    const gfx::Kernels& kernels = gfx::ActiveKernels();
    const size_t count = static_cast<size_t>(width);
    switch (model_) {
    case Model::Gray:
        kernels.image.grayToPixels(rows[0], dst, count);
        break;
    case Model::YCbCr:
        kernels.yccToBgra(rows, dst, count);
        break;
    case Model::Rgb:
        kernels.image.planesToPixels(rows, dst, count);
        break;
    case Model::Cmyk: {
        // Adobe writes CMYK inverted (255 - ink); plain CMYK stores the ink.
        const uint8_t ink = adobe_ ? 0 : 255;
        kernels.image.planesToPixels(rows, dst, count);
        kernels.image.multiplyInks(dst, rows[3], ink, ink, count);
        break;
    }
    case Model::Ycck:
        kernels.yccToBgra(rows, dst, count);
        kernels.image.multiplyInks(dst, rows[3], 255, 0, count);
        break;
    }
}

bool Decoder::NextPixels(uint32_t* out) {
    const uint8_t* rows[4] = {};
    if (!PlaneRows(rows)) return false;
    Colors(rows, out);
    return true;
}

const uint8_t* Decoder::Next() {
    const uint8_t* rows[4] = {};
    if (!PlaneRows(rows)) return nullptr;
    if (model_ == Model::Gray) return rows[0];
    const gfx::Kernels& kernels = gfx::ActiveKernels();
    const size_t count = static_cast<size_t>(width);
    samples_.resize(count * static_cast<size_t>(components));
    uint8_t* const out = samples_.data();
    if (model_ == Model::Cmyk) {
        kernels.image.interleaveInks(rows, out, count);
        return out;
    }
    colors_.resize(count);
    uint32_t* const colors = colors_.data();
    if (model_ == Model::Ycck) {
        kernels.yccToBgra(rows, colors, count);
        kernels.image.invertedInks(colors, rows[3], out, count);
        return out;
    }
    Colors(rows, colors);
    kernels.image.pixelsToRgb(colors, out, count);
    return out;
}

} // namespace

bool ReadJpegInfo(const uint8_t* data, size_t size, JpegInfo& info, std::string* reason) {
    PageWork work;
    Decoder decoder(data, size, {}, work);
    if (!decoder.ReadHeader()) {
        if (reason) *reason = decoder.Reason();
        return false;
    }
    info = decoder.Info();
    return true;
}

std::unique_ptr<ImageRows> OpenJpeg(const uint8_t* data, size_t size, const JpegUse& use, PageWork& work,
                                    std::string* reason) {
    auto decoder = std::make_unique<Decoder>(data, size, use, work);
    if (decoder->Open()) return decoder;
    if (reason) *reason = decoder->Reason();
    return nullptr;
}

bool DecodeJpeg(const uint8_t* data, size_t size, gfx::Image& out, std::string* reason, int scaleShift) {
    PageWork work;
    JpegUse use;
    use.scaleShift = scaleShift < 0 || scaleShift > 3 ? 0 : scaleShift;
    const auto decoder = std::make_unique<Decoder>(data, size, use, work);
    bool whole = decoder->Open() && !decoder->damaged;
    gfx::PixelVector pixels;
    if (whole) {
        const size_t width = static_cast<size_t>(decoder->width);
        pixels.resize(width * static_cast<size_t>(decoder->height));
        for (size_t at = 0; at < pixels.size() && whole; at += width) whole = decoder->NextPixels(pixels.data() + at);
    }
    if (!whole || !decoder->Finish()) {
        if (reason) *reason = decoder->Reason();
        return false;
    }
    out.width = decoder->width;
    out.height = decoder->height;
    out.pixels = std::move(pixels);
    out.opaque = true;
    return true;
}

} // namespace rgui::pdf
