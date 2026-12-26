// SPDX-License-Identifier: Apache-2.0
// A JPEG 2000 encoder for the tests, written from ITU-T T.800 and not from the decoder: it codes without loss and with
// every option of the codestream, so that what it writes must come back exactly. Slow and plain.
#pragma once

#include "jbig2_encoder.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace rgui::jpxtest {

// ---------------------------------------------------------------- what to write

struct Coding {
    int levels = 1;
    int blockWidth = 6, blockHeight = 6;          // exponents
    int style = 0;                                // SPcod's code-block style
    std::vector<std::pair<int, int>> precincts;   // exponents, the lowest resolution first; empty: none
    int guard = 2;
    int region = 0;                               // the shift of RGN; every third sample is in the region
};

struct CodedComponent {
    int dx = 1, dy = 1, precision = 8;
    bool isSigned = false;
};

struct Change {
    int firstResolution, firstComponent, layers, endResolution, endComponent, order;
};

enum class Headers { Inside, Main, Tile };  // where the packets' headers go: with them, PPM, PPT

struct Options {
    int x0 = 0, y0 = 0, x1 = 1, y1 = 1;                    // the image
    int tileX0 = 0, tileY0 = 0, tileWidth = 1, tileHeight = 1;
    std::vector<CodedComponent> components;
    std::vector<Coding> main;                              // of each component, by the main header
    std::vector<std::vector<Coding>> tiles;                // of each tile, by its own; empty: the main header's
    int layers = 1, order = 0;
    bool colours = false;                                  // the reversible component transform
    bool sop = false, eph = false;
    std::vector<Change> changes;
    bool changesInTiles = false;
    Headers headers = Headers::Inside;
    bool numberedAnew = false;                             // PPT in each header, else through the tile
    int parts = 1;                                         // tile-parts of a tile, at most
    bool openEnd = false;                                  // the last tile-part has no length
};

struct Samples {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    std::vector<int32_t> v;
    int Width() const { return x1 - x0; }
    int32_t& At(int x, int y) { return v[static_cast<size_t>(y - y0) * static_cast<size_t>(Width()) + size_t(x - x0)]; }
    void Size(int left, int top, int right, int bottom) {
        x0 = left, y0 = top, x1 = std::max(left, right), y1 = std::max(top, bottom);
        v.assign(static_cast<size_t>(Width()) * static_cast<size_t>(y1 - y0), 0);
    }
};

struct Coded {
    std::string data;
    // What decoding gives, [halvings][component].
    std::vector<std::vector<Samples>> pictures;
};

inline int Ceil(int a, int b) { return a >= 0 ? (a + b - 1) / b : -(-a / b); }
inline int CeilShift(int a, int n) { return Ceil(a, 1 << n); }
inline uint32_t Any(uint32_t below) { return jbig2test::Random() % below; }

inline std::string Number(uint32_t v, int bytes) {
    std::string out;
    while (bytes-- > 0) out += static_cast<char>(v >> (8 * bytes));
    return out;
}
inline std::string Marked(uint32_t marker, const std::string& body) {
    return Number(marker, 2) + Number(static_cast<uint32_t>(body.size() + 2), 2) + body;
}

// ---------------------------------------------------------------- bits

// B.10.1 and D.6: seven bits after a byte of ones.
class Bits {
public:
    void Put(uint32_t v, int n) {
        while (n-- > 0) {
            byte_ = byte_ << 1 | (v >> n & 1);
            if (--left_ == 0) Flush();
        }
    }
    // The last byte filled up with zeros. A packet's header never ends with 0xFF, and a segment's data need not say so.
    std::string Finish(bool header) {
        while (left_ != Room()) Put(0, 1);
        if (!out_.empty() && out_.back() == '\xFF') {
            if (header) out_ += '\0';
            else out_.pop_back();
        }
        return out_;
    }

private:
    int Room() const { return !out_.empty() && out_.back() == '\xFF' ? 7 : 8; }
    void Flush() {
        out_ += static_cast<char>(byte_);
        byte_ = 0;
        left_ = Room();
    }
    std::string out_;
    uint32_t byte_ = 0;
    int left_ = 8;
};

// B.10.2
class TagTree {
public:
    TagTree(int width, const std::vector<int>& leaves) {
        levels_.push_back({width, {}});
        for (const int v : leaves) levels_[0].nodes.push_back({v, 0, false});
        while (levels_.back().nodes.size() > 1) {
            const Level& below = levels_.back();
            const int h = Ceil(static_cast<int>(below.nodes.size()) / below.width, 2);
            Level above{Ceil(below.width, 2), {}};
            above.nodes.resize(static_cast<size_t>(above.width * h), {1 << 20, 0, false});
            for (size_t i = 0; i < below.nodes.size(); i++) {
                Node& parent = above.nodes[Up(i, below.width, above.width)];
                parent.value = std::min(parent.value, below.nodes[i].value);
            }
            levels_.push_back(above);
        }
    }
    void Put(Bits& bits, size_t leaf, int threshold) {
        std::vector<Node*> path;
        for (size_t l = 0; l < levels_.size(); l++) {
            path.push_back(&levels_[l].nodes[leaf]);
            if (l + 1 < levels_.size()) leaf = Up(leaf, levels_[l].width, levels_[l + 1].width);
        }
        int low = 0;
        for (size_t l = path.size(); l-- > 0;) {
            Node& n = *path[l];
            low = std::max(low, n.low);
            while (low < threshold) {
                if (low >= n.value) {
                    if (!n.known) bits.Put(1, 1);
                    n.known = true;
                    break;
                }
                bits.Put(0, 1);
                low++;
            }
            n.low = low;
        }
    }

private:
    struct Node {
        int value = 0, low = 0;
        bool known = false;
    };
    struct Level {
        int width;
        std::vector<Node> nodes;
    };
    static size_t Up(size_t i, int width, int above) {
        const size_t w = static_cast<size_t>(width);
        return i / w / 2 * static_cast<size_t>(above) + i % w / 2;
    }
    std::vector<Level> levels_;
};

// ---------------------------------------------------------------- tier-1 (annex D)

struct Part {  // a codeword segment
    int passes = 0;
    std::string data;
};

class BlockCoder {
public:
    BlockCoder(int width, int height, int orientation, int style, const std::vector<int32_t>& v)
        : w_(width), h_(height), orientation_(orientation), style_(style), v_(v), state_(v.size()) {
        Reset();
    }

    std::vector<Part> Code(int planes) {
        std::vector<Part> parts;
        bool begun = false;
        int kind = 2;
        for (int plane = planes - 1; plane >= 0; kind = 0, plane--) {
            for (; kind < 3; kind++) {
                const auto raw = [&](int k, int p) { return (style_ & 1) && k < 2 && planes - p > 4; };
                raw_ = raw(kind, plane);
                if (!begun) {
                    parts.push_back({});
                    mq_ = jbig2test::MqEncoder();
                    bits_ = Bits();
                    begun = true;
                }
                Pass(kind, plane);
                parts.back().passes++;
                if (style_ & 2) Reset();
                const bool last = plane == 0 && kind == 2;
                const bool nextRaw = kind < 2 ? raw(kind + 1, plane) : raw(0, plane - 1);
                if (last || (style_ & 4) || nextRaw != raw_) {
                    parts.back().data = raw_ ? bits_.Finish(false) : Terminated();
                    begun = false;
                }
            }
        }
        return parts;
    }

private:
    struct State {
        bool significant = false, visited = false, refined = false;
    };

    void Reset() {
        for (uint8_t& c : contexts_) c = 0;
        contexts_[0] = 4 << 1;
        contexts_[17] = 3 << 1;
        contexts_[18] = 46 << 1;
    }
    std::string Terminated() {
        std::string data = mq_.Finish();
        data.resize(data.size() - 2);  // the marker
        return data;
    }
    size_t Index(int x, int y) const {
        return static_cast<size_t>(y) * static_cast<size_t>(w_) + static_cast<size_t>(x);
    }
    // -1, 0 or 1: the sign of a significant sample as a sample in row `from` sees it.
    int Seen(int x, int y, int from) const {
        if (x < 0 || y < 0 || x >= w_ || y >= h_) return 0;
        if ((style_ & 8) && y > from && from % 4 == 3) return 0;
        return !state_[Index(x, y)].significant ? 0 : v_[Index(x, y)] < 0 ? -1 : 1;
    }
    int ZeroContext(int x, int y) const {
        const auto on = [&](int dx, int dy) { return Seen(x + dx, y + dy, y) != 0 ? 1 : 0; };
        int h = on(-1, 0) + on(1, 0), v = on(0, -1) + on(0, 1);
        const int d = on(-1, -1) + on(1, -1) + on(-1, 1) + on(1, 1);
        if (orientation_ == 3) {
            const int hv = h + v;
            if (d >= 3) return 8;
            if (d == 2) return hv >= 1 ? 7 : 6;
            return (d == 1 ? 3 : 0) + std::min(hv, 2);
        }
        if (orientation_ == 1) std::swap(h, v);
        if (h == 2) return 8;
        if (h == 1) return v >= 1 ? 7 : d >= 1 ? 6 : 5;
        return v > 0 ? 2 + v : std::min(d, 2);
    }
    void Put(int context, uint32_t bit) {
        if (raw_) bits_.Put(bit, 1);
        else mq_.Encode(contexts_[context], bit);
    }
    void PutSign(int x, int y) {
        const auto one = [](int v) { return std::max(-1, std::min(1, v)); };
        int h = one(Seen(x - 1, y, y) + Seen(x + 1, y, y)), v = one(Seen(x, y - 1, y) + Seen(x, y + 1, y));
        const uint32_t negative = v_[Index(x, y)] < 0 ? 1 : 0;
        const bool turned = h < 0 || (h == 0 && v < 0);
        if (turned) h = -h, v = -v;
        Put(h == 0 ? 9 + v : 12 + v, raw_ ? negative : negative ^ (turned ? 1 : 0));
        state_[Index(x, y)].significant = true;
    }
    void Pass(int kind, int plane) {
        for (int top = 0; top < h_; top += 4) {
            for (int x = 0; x < w_; x++) Column(kind, plane, x, top);
        }
        if (kind != 2) return;
        for (State& s : state_) s.visited = false;
        if (style_ & 32) {
            for (const uint32_t bit : {1u, 0u, 1u, 0u}) Put(18, bit);
        }
    }
    void Column(int kind, int plane, int x, int top) {
        const auto bit = [&](int y) { return static_cast<uint32_t>(std::abs(v_[Index(x, y)])) >> plane & 1u; };
        int y = top;
        const int end = std::min(h_, top + 4);
        if (kind == 2 && end - top == 4) {
            bool run = true;
            for (int i = top; i < end; i++) {
                const State& s = state_[Index(x, i)];
                run = run && !s.significant && !s.visited && ZeroContext(x, i) == 0;
            }
            if (run) {
                while (y < end && !bit(y)) y++;
                Put(17, y < end ? 1 : 0);
                if (y == end) return;
                Put(18, static_cast<uint32_t>(y - top) >> 1);
                Put(18, static_cast<uint32_t>(y - top) & 1);
                PutSign(x, y++);
            }
        }
        for (; y < end; y++) {
            State& s = state_[Index(x, y)];
            const int context = ZeroContext(x, y);
            if (kind == 1) {
                if (!s.significant || s.visited) continue;
                Put(s.refined ? 16 : context != 0 ? 15 : 14, bit(y));
                s.refined = true;
            } else if (!s.significant && !s.visited && (kind == 2 || context != 0)) {
                Put(context, bit(y));
                if (bit(y)) PutSign(x, y);
                s.visited = kind == 0;
            }
        }
    }

    int w_, h_, orientation_, style_;
    const std::vector<int32_t>& v_;
    std::vector<State> state_;
    uint8_t contexts_[19];
    jbig2test::MqEncoder mq_;
    Bits bits_;
    bool raw_ = false;
};

// ---------------------------------------------------------------- a tile's component

struct Block {
    Samples samples;
    int zeroPlanes = 0;
    std::vector<Part> parts;
    std::vector<int> passes;  // coded up to the end of each layer
    int length = 3;           // Lblock
    int first = 1 << 20;      // the first layer that has any
};

struct Precinct {
    struct Band {
        std::vector<Block> blocks;
        std::vector<TagTree> trees;  // inclusion, zero bit-planes
    };
    std::vector<Band> bands;
    int next = 0;  // layer
};

struct Level {  // a resolution
    int x0, y0, x1, y1, px, py, wide, high;
    std::vector<Precinct> precincts;
};

struct TileComponent {
    std::vector<Level> resolutions;
    std::vector<Samples> halvings;  // the lowest band after each
};

// F.4.8, one line in place, `at` the coordinate of its first sample: high-pass samples stay at odd coordinates.
inline void Forward(std::vector<int32_t>& line, int at) {
    const int n = static_cast<int>(line.size());
    if (n == 1) {
        if (at & 1) line[0] *= 2;
        return;
    }
    const auto get = [&](int i) { return line[static_cast<size_t>(i < 0 ? -i : i >= n ? 2 * (n - 1) - i : i)]; };
    for (int i = at & 1 ? 0 : 1; i < n; i += 2) line[static_cast<size_t>(i)] -= (get(i - 1) + get(i + 1)) >> 1;
    for (int i = at & 1; i < n; i += 2) line[static_cast<size_t>(i)] += (get(i - 1) + get(i + 1) + 2) >> 2;
}

inline int Exponent(const CodedComponent& c, bool colours, int band) {
    return c.precision + (colours ? 1 : 0) + (band == 0 ? 0 : (band - 1) % 3 == 2 ? 2 : 1);
}

inline TileComponent Encode(Samples picture, const CodedComponent& component, const Coding& coding, bool colours,
                            int layers) {
    TileComponent out;
    std::vector<std::vector<Samples>> bands(static_cast<size_t>(coding.levels) + 1);
    out.halvings.push_back(picture);
    for (int level = 1; level <= coding.levels; level++) {
        std::vector<int32_t> line;
        for (int x = picture.x0; x < picture.x1 && picture.y1 > picture.y0; x++) {
            line.clear();
            for (int y = picture.y0; y < picture.y1; y++) line.push_back(picture.At(x, y));
            Forward(line, picture.y0);
            for (int y = picture.y0; y < picture.y1; y++) picture.At(x, y) = line[static_cast<size_t>(y - picture.y0)];
        }
        for (int y = picture.y0; y < picture.y1 && picture.x1 > picture.x0; y++) {
            line.clear();
            for (int x = picture.x0; x < picture.x1; x++) line.push_back(picture.At(x, y));
            Forward(line, picture.x0);
            for (int x = picture.x0; x < picture.x1; x++) picture.At(x, y) = line[static_cast<size_t>(x - picture.x0)];
        }
        Samples quarter[4];
        for (int k = 0; k < 4; k++) {
            const int ox = k & 1, oy = k >> 1;
            quarter[k].Size(Ceil(picture.x0 - ox, 2), Ceil(picture.y0 - oy, 2), Ceil(picture.x1 - ox, 2),
                            Ceil(picture.y1 - oy, 2));
            for (int y = quarter[k].y0; y < quarter[k].y1; y++) {
                for (int x = quarter[k].x0; x < quarter[k].x1; x++) {
                    quarter[k].At(x, y) = picture.At(2 * x + ox, 2 * y + oy);
                }
            }
        }
        bands[static_cast<size_t>(coding.levels - level) + 1] = {quarter[1], quarter[2], quarter[3]};
        picture = quarter[0];
        out.halvings.push_back(picture);
    }
    bands[0] = {picture};
    for (int r = 0; r <= coding.levels; r++) {
        const Samples& whole = out.halvings[static_cast<size_t>(coding.levels - r)];
        Level level{whole.x0, whole.y0, whole.x1, whole.y1, 15, 15, 0, 0, {}};
        if (!coding.precincts.empty()) std::tie(level.px, level.py) = coding.precincts[static_cast<size_t>(r)];
        if (level.x1 > level.x0) level.wide = CeilShift(level.x1, level.px) - (level.x0 >> level.px);
        if (level.y1 > level.y0) level.high = CeilShift(level.y1, level.py) - (level.y0 >> level.py);
        const int half = r > 0 ? 1 : 0;
        const int bw = std::min(coding.blockWidth, level.px - half), bh = std::min(coding.blockHeight, level.py - half);
        for (int p = 0; p < level.wide * level.high; p++) {
            const int left = ((level.x0 >> level.px) + p % level.wide) << (level.px - half);
            const int top = ((level.y0 >> level.py) + p / level.wide) << (level.py - half);
            Precinct precinct;
            for (size_t b = 0; b < bands[static_cast<size_t>(r)].size(); b++) {
                Samples& band = bands[static_cast<size_t>(r)][b];
                const int x0 = std::max(band.x0, left), x1 = std::min(band.x1, left + (1 << (level.px - half)));
                const int y0 = std::max(band.y0, top), y1 = std::min(band.y1, top + (1 << (level.py - half)));
                Precinct::Band part;
                const int number = r == 0 ? 0 : 3 * (r - 1) + static_cast<int>(b) + 1;
                const int bits = coding.guard + Exponent(component, colours, number) - 1 + coding.region;
                std::vector<int> firsts, zeros;
                const bool any = x1 > x0 && y1 > y0;
                for (int j = y0 >> bh; any && j < CeilShift(y1, bh); j++) {
                    for (int i = x0 >> bw; i < CeilShift(x1, bw); i++) {
                        Block block;
                        block.samples.Size(std::max(x0, i << bw), std::max(y0, j << bh), std::min(x1, (i + 1) << bw),
                                           std::min(y1, (j + 1) << bh));
                        int most = 0;
                        for (int y = block.samples.y0; y < block.samples.y1; y++) {
                            for (int x = block.samples.x0; x < block.samples.x1; x++) {
                                const int32_t v = band.At(x, y) * ((x + y) % 3 == 0 ? 1 << coding.region : 1);
                                block.samples.At(x, y) = v;
                                most = std::max(most, std::abs(v));
                            }
                        }
                        int planes = 0;
                        while (most >> planes != 0) planes++;
                        if (planes > bits) std::abort();  // more guard bits, please
                        block.zeroPlanes = bits - planes;
                        block.parts = BlockCoder(block.samples.Width(), block.samples.y1 - block.samples.y0,
                                                 r == 0 ? 0 : static_cast<int>(b) + 1, coding.style, block.samples.v)
                                          .Code(planes);
                        const int passes = planes == 0 ? 0 : 3 * planes - 2;
                        for (int l = 0, done = 0; l < layers; l++) {
                            if (l + 1 == layers) done = passes;
                            else if (Any(3) != 0) {
                                done += static_cast<int>(Any(static_cast<uint32_t>(passes - done) + 1));
                            }
                            block.passes.push_back(done);
                            if (done > 0) block.first = std::min(block.first, l);
                        }
                        firsts.push_back(block.first);
                        zeros.push_back(block.zeroPlanes);
                        part.blocks.push_back(std::move(block));
                    }
                }
                if (any) {
                    const int wide = CeilShift(x1, bw) - (x0 >> bw);
                    part.trees = {TagTree(wide, firsts), TagTree(wide, zeros)};
                }
                precinct.bands.push_back(std::move(part));
            }
            level.precincts.push_back(std::move(precinct));
        }
        out.resolutions.push_back(std::move(level));
    }
    return out;
}

// ---------------------------------------------------------------- packets

struct Packet {
    std::string header, body;
};

inline int Log2(uint32_t v) {
    int n = 0;
    while (v >>= 1) n++;
    return n;
}

inline Packet Write(Precinct& precinct, int layer) {
    Packet out;
    Bits bits;
    bool any = false;
    for (const Precinct::Band& band : precinct.bands) {
        for (const Block& b : band.blocks) {
            any = any || b.passes[size_t(layer)] > (layer ? b.passes[size_t(layer) - 1] : 0);
        }
    }
    bits.Put(any ? 1 : 0, 1);
    for (Precinct::Band& band : precinct.bands) {
        for (size_t i = 0; any && i < band.blocks.size(); i++) {
            Block& block = band.blocks[i];
            const int from = layer > 0 ? block.passes[static_cast<size_t>(layer) - 1] : 0;
            const int to = block.passes[static_cast<size_t>(layer)];
            if (block.first >= layer) band.trees[0].Put(bits, i, layer + 1);
            else bits.Put(to > from ? 1 : 0, 1);
            if (to == from) continue;
            if (block.first == layer) band.trees[1].Put(bits, i, block.zeroPlanes + 1);
            const uint32_t n = static_cast<uint32_t>(to - from);
            if (n == 1) bits.Put(0, 1);
            else if (n == 2) bits.Put(2, 2);
            else if (n <= 5) bits.Put(3 << 2 | (n - 3), 4);
            else if (n <= 36) bits.Put(15 << 5 | (n - 6), 9);
            else bits.Put(511 << 7 | (n - 37), 16);
            // The passes of each codeword segment and bytes of it: all that are left with its last pass, else some.
            struct Piece {
                uint32_t passes;
                size_t bytes;
            };
            std::vector<Piece> pieces;
            int grown = 0, at = 0;
            for (Part& part : block.parts) {
                const int begin = std::max(at, from), end = std::min(at + part.passes, to);
                at += part.passes;
                if (begin >= end) continue;
                const size_t bytes = end == at ? part.data.size() : Any(static_cast<uint32_t>(part.data.size()) + 1);
                out.body += part.data.substr(0, bytes);
                part.data.erase(0, bytes);
                pieces.push_back({static_cast<uint32_t>(end - begin), bytes});
                const int needed = bytes == 0 ? 0 : Log2(static_cast<uint32_t>(bytes)) + 1;
                grown = std::max(grown, needed - Log2(pieces.back().passes) - block.length);
            }
            for (int k = 0; k < grown; k++) bits.Put(1, 1);
            bits.Put(0, 1);
            block.length += grown;
            for (const Piece& p : pieces) bits.Put(static_cast<uint32_t>(p.bytes), block.length + Log2(p.passes));
        }
    }
    out.header = bits.Finish(true);
    return out;
}

// B.12: the packets of a tile in the order of its changes, each layer of a precinct once.
inline std::vector<Packet> Order(std::vector<TileComponent>& tile, const Options& o, int tx0, int ty0, int tx1,
                                 int ty1) {
    std::vector<Packet> out;
    std::vector<Change> changes = o.changes;
    if (changes.empty()) changes.push_back({0, 0, o.layers, 33, static_cast<int>(tile.size()), o.order});
    for (const Change& change : changes) {
        const int components = std::min(change.endComponent, static_cast<int>(tile.size()));
        const auto packet = [&](int c, int r, size_t p, int layer) {
            Precinct& precinct = tile[size_t(c)].resolutions[size_t(r)].precincts[p];
            if (precinct.next != layer) return;
            out.push_back(Write(precinct, layer));
            precinct.next++;
        };
        const auto has = [&](int c, int r) { return r < static_cast<int>(tile[size_t(c)].resolutions.size()); };
        const auto precincts = [&](int c, int r, int layer) {
            if (!has(c, r)) return;
            for (size_t p = 0; p < tile[size_t(c)].resolutions[size_t(r)].precincts.size(); p++) packet(c, r, p, layer);
        };
        // The precinct of (c, r) whose corner is at (x, y), all its layers.
        const auto at = [&](int c, int r, int x, int y) {
            if (!has(c, r)) return;
            const Level& level = tile[size_t(c)].resolutions[size_t(r)];
            if (level.precincts.empty()) return;
            const CodedComponent& sub = o.components[size_t(c)];
            const int down = static_cast<int>(tile[size_t(c)].resolutions.size()) - 1 - r;
            const auto begins = [&](int64_t v, int64_t first, int by, int64_t low, int p) {
                return v % (int64_t(by) << (p + down)) == 0 || (v == first && low % (int64_t(1) << p) != 0);
            };
            if (!begins(y, ty0, sub.dy, level.y0, level.py) || !begins(x, tx0, sub.dx, level.x0, level.px)) return;
            const int column = (Ceil(x, sub.dx << down) >> level.px) - (level.x0 >> level.px);
            const int row = (Ceil(y, sub.dy << down) >> level.py) - (level.y0 >> level.py);
            for (int l = 0; l < change.layers; l++) packet(c, r, static_cast<size_t>(row * level.wide + column), l);
        };
        const auto positions = [&](const auto& one) {
            for (int y = ty0; y < ty1; y++) {
                for (int x = tx0; x < tx1; x++) one(x, y);
            }
        };
        const int r0 = change.firstResolution, r1 = std::min(change.endResolution, 33), c0 = change.firstComponent;
        switch (change.order) {
        case 0:
            for (int l = 0; l < change.layers; l++)
                for (int r = r0; r < r1; r++)
                    for (int c = c0; c < components; c++) precincts(c, r, l);
            break;
        case 1:
            for (int r = r0; r < r1; r++)
                for (int l = 0; l < change.layers; l++)
                    for (int c = c0; c < components; c++) precincts(c, r, l);
            break;
        case 2:
            for (int r = r0; r < r1; r++)
                positions([&](int x, int y) {
                    for (int c = c0; c < components; c++) at(c, r, x, y);
                });
            break;
        case 3:
            positions([&](int x, int y) {
                for (int c = c0; c < components; c++)
                    for (int r = r0; r < r1; r++) at(c, r, x, y);
            });
            break;
        default:
            for (int c = c0; c < components; c++)
                positions([&](int x, int y) {
                    for (int r = r0; r < r1; r++) at(c, r, x, y);
                });
        }
    }
    return out;
}

// ---------------------------------------------------------------- the codestream

// COD, COC, QCD, QCC and RGN: the first component's for all, and those of the others that differ. A tile's regions
// are said even where there are none, against the main header's.
inline std::string Styles(const Options& o, const std::vector<Coding>& codings, bool tile) {
    const auto style = [](const Coding& c) {
        std::string s{static_cast<char>(c.levels), static_cast<char>(c.blockWidth - 2),
                      static_cast<char>(c.blockHeight - 2), static_cast<char>(c.style), 1};
        for (const auto& [x, y] : c.precincts) s += static_cast<char>(y << 4 | x);
        return s;
    };
    const auto steps = [&](size_t c) {
        std::string s(1, static_cast<char>(codings[c].guard << 5));
        for (int b = 0; b <= 3 * codings[c].levels; b++) {
            s += static_cast<char>(Exponent(o.components[c], o.colours && c < 3, b) << 3);
        }
        return s;
    };
    const auto own = [](const Coding& c) { return static_cast<char>(c.precincts.empty() ? 0 : 1); };
    std::string out = Marked(0xFF52, std::string{static_cast<char>(own(codings[0]) | (o.sop ? 2 : 0) | (o.eph ? 4 : 0)),
                                                 static_cast<char>(o.order)} +
                                         Number(static_cast<uint32_t>(o.layers), 2) +
                                         static_cast<char>(o.colours ? 1 : 0) + style(codings[0])) +
                      Marked(0xFF5C, steps(0));
    for (size_t c = 0; c < codings.size(); c++) {
        const std::string number(1, static_cast<char>(c));
        if (style(codings[c]) != style(codings[0])) out += Marked(0xFF53, number + own(codings[c]) + style(codings[c]));
        if (steps(c) != steps(0)) out += Marked(0xFF5D, number + steps(c));
        if (codings[c].region != 0 || (tile && o.main[c].region != 0)) {
            out += Marked(0xFF5E, number + std::string{0, static_cast<char>(codings[c].region)});
        }
    }
    return out;
}

inline std::string Changes(const std::vector<Change>& changes) {
    std::string body;
    for (const Change& c : changes) {
        body += std::string{static_cast<char>(c.firstResolution), static_cast<char>(c.firstComponent)} +
                Number(static_cast<uint32_t>(c.layers), 2) +
                std::string{static_cast<char>(c.endResolution), static_cast<char>(c.endComponent),
                            static_cast<char>(c.order)};
    }
    return changes.empty() ? body : Marked(0xFF5F, body);
}

// Packed headers in two segments, the second one first: their numbers say the order.
inline std::string Packed(uint32_t marker, const std::string& headers, int first) {
    const size_t half = Any(static_cast<uint32_t>(headers.size()) + 1);
    return Marked(marker, Number(static_cast<uint32_t>(first + 1), 1) + headers.substr(half)) +
           Marked(marker, Number(static_cast<uint32_t>(first), 1) + headers.substr(0, half));
}

// `sample(x, y, c)`: component c's at its own coordinates, within its range.
template <class Sample>
Coded Encode(const Options& o, Sample sample) {
    Coded out;
    const size_t n = o.components.size();
    int least = 32;
    for (const Coding& c : o.main) least = std::min(least, c.levels);
    const int across = Ceil(o.x1 - o.tileX0, o.tileWidth), down = Ceil(o.y1 - o.tileY0, o.tileHeight);
    for (size_t t = 0; t < o.tiles.size() && t < static_cast<size_t>(across * down); t++) {
        for (const Coding& c : o.tiles[t]) least = std::min(least, c.levels);
    }
    out.pictures.resize(static_cast<size_t>(least) + 1, std::vector<Samples>(n));
    for (int a = 0; a <= least; a++) {
        for (size_t c = 0; c < n; c++) {
            const CodedComponent& s = o.components[c];
            out.pictures[size_t(a)][c].Size(CeilShift(Ceil(o.x0, s.dx), a), CeilShift(Ceil(o.y0, s.dy), a),
                                            CeilShift(Ceil(o.x1, s.dx), a), CeilShift(Ceil(o.y1, s.dy), a));
        }
    }

    std::string size = Number(0, 2);
    for (const int v : {o.x1, o.y1, o.x0, o.y0, o.tileWidth, o.tileHeight, o.tileX0, o.tileY0}) {
        size += Number(static_cast<uint32_t>(v), 4);
    }
    size += Number(static_cast<uint32_t>(n), 2);
    for (const CodedComponent& c : o.components) {
        size += std::string{static_cast<char>((c.precision - 1) | (c.isSigned ? 128 : 0)), static_cast<char>(c.dx),
                            static_cast<char>(c.dy)};
    }
    out.data = Number(0xFF4F, 2) + Marked(0xFF51, size) + Styles(o, o.main, false);
    if (!o.changesInTiles) out.data += Changes(o.changes);

    struct TilePart {
        std::string head, headers, body;
    };
    std::vector<std::vector<TilePart>> tiles;
    for (int t = 0; t < across * down; t++) {
        const int tx0 = std::max(o.x0, o.tileX0 + t % across * o.tileWidth);
        const int ty0 = std::max(o.y0, o.tileY0 + t / across * o.tileHeight);
        const int tx1 = std::min(o.x1, o.tileX0 + (t % across + 1) * o.tileWidth);
        const int ty1 = std::min(o.y1, o.tileY0 + (t / across + 1) * o.tileHeight);
        const bool own = static_cast<size_t>(t) < o.tiles.size() && !o.tiles[size_t(t)].empty();
        const std::vector<Coding>& codings = own ? o.tiles[size_t(t)] : o.main;
        std::vector<Samples> pictures(n);
        for (size_t c = 0; c < n; c++) {
            const CodedComponent& s = o.components[c];
            pictures[c].Size(Ceil(tx0, s.dx), Ceil(ty0, s.dy), Ceil(tx1, s.dx), Ceil(ty1, s.dy));
            for (int y = pictures[c].y0; y < pictures[c].y1; y++) {
                for (int x = pictures[c].x0; x < pictures[c].x1; x++) {
                    pictures[c].At(x, y) = sample(x, y, static_cast<int>(c)) -
                                           (s.isSigned ? 0 : 1 << (s.precision - 1));
                }
            }
        }
        for (size_t i = 0; o.colours && i < pictures[0].v.size(); i++) {  // G.2.1
            const int32_t r = pictures[0].v[i], g = pictures[1].v[i], b = pictures[2].v[i];
            pictures[0].v[i] = (r + 2 * g + b) >> 2;
            pictures[1].v[i] = b - g;
            pictures[2].v[i] = r - g;
        }
        std::vector<TileComponent> coded;
        for (size_t c = 0; c < n; c++) {
            coded.push_back(Encode(pictures[c], o.components[c], codings[c], o.colours && c < 3, o.layers));
        }
        for (int a = 0; a <= least; a++) {
            std::vector<Samples> low;
            for (size_t c = 0; c < n; c++) low.push_back(coded[c].halvings[size_t(a)]);
            for (size_t i = 0; o.colours && i < low[0].v.size(); i++) {
                const int32_t y = low[0].v[i], u = low[1].v[i], v = low[2].v[i], g = y - ((u + v) >> 2);
                low[0].v[i] = v + g;
                low[1].v[i] = g;
                low[2].v[i] = u + g;
            }
            for (size_t c = 0; c < n; c++) {
                const CodedComponent& s = o.components[c];
                const int32_t half = 1 << (s.precision - 1), base = s.isSigned ? 0 : half;
                for (int y = low[c].y0; y < low[c].y1; y++) {
                    for (int x = low[c].x0; x < low[c].x1; x++) {
                        out.pictures[size_t(a)][c].At(x, y) = std::max(-half, std::min(half - 1, low[c].At(x, y))) +
                                                              base;
                    }
                }
            }
        }
        const std::vector<Packet> packets = Order(coded, o, tx0, ty0, tx1, ty1);
        const size_t parts = 1 + Any(static_cast<uint32_t>(o.parts));
        std::vector<TilePart> written(parts);
        if (own) written[0].head += Styles(o, codings, true);
        // Only the first tile-part's count.
        std::vector<Coding> others = codings;
        for (Coding& c : others) c.guard++, c.blockWidth = 4;
        for (size_t i = 1; i < parts; i++) written[i].head += Any(3) == 0 ? Styles(o, others, true) : std::string();
        if (o.changesInTiles) written[0].head += Changes(o.changes);
        for (size_t i = 0; i < packets.size(); i++) {
            TilePart& part = written[i * parts / packets.size()];
            // The marker is allowed, not demanded.
            if (o.sop && Any(4) != 0) part.body += Marked(0xFF91, Number(static_cast<uint32_t>(i & 0xFFFF), 2));
            std::string& headers = o.headers == Headers::Inside ? part.body : part.headers;
            headers += packets[i].header;
            if (o.eph) headers += Number(0xFF92, 2);
            part.body += packets[i].body;
        }
        for (size_t i = 0; i < parts && o.headers == Headers::Tile; i++) {
            // Numbered in each header anew, as A.7.5 says, or through all of the tile, as OpenJPEG wants it.
            written[i].head += Packed(0xFF61, written[i].headers, o.numberedAnew ? 0 : static_cast<int>(2 * i));
        }
        tiles.push_back(std::move(written));
    }
    // The tile-parts of all tiles in any order, those of one tile in theirs.
    std::string headers, body;
    std::vector<size_t> next(tiles.size(), 0);
    size_t left = 0;
    for (const auto& tile : tiles) left += tile.size();
    while (left > 0) {
        const size_t t = Any(static_cast<uint32_t>(tiles.size()));
        if (next[t] == tiles[t].size()) continue;
        const TilePart& part = tiles[t][next[t]];
        const size_t length = --left == 0 && o.openEnd ? 0 : 14 + part.head.size() + part.body.size();
        body += Marked(0xFF90, Number(static_cast<uint32_t>(t), 2) + Number(static_cast<uint32_t>(length), 4) +
                                   Number(static_cast<uint32_t>(next[t]), 1) +
                                   Number(static_cast<uint32_t>(tiles[t].size()), 1)) +
                part.head + Number(0xFF93, 2) + part.body;
        headers += Number(static_cast<uint32_t>(part.headers.size()), 4) + part.headers;
        next[t]++;
    }
    if (o.headers == Headers::Main) out.data += Packed(0xFF60, headers, 0);
    out.data += body + Number(0xFFD9, 2);
    return out;
}

// Any of what an encoder may choose, small.
inline Options RandomOptions() {
    const auto from = [](int low, int high) {
        return low + static_cast<int>(Any(static_cast<uint32_t>(high - low + 1)));
    };
    const auto coding = [&] {
        Coding c;
        c.levels = from(0, 5);
        c.blockWidth = from(2, 6);
        c.blockHeight = from(2, 6);
        c.style = static_cast<int>(Any(2) ? Any(64) : 0);
        for (int r = 0; Any(2) && r <= c.levels; r++) {
            c.precincts.push_back({from(r > 0 ? 1 : 0, 6), from(r > 0 ? 1 : 0, 6)});
        }
        if (static_cast<int>(c.precincts.size()) <= c.levels) c.precincts.clear();
        c.guard = from(3, 5);
        return c;
    };
    Options o;
    o.x0 = from(0, 1) * from(0, 20);
    o.y0 = from(0, 1) * from(0, 20);
    o.x1 = o.x0 + from(4, 70);
    o.y1 = o.y0 + from(4, 50);
    o.tileX0 = from(0, o.x0);
    o.tileY0 = from(0, o.y0);
    o.tileWidth = o.x0 - o.tileX0 + from(12, 80);
    o.tileHeight = o.y0 - o.tileY0 + from(12, 80);
    const int components = from(1, 4);
    o.colours = components >= 3 && Any(2);
    const int precision = from(1, 16);
    for (int c = 0; c < components; c++) {
        CodedComponent component;
        component.precision = precision;
        if (!o.colours || c == 3) {
            component = {from(1, 3), from(1, 3), from(1, 16), Any(2) == 1};
        }
        o.components.push_back(component);
    }
    const auto codings = [&] {
        std::vector<Coding> all;
        for (size_t c = 0; c < o.components.size(); c++) all.push_back(!all.empty() && Any(2) ? all[0] : coding());
        for (size_t c = 0; c < all.size(); c++) {
            // Just above every magnitude there is without it, while thirty bits hold both.
            const int bits = o.components[c].precision + (o.colours ? 1 : 0) + (all[c].levels > 0 ? 3 : 0);
            if (Any(4) == 0 && 2 * bits <= 30) all[c].region = bits;
        }
        return all;
    };
    o.main = codings();
    for (int t = 0; t < 4; t++) o.tiles.push_back(Any(3) == 0 ? codings() : std::vector<Coding>());
    o.layers = from(1, 4);
    o.order = from(0, 4);
    o.sop = Any(3) == 0;
    o.eph = Any(3) == 0;
    for (int i = from(0, 3); i > 0; i--) {
        const int r = from(0, 3), c = from(0, components - 1);
        o.changes.push_back({r, c, from(1, o.layers), from(r + 1, 6), from(c + 1, 4), from(0, 4)});
    }
    if (!o.changes.empty()) o.changes.push_back({0, 0, o.layers, 33, 4, from(0, 4)});
    o.changesInTiles = Any(2);
    o.headers = static_cast<Headers>(Any(3));
    o.parts = from(1, 4);
    o.openEnd = Any(2);
    o.numberedAnew = Any(2);
    return o;
}

} // namespace rgui::jpxtest
