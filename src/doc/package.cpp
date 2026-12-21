// SPDX-License-Identifier: Apache-2.0
#include "doc/package.h"

#include "common/crc32.h"
#include "core/inflate.h"

#include <algorithm>
#include <utility>

namespace rgui::doc {
namespace {

constexpr size_t kEndBytes = 22;         // the end of central directory record
constexpr size_t kLocatorBytes = 20;     // ZIP64's, in front of the end record
constexpr size_t kDirectoryBytes = 46;   // a central directory record without its name
constexpr size_t kLocalBytes = 30;       // a local header without its name
constexpr size_t kMaxComment = 65535;
constexpr uint32_t kEndSignature = 0x06054B50;
constexpr uint32_t kLocatorSignature = 0x07064B50;
constexpr uint32_t kDirectorySignature = 0x02014B50;
constexpr uint32_t kLocalSignature = 0x04034B50;
// DEFLATE's best: matches of 258 bytes from two bits each.
constexpr uint64_t kMaxDeflateRatio = 1032;
constexpr size_t kPiece = size_t(16) << 10;

constexpr const char* kDamaged = "the ZIP file's directory is damaged";
constexpr const char* kZip64 = "a ZIP64 file, which is not supported";
constexpr const char* kSplit = "a part of a ZIP file split over disks";

// The end record counts entries in 16 bits.
static_assert(Package::kMaxEntries > 0xFFFF);

uint32_t Le16(const char* p) {
    return static_cast<uint32_t>(static_cast<uint8_t>(p[0])) | static_cast<uint32_t>(static_cast<uint8_t>(p[1])) << 8;
}
uint32_t Le32(const char* p) { return Le16(p) | Le16(p + 2) << 16; }

int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Where the end record is: the last one whose comment fits in the file; npos for none.
size_t FindEnd(const std::string& file) {
    if (file.size() < kEndBytes) return std::string::npos;
    const size_t last = file.size() - kEndBytes;
    const size_t first = last > kMaxComment ? last - kMaxComment : 0;
    for (size_t at = last + 1; at-- > first;) {
        if (file[at] == 'P' && Le32(file.data() + at) == kEndSignature && Le16(file.data() + at + 20) <= last - at) return at;
    }
    return std::string::npos;
}

} // namespace

std::string Package::Key(std::string_view name) {
    std::string key(name);
    for (char& c : key) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return key;
}

void Package::Add(std::string name, std::shared_ptr<const std::string> bytes) {
    const auto [at, added] = entries_.try_emplace(Key(name));
    at->second = Entry();
    at->second.bytes = std::move(bytes);
    if (added) names_.push_back(std::move(name));
}

bool Package::Open(std::string bytes, std::string* error) {
    file_ = std::move(bytes);
    names_.clear();
    entries_.clear();
    total_ = 0;
    const char* const reason = ReadDirectory();
    if (!reason) return true;
    if (error) *error = reason;
    file_ = std::string();
    names_.clear();
    entries_.clear();
    return false;
}

const char* Package::ReadDirectory() {
    const size_t endAt = FindEnd(file_);
    if (endAt == std::string::npos) return "not a ZIP file, or its end is missing";
    const char* const file = file_.data();
    const char* const end = file + endAt;
    const uint32_t count = Le16(end + 10);
    const uint32_t directorySize = Le32(end + 12);
    const uint32_t directoryAt = Le32(end + 16);
    if (directorySize == 0xFFFFFFFF || directoryAt == 0xFFFFFFFF ||
        (endAt >= kLocatorBytes && Le32(end - kLocatorBytes) == kLocatorSignature)) {
        return kZip64;
    }
    if (Le16(end + 4) != 0 || Le16(end + 6) != 0 || Le16(end + 8) != count) return kSplit;
    if (directoryAt > endAt || directorySize > endAt - directoryAt) return kDamaged;

    size_t at = directoryAt;
    const size_t stop = at + directorySize;
    names_.reserve(std::min<size_t>(count, directorySize / kDirectoryBytes));
    for (uint32_t i = 0; i < count; i++) {
        if (stop - at < kDirectoryBytes || Le32(file + at) != kDirectorySignature) return kDamaged;
        const char* const record = file + at;
        const size_t nameBytes = Le16(record + 28);
        const size_t recordBytes = kDirectoryBytes + nameBytes + Le16(record + 30) + Le16(record + 32);
        if (stop - at < recordBytes) return kDamaged;
        at += recordBytes;
        if (Le16(record + 8) & 1) return "the ZIP file is encrypted";
        if (Le16(record + 34) != 0) return kSplit;
        Entry entry;
        entry.method = static_cast<uint16_t>(Le16(record + 10));
        entry.crc = Le32(record + 16);
        entry.packed = Le32(record + 20);
        entry.size = Le32(record + 24);
        entry.header = Le32(record + 42);
        if (entry.packed == 0xFFFFFFFF || entry.size == 0xFFFFFFFF || entry.header == 0xFFFFFFFF) {
            return kZip64;
        }
        if (entry.method != 0 && entry.method != 8) continue;
        std::string name(record + kDirectoryBytes, nameBytes);
        std::replace(name.begin(), name.end(), '\\', '/');
        if (!name.empty() && name.front() == '/') name.erase(0, 1);
        if (name.empty() || name.back() == '/') continue;
        if (entries_.try_emplace(Key(name), std::move(entry)).second) names_.push_back(std::move(name));
    }
    // More records than 16 bits count.
    if (stop - at >= kDirectoryBytes && Le32(file + at) == kDirectorySignature) return "the ZIP file has too many entries";
    return nullptr;
}

bool Package::Has(std::string_view name) const { return entries_.find(Key(name)) != entries_.end(); }

std::shared_ptr<const std::string> Package::Part(std::string_view name) {
    const auto found = entries_.find(Key(name));
    if (found == entries_.end()) return nullptr;
    Entry& entry = found->second;
    if (!entry.bytes && !entry.failed) {
        entry.bytes = Read(entry);
        entry.failed = !entry.bytes;
    }
    return entry.bytes;
}

std::shared_ptr<const std::string> Package::Read(const Entry& entry) {
    if (entry.size > kMaxPartBytes || entry.size > kMaxTotalBytes - total_) return nullptr;
    if (file_.size() < kLocalBytes || entry.header > file_.size() - kLocalBytes) return nullptr;
    const char* const local = file_.data() + entry.header;
    if (Le32(local) != kLocalSignature) return nullptr;
    // Its sizes and CRC are not read: with a data descriptor they are zero.
    const size_t data = entry.header + kLocalBytes + Le16(local + 26) + Le16(local + 28);
    if (data > file_.size() || entry.packed > file_.size() - data) return nullptr;
    if (entry.method == 0 ? entry.packed != entry.size : entry.size > entry.packed * kMaxDeflateRatio) return nullptr;
    // Damaged parts count too: entries may share their data, and each read costs its size.
    total_ += entry.size;

    auto out = std::make_shared<std::string>();
    uint32_t crc = 0;
    if (entry.method == 0) {
        out->assign(file_, data, entry.size);
        crc = RayoMd::Crc32(reinterpret_cast<const uint8_t*>(out->data()), out->size());
    } else if (entry.size != 0) {
        out->reserve(entry.size);
        // The reader wants a zlib header in front of the data. It goes over the end of the local header
        // for as long as this reads; put back, the bytes are there for an entry that overlaps this one.
        char* const stream = &file_[data - 2];
        const char kept[2] = {stream[0], stream[1]};
        stream[0] = 0x78;
        stream[1] = 0x01;
        RayoMd::Inflate::ZlibReader reader;
        bool good = reader.Start(reinterpret_cast<const uint8_t*>(stream), size_t(entry.packed) + 2, entry.size, kPiece);
        while (good && out->size() < entry.size) {
            const size_t bytes = std::min(kPiece, entry.size - out->size());
            const uint8_t* const piece = reader.Take(bytes);
            good = piece != nullptr;
            if (!good) break;
            crc = RayoMd::Crc32(piece, bytes, crc);
            out->append(reinterpret_cast<const char*>(piece), bytes);
        }
        stream[0] = kept[0];
        stream[1] = kept[1];
        if (!good) return nullptr;
    }
    if (crc != entry.crc) return nullptr;
    return out;
}

std::string ResolvePart(std::string_view part, std::string_view path) {
    if (path.empty()) return {};
    std::string out;
    if (path.front() != '/') {
        out.reserve(part.size() + path.size());
        out = part.substr(0, part.rfind('/') + 1);   // nothing without a '/'
        if (!out.empty() && out.front() == '/') out.erase(0, 1);
    }
    // `out` holds whole folders, each with its '/', and from `segment` on the name being read.
    size_t segment = out.size();
    for (size_t i = 0; i <= path.size(); i++) {
        char c = '/';
        if (i < path.size()) {
            c = path[i];
            if (c == '%' && path.size() - i > 2 && HexDigit(path[i + 1]) >= 0 && HexDigit(path[i + 2]) >= 0) {
                c = static_cast<char>(HexDigit(path[i + 1]) * 16 + HexDigit(path[i + 2]));
                i += 2;
            }
        }
        if (c == '\0' || c == '\\') return {};
        if (c != '/') {
            out += c;
            continue;
        }
        const std::string_view name = std::string_view(out).substr(segment);
        if (name == "..") {
            if (segment == 0) return {};
            const size_t parent = segment >= 2 ? out.rfind('/', segment - 2) : std::string::npos;
            out.resize(parent == std::string::npos ? 0 : parent + 1);
        } else if (name.empty() || name == ".") {
            out.resize(segment);
        } else {
            out += '/';
        }
        segment = out.size();
    }
    if (!out.empty()) out.pop_back();
    return out;
}

} // namespace rgui::doc
