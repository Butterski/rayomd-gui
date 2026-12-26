// SPDX-License-Identifier: Apache-2.0
// The JPX decoder's front end, from RayoPDF (Apache-2.0, same authors), src/image/jpx.cpp at commit 90736c6: the boxes
// of JP2 files (T.800 annex I), the channels a PDF reads, and their rows. The codestream is decoded by
// jpx_codestream.cpp.
#include "pdf/jpx.h"

#include "gfx/kernels.h"
#include "pdf/jpx_internal.h"
#include "pdf/room.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace rgui::pdf {
namespace jpx {
namespace {

// Where `v` of the reference grid lies on that of every `step`-th place of it, at 1/2^level.
inline uint32_t OnGrid(uint32_t v, uint32_t step, int level) {
    return CeilDivPow2(CeilDiv(v, step), static_cast<uint32_t>(level));
}

constexpr uint8_t kSignature[12] = {0, 0, 0, 12, 'j', 'P', ' ', ' ', 0x0D, 0x0A, 0x87, 0x0A};
constexpr int kMaxPaletteEntries = 1024;
// Bytes of a plane set between two looks at the work.
constexpr size_t kPaidFill = size_t(1) << 18;
// What an entry of a channel's table costs.
constexpr uint64_t kTableUnits = 4;
constexpr int kMaxPaletteColumns = 256;

struct MapEntry {
    uint16_t component;
    uint8_t type;  // 0 direct, 1 palette
    uint8_t column;
};

struct ChannelDefinition {
    uint16_t channel;
    uint16_t type;         // 0 colour, 1 opacity, 2 premultiplied opacity
    uint16_t association;  // 0 the whole image, 1.. a colour, 65535 none
};

struct Jp2 {
    size_t codestream = 0;
    size_t codestreamSize = 0;
    bool hasColour = false;
    uint8_t method = 0;
    uint32_t enumerated = 0;
    size_t iccOffset = 0;
    size_t iccSize = 0;
    int paletteEntries = 0;
    int paletteColumns = 0;
    int paletteBits[kMaxPaletteColumns] = {};
    bool paletteSigned[kMaxPaletteColumns] = {};
    std::vector<int32_t> palette;  // entries x columns
    std::vector<MapEntry> map;
    std::vector<ChannelDefinition> definitions;
};

// A box at `pos` (I.4): its type, body and the position after it; boxes end at `end`.
bool NextBox(const uint8_t* data, size_t pos, size_t end, uint32_t& type, size_t& body, size_t& bodyEnd) {
    if (pos + 8 > end) return false;
    uint64_t length = Be32(data + pos);
    type = Be32(data + pos + 4);
    size_t header = 8;
    if (length == 1) {
        if (pos + 16 > end) return false;
        length = (uint64_t(Be32(data + pos + 8)) << 32) | Be32(data + pos + 12);
        header = 16;
    } else if (length == 0) {
        length = end - pos;
    }
    if (length < header) return false;
    body = pos + header;
    bodyEnd = length > end - pos ? end : pos + static_cast<size_t>(length);  // cut at the data's end
    return true;
}

constexpr uint32_t BoxType(const char (&t)[5]) {
    return (uint32_t(uint8_t(t[0])) << 24) | (uint32_t(uint8_t(t[1])) << 16) | (uint32_t(uint8_t(t[2])) << 8) |
           uint8_t(t[3]);
}

// What a box costs beside what it holds, and a number that it holds.
constexpr uint64_t kBoxUnits = 100, kEntryUnits = 8;

// The boxes from `pos` on, as far as the work goes.
void ReadHeaderBox(const uint8_t* data, size_t pos, size_t end, Jp2& jp2, PageWork& work) {
    while (pos < end && work.Decode(kBoxUnits)) {
        uint32_t type = 0;
        size_t body = 0, bodyEnd = 0;
        if (!NextBox(data, pos, end, type, body, bodyEnd)) break;
        const uint8_t* p = data + body;
        const size_t n = bodyEnd - body;
        if (type == BoxType("colr") && !jp2.hasColour && n >= 3) {
            // Only the first colour specification counts (I.5.3.3).
            jp2.method = p[0];
            if (jp2.method == 1 && n >= 7) {
                jp2.hasColour = true;
                jp2.enumerated = Be32(p + 3);
            } else if ((jp2.method == 2 || jp2.method == 3) && n > 3) {
                jp2.hasColour = true;
                jp2.iccOffset = body + 3;
                jp2.iccSize = n - 3;
            }
        } else if (type == BoxType("pclr") && n >= 3 && jp2.paletteColumns == 0) {
            const int entries = static_cast<int>(Be16(p));
            const int columns = p[2];
            if (entries < 1 || entries > kMaxPaletteEntries || columns < 1 || n < 3 + size_t(columns)) {
                pos = bodyEnd;
                continue;
            }
            if (!work.Decode(kEntryUnits * columns)) return;
            size_t rowBytes = 0;
            bool ok = true;
            for (int j = 0; j < columns; j++) {
                jp2.paletteBits[j] = (p[3 + j] & 0x7F) + 1;
                jp2.paletteSigned[j] = (p[3 + j] & 0x80) != 0;
                if (jp2.paletteBits[j] > kMaxPrecision) ok = false;
                rowBytes += size_t(jp2.paletteBits[j] + 7) / 8;
            }
            if (!ok || n < 3 + size_t(columns) + rowBytes * entries) {
                pos = bodyEnd;
                continue;
            }
            jp2.palette.resize(size_t(entries) * columns);
            const uint8_t* q = p + 3 + columns;
            for (int i = 0; i < entries; i++) {
                if (!work.Decode(kEntryUnits * columns)) return;
                for (int j = 0; j < columns; j++) {
                    const int bytes = (jp2.paletteBits[j] + 7) / 8;
                    uint32_t v = 0;
                    for (int k = 0; k < bytes; k++) v = (v << 8) | *q++;
                    int32_t value = static_cast<int32_t>(v & ((uint32_t(1) << jp2.paletteBits[j]) - 1));
                    if (jp2.paletteSigned[j] && (value >> (jp2.paletteBits[j] - 1))) {
                        value -= int32_t(1) << jp2.paletteBits[j];
                    }
                    jp2.palette[size_t(i) * columns + j] = value;
                }
            }
            jp2.paletteEntries = entries;
            jp2.paletteColumns = columns;
        } else if (type == BoxType("cmap") && jp2.map.empty()) {
            for (size_t i = 0; i + 4 <= n && jp2.map.size() < 1024; i += 4) {
                jp2.map.push_back(MapEntry{static_cast<uint16_t>(Be16(p + i)), p[i + 2], p[i + 3]});
            }
        } else if (type == BoxType("cdef") && jp2.definitions.empty() && n >= 2) {
            const size_t count = Be16(p);
            if (!work.Decode(kEntryUnits * count)) return;
            for (size_t i = 0; i < count && 2 + 6 * i + 6 <= n; i++) {
                const uint8_t* e = p + 2 + 6 * i;
                jp2.definitions.push_back(ChannelDefinition{static_cast<uint16_t>(Be16(e)),
                                                            static_cast<uint16_t>(Be16(e + 2)),
                                                            static_cast<uint16_t>(Be16(e + 4))});
            }
        }
        pos = bodyEnd;
    }
}

// Finds the codestream: a JP2/JPX file's first contiguous codestream box, or the data itself.
Result ReadContainer(const uint8_t* data, size_t size, Jp2& jp2, PageWork& work) {
    if (size >= 12 && std::memcmp(data, kSignature, 12) == 0) {
        size_t pos = 12;
        bool header = false;
        while (pos < size) {
            if (!work.Decode(kBoxUnits)) return Result::Stopped;
            uint32_t type = 0;
            size_t body = 0, bodyEnd = 0;
            if (!NextBox(data, pos, size, type, body, bodyEnd)) break;
            if (type == BoxType("jp2h") && !header) {
                header = true;
                ReadHeaderBox(data, body, bodyEnd, jp2, work);
            } else if (type == BoxType("jp2c")) {
                jp2.codestream = body;
                jp2.codestreamSize = bodyEnd - body;
                break;
            } else if (header && (type == BoxType("colr") || type == BoxType("pclr") || type == BoxType("cmap") ||
                                  type == BoxType("cdef"))) {
                // A header box misplaced after the header box: read anyway, as OpenJPEG does.
                ReadHeaderBox(data, pos, bodyEnd, jp2, work);
            }
            pos = bodyEnd;
        }
        if (jp2.codestreamSize == 0) return Result::Corrupt;
        if (jp2.paletteColumns == 0 || jp2.map.empty()) {
            jp2.paletteColumns = 0;
            jp2.map.clear();
        }
        return Result::Ok;
    }
    if (size >= 4 && Be16(data) == 0xFF4F && Be16(data + 2) == 0xFF51) {
        jp2.codestream = 0;
        jp2.codestreamSize = size;
        return Result::Ok;
    }
    return Result::Corrupt;
}

// The colour channels the colour specification has (0: unknown).
int ColourChannelsOf(const uint8_t* data, const Jp2& jp2) {
    if (!jp2.hasColour) return 0;
    if (jp2.method != 1) {
        if (jp2.iccSize < 20) return 0;
        const uint32_t space = Be32(data + jp2.iccOffset + 16);
        if (space == BoxType("GRAY")) return 1;
        if (space == BoxType("CMYK")) return 4;
        if (space == BoxType("RGB ") || space == BoxType("Lab ") || space == BoxType("XYZ ") ||
            space == BoxType("YCbr")) {
            return 3;
        }
        return 0;
    }
    switch (jp2.enumerated) {
    case 0:
    case 15:
    case 17: return 1;
    case 12:
    case 13: return 4;
    case 1:
    case 3:
    case 4:
    case 9:
    case 11:
    case 14:
    case 16:
    case 18:
    case 19:
    case 20:
    case 21:
    case 22:
    case 23:
    case 24: return 3;
    default: return 0;
    }
}

// ---------------------------------------------------------------------------- channel mapping

// One output channel: a component, through a palette column or directly.
struct Channel {
    int component = 0;
    int column = -1;  // palette column, -1 direct
    int precision = 8;
    bool isSigned = false;
};

struct Mapping {
    std::vector<Channel> channels;  // colour channels, then the opacity channel when kept
    int colourChannels = 0;
    bool opacity = false;
    bool premultiplied = false;
    bool sycc = false;  // the three colour channels are sYCC
};

Result BuildMapping(const uint8_t* data, const Jp2& jp2, const CodestreamInfo& cs, const JpxUse& use, Mapping& m) {
    // The channels after the palette (I.5.3.4, I.5.3.5).
    std::vector<Channel> all;
    const int components = static_cast<int>(cs.components.size());
    const bool palette = jp2.paletteColumns > 0 && !use.indexed;
    if (palette) {
        // One mapping per palette column, checked as OpenJPEG checks them; a single component
        // whose mapping leaves a column unused gets every column mapped in order (OpenJPEG's
        // repair of a common broken component mapping box).
        const int columns = jp2.paletteColumns;
        if (static_cast<int>(jp2.map.size()) < columns) return Result::Corrupt;
        std::vector<MapEntry> map(jp2.map.begin(), jp2.map.begin() + columns);
        std::vector<uint8_t> used(size_t(columns), 0);
        for (int i = 0; i < columns; i++) {
            const MapEntry& e = map[size_t(i)];
            if (e.component >= components || e.type > 1 || e.column >= columns) return Result::Corrupt;
            if (e.type == 1 && (used[e.column] || e.column != i)) return Result::Corrupt;
            if (e.type == 0 && e.column != 0) return Result::Corrupt;
            used[e.column] = 1;
        }
        for (int i = 0; i < columns; i++) {
            if (!used[size_t(i)] && map[size_t(i)].type != 0) return Result::Corrupt;
        }
        if (components == 1 && std::find(used.begin(), used.end(), 0) != used.end()) {
            for (int i = 0; i < columns; i++) map[size_t(i)] = MapEntry{0, 1, static_cast<uint8_t>(i)};
        }
        for (const MapEntry& e : map) {
            Channel ch;
            ch.component = e.component;
            if (e.type == 1) {
                ch.column = e.column;
                ch.precision = jp2.paletteBits[e.column];
                ch.isSigned = jp2.paletteSigned[e.column];
            } else {
                ch.precision = cs.components[e.component].precision;
                ch.isSigned = cs.components[e.component].isSigned;
            }
            all.push_back(ch);
        }
    } else {
        for (int c = 0; c < components; c++) {
            Channel ch;
            ch.component = c;
            ch.precision = cs.components[c].precision;
            ch.isSigned = cs.components[c].isSigned;
            all.push_back(ch);
        }
    }
    const int count = static_cast<int>(all.size());
    int wanted = ColourChannelsOf(data, jp2);
    if (palette || use.indexed) {
        // A palette's colour space describes its outputs; indices stay one channel.
        if (use.indexed && jp2.paletteColumns > 0) wanted = 0;
    }
    if (wanted == 0 || wanted > count) wanted = count;
    // Channel definitions (I.5.3.6): colour channels by association, one opacity channel.
    std::vector<int> colour;
    int opacity = -1;
    bool premultiplied = false;
    if (!jp2.definitions.empty()) {
        std::vector<int> slot(size_t(count), -1);
        for (const ChannelDefinition& d : jp2.definitions) {
            if (d.channel >= count) continue;
            if (d.type == 0 && d.association >= 1 && d.association <= count) slot[d.association - 1] = d.channel;
            else if ((d.type == 1 || d.type == 2) && opacity < 0) {
                opacity = d.channel;
                premultiplied = d.type == 2;
            }
        }
        for (int k = 0; k < count && slot[size_t(k)] >= 0; k++) colour.push_back(slot[size_t(k)]);
        if (colour.empty()) {
            for (int k = 0; k < count; k++) {
                if (k != opacity) colour.push_back(k);
            }
        }
        if (use.components > 0 && static_cast<int>(colour.size()) > use.components) {
            colour.resize(size_t(use.components));
        }
    } else {
        if (use.components > 0) wanted = std::min(use.components, count);
        else if (!jp2.hasColour && use.opacity != 0 && (count == 2 || count == 4)) wanted = count - 1;
        for (int k = 0; k < wanted; k++) colour.push_back(k);
        if (use.opacity != 0 && wanted < count) opacity = wanted;
    }
    m = Mapping();
    for (int k : colour) m.channels.push_back(all[size_t(k)]);
    m.colourChannels = static_cast<int>(m.channels.size());
    if (use.opacity != 0 && opacity >= 0) {
        m.channels.push_back(all[size_t(opacity)]);
        m.opacity = true;
        m.premultiplied = premultiplied;
    }
    // sYCC: enumerated 18, or (as opj_decompress guesses) three components with subsampled chroma.
    if (!palette && m.colourChannels == 3 && m.channels[0].component == 0 && m.channels[1].component == 1 &&
        m.channels[2].component == 2) {
        const bool guessed = components == 3 && cs.components[0].dx == cs.components[0].dy && cs.components[1].dx != 1;
        m.sycc = (jp2.hasColour && jp2.method == 1 && jp2.enumerated == 18) || guessed;
    }
    return Result::Ok;
}

// ---------------------------------------------------------------------------- rows

// The byte of every value a component can have, from its lowest on: through the palette's column, if any, and scaled to
// eight bits unless it is an index. Empty for a component of plain bytes.
std::vector<uint8_t> BytesOf(const Channel& channel, const ComponentInfo& component, const Jp2& jp2, bool scaled) {
    if (channel.column < 0 && channel.precision == 8 && !channel.isSigned) return {};
    std::vector<uint8_t> bytes(size_t(1) << component.precision);
    const int32_t lowest = component.isSigned ? -(int32_t(1) << (component.precision - 1)) : 0;
    const uint32_t most = (uint32_t(1) << channel.precision) - 1;
    for (size_t i = 0; i < bytes.size(); i++) {
        int32_t value = lowest + static_cast<int32_t>(i);
        if (channel.column >= 0) {
            const int32_t entry = std::clamp(value, 0, jp2.paletteEntries - 1);
            value = jp2.palette[static_cast<size_t>(entry) * static_cast<size_t>(jp2.paletteColumns) +
                                static_cast<size_t>(channel.column)];
        }
        const int32_t offset = channel.isSigned ? int32_t(1) << (channel.precision - 1) : 0;
        const uint64_t level = static_cast<uint64_t>(std::clamp<int64_t>(int64_t(value) + offset, 0, most));
        bytes[i] = static_cast<uint8_t>(
            !scaled                 ? std::min<uint64_t>(level, 255)
            : channel.precision > 8 ? level >> (channel.precision - 8)
                                    : (level * 255 + most / 2) / most);
    }
    return bytes;
}

// A channel as bytes at its component's size.
struct Plane {
    int component = 0;
    std::vector<uint8_t> bytes;  // BytesOf
    uint32_t x0 = 0, y0 = 0, dx = 1, dy = 1;
    uint32_t width = 0, height = 0;
    Room<uint8_t> samples;
    bool doubled = false;           // each column is two of the image
    std::vector<uint32_t> columns;  // of each column of the image, where they are neither the same nor doubled
};

// Whether a channel has no sample at 1/2^level: a thin one away from the grid's origin may fall between two.
bool Vanishes(const CodestreamInfo& info, const Mapping& mapping, int level) {
    const auto empty = [level](uint32_t from, uint32_t to, uint32_t step) {
        return OnGrid(from, step, level) == OnGrid(to, step, level);
    };
    if (empty(info.x0, info.x1, 1) || empty(info.y0, info.y1, 1)) return true;
    return std::any_of(mapping.channels.begin(), mapping.channels.end(), [&](const Channel& channel) {
        const ComponentInfo& c = info.components[static_cast<size_t>(channel.component)];
        return empty(info.x0, info.x1, c.dx) || empty(info.y0, info.y1, c.dy);
    });
}

class Rows final : public ImageRows, public TileSink {
public:
    explicit Rows(PageWork& work) : work_(work) {}
    ~Rows() = default;

    Result Decode(const uint8_t* data, size_t size, const JpxUse& use, int& applied);

    bool Tile(const TileComponent* tile) override;
    const uint8_t* Next() override;
    bool NextPixels(uint32_t* out) override;
    const uint8_t* OpacityRow() const override { return at_[planes_.size() - 1]; }

private:
    bool Make(Plane& plane, const TileComponent& first);
    bool NextPlanes();
    // The row in RGB.
    void Colors(uint32_t* out) const;

    PageWork& work_;
    std::vector<Plane> planes_;                // the colours, then the opacity
    std::vector<int32_t> samples_;             // a row of a tile
    std::vector<std::vector<uint8_t>> wide_;   // rows of planes with fewer columns than the image
    const uint8_t* at_[kMaxComponents + 1] = {};
    std::vector<uint8_t> row_;
    std::vector<uint32_t> colors_;
    bool sycc_ = false;
    bool noRoom_ = false;
    uint32_t x0_ = 0, y0_ = 0;                 // the image's place on the reduced grid
    int next_ = 0;
};

Result Rows::Decode(const uint8_t* data, size_t size, const JpxUse& use, int& applied) {
    Jp2 jp2;
    Result r = ReadContainer(data, size, jp2, work_);
    if (r != Result::Ok) return r;
    const uint8_t* const codestream = data + jp2.codestream;
    CodestreamInfo info;
    r = ReadMainHeader(codestream, jp2.codestreamSize, info, work_);
    if (r != Result::Ok) return r;
    Mapping mapping;
    r = BuildMapping(data, jp2, info, use, mapping);
    if (r != Result::Ok) return r;
    // Two channels are gray and one nobody names; five and more only a PDF's own space knows.
    if (mapping.colourChannels == 2 && use.components != 2) {
        mapping.channels.erase(mapping.channels.begin() + 1);
        mapping.colourChannels = 1;
    }
    if (mapping.colourChannels < 1 || (mapping.colourChannels > 4 && mapping.colourChannels != use.components)) {
        return Result::Unsupported;
    }

    applied = std::clamp(use.level, 0, info.levels);
    while (applied > 0 && Vanishes(info, mapping, applied)) applied--;
    x0_ = OnGrid(info.x0, 1, applied);
    y0_ = OnGrid(info.y0, 1, applied);
    const uint32_t across = OnGrid(info.x1, 1, applied) - x0_, down = OnGrid(info.y1, 1, applied) - y0_;
    if (across == 0 || down == 0) return Result::Corrupt;
    if (uint64_t(across) * down > kMaxJpxPixels || across > 65535 || down > 65535) return Result::TooLarge;
    width = static_cast<int>(across);
    height = static_cast<int>(down);
    components = mapping.colourChannels;
    sycc_ = mapping.sycc;
    pixels = use.rgb && components == 3;
    if (mapping.opacity) opacity = mapping.premultiplied || use.opacity == 2 ? Opacity::Multiplied : Opacity::Straight;

    uint64_t samples = 0;
    wide_.resize(mapping.channels.size());
    for (const Channel& channel : mapping.channels) {
        const ComponentInfo& component = info.components[static_cast<size_t>(channel.component)];
        Plane plane;
        plane.component = channel.component;
        if (!work_.Decode(kTableUnits * (uint64_t(1) << component.precision) + across)) return Result::Stopped;
        plane.bytes = BytesOf(channel, component, jp2, !use.indexed);
        plane.dx = component.dx;
        plane.dy = component.dy;
        plane.x0 = OnGrid(info.x0, plane.dx, applied);
        plane.y0 = OnGrid(info.y0, plane.dy, applied);
        plane.width = OnGrid(info.x1, plane.dx, applied) - plane.x0;
        plane.height = OnGrid(info.y1, plane.dy, applied) - plane.y0;
        if (plane.width == 0 || plane.height == 0) return Result::Corrupt;
        plane.doubled = plane.dx == 2 && x0_ == 0;
        if (plane.dx != 1 && !plane.doubled) {
            plane.columns.resize(across);
            for (uint32_t x = 0; x < across; x++) {
                const uint32_t column = (x0_ + x) / plane.dx;
                plane.columns[x] = std::min(column - std::min(column, plane.x0), plane.width - 1);
            }
        }
        samples += uint64_t(plane.width) * plane.height;
        planes_.push_back(std::move(plane));
    }
    if (samples > kMaxJpxSamples) return Result::TooLarge;
    bool broken = false;
    r = DecodeCodestream(codestream, jp2.codestreamSize, applied, work_, *this, broken);
    damaged = broken;
    return noRoom_ ? Result::TooLarge : r;
}

// Room for the plane; where the first tile is not all of it, white, or no ink, till its tile comes.
bool Rows::Make(Plane& plane, const TileComponent& first) {
    const size_t count = size_t(plane.width) * plane.height;
    plane.samples = NewRoom<uint8_t>(count);
    noRoom_ = !plane.samples;
    if (noRoom_) return false;
    if (first.width == plane.width && first.height == plane.height) return true;
    for (size_t at = 0; at < count; at += kPaidFill) {
        if (!work_.Decode(kPaidFill / 8)) return false;
        std::memset(plane.samples.get() + at, components == 4 ? 0 : 0xFF, std::min(kPaidFill, count - at));
    }
    return true;
}

bool Rows::Tile(const TileComponent* tile) {
    for (Plane& plane : planes_) {
        const TileComponent& from = tile[plane.component];
        if (!plane.samples && !Make(plane, from)) return false;
        // The tile's part of the image, rounded as the image is, lies within the plane.
        const uint32_t x = from.x0 - plane.x0, y = from.y0 - plane.y0, across = from.width;
        samples_.resize(across);
        int32_t* const row = samples_.data();
        const uint8_t* const bytes = plane.bytes.data();  // the build checks every [] of a vector
        for (uint32_t j = 0; j < from.height; j++) {
            if (!work_.Decode(1 + across)) return false;
            uint8_t* const to = plane.samples.get() + size_t(y + j) * plane.width + x;
            if (plane.bytes.empty()) {
                from.RowBytes(j, across, to);
                continue;
            }
            from.Row(j, across, row);
            for (uint32_t i = 0; i < across; i++) to[i] = bytes[row[i] - from.low];
        }
    }
    return true;
}

// The planes' rows for the next row of the image, each sample as often as its component covers pixels.
bool Rows::NextPlanes() {
    if (next_ == height) return false;
    const uint32_t y = y0_ + static_cast<uint32_t>(next_++);
    const size_t across = static_cast<size_t>(width);
    for (size_t p = 0; p < planes_.size(); p++) {
        const Plane& plane = planes_[p];
        const uint32_t row = std::min(y / plane.dy - std::min(y / plane.dy, plane.y0), plane.height - 1);
        const uint8_t* const from = plane.samples.get() + size_t(row) * plane.width;
        at_[p] = from;
        if (!plane.doubled && plane.columns.empty()) continue;
        wide_[p].resize(across);
        uint8_t* const to = wide_[p].data();
        at_[p] = to;
        if (plane.doubled) {
            gfx::ActiveKernels().image.doubleSamples(from, to, across);
            continue;
        }
        const uint32_t* const columns = plane.columns.data();
        for (size_t x = 0; x < across; x++) to[x] = from[columns[x]];
    }
    return true;
}

void Rows::Colors(uint32_t* out) const {
    const gfx::Kernels& kernels = gfx::ActiveKernels();
    (sycc_ ? kernels.yccToBgra : kernels.image.planesToPixels)(at_, out, static_cast<size_t>(width));
}

bool Rows::NextPixels(uint32_t* out) {
    if (!NextPlanes()) return false;
    Colors(out);
    return true;
}

const uint8_t* Rows::Next() {
    if (!NextPlanes()) return nullptr;
    if (components == 1) return at_[0];
    const gfx::ImageKernels& kernels = gfx::ActiveKernels().image;
    const size_t across = static_cast<size_t>(width), channels = static_cast<size_t>(components);
    row_.resize(across * channels);
    if (channels == 3) {
        colors_.resize(across);
        Colors(colors_.data());
        kernels.pixelsToRgb(colors_.data(), row_.data(), across);
    } else if (channels == 4) {
        kernels.interleaveInks(at_, row_.data(), across);
    } else {
        for (size_t k = 0; k < channels; k++) {
            for (size_t x = 0; x < across; x++) row_[x * channels + k] = at_[k][x];
        }
    }
    return row_.data();
}

} // namespace
} // namespace jpx

std::unique_ptr<ImageRows> OpenJpx(const uint8_t* data, size_t size, const JpxUse& use, PageWork& work, int& applied,
                                   std::string* reason) {
    auto rows = std::make_unique<jpx::Rows>(work);
    const jpx::Result result = rows->Decode(data, size, use, applied);
    if (result == jpx::Result::Ok) return rows;
    if (reason) {
        *reason = work.Stopped()                       ? "budget"
                  : result == jpx::Result::Unsupported ? "filter:JPXDecode"
                  : result == jpx::Result::TooMany     ? "too-large"
                  // Where there is no coarser resolution another level is no smaller.
                  : result == jpx::Result::TooLarge    ? (applied < use.level ? "too-large" : "size")
                                                       : "damaged";
    }
    return nullptr;
}

} // namespace rgui::pdf
