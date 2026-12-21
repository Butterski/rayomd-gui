// SPDX-License-Identifier: Apache-2.0
// The parts of an EPUB or DOCX: those the engine just built (uncompressed, their bytes shared, not
// copied) or those of a file, read from its ZIP one at a time as they are asked for.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace rgui::doc {

class Package {
public:
    // A file's: at most this many entries, this much of one part and of all parts once inflated.
    static constexpr size_t kMaxEntries = 65536;
    static constexpr size_t kMaxPartBytes = size_t(256) << 20;
    static constexpr size_t kMaxTotalBytes = size_t(1) << 30;

    Package() = default;
    Package(const Package&) = delete;
    Package& operator=(const Package&) = delete;
    Package(Package&&) = default;
    Package& operator=(Package&&) = default;

    // Adds a part held in memory.
    void Add(std::string name, std::shared_ptr<const std::string> bytes);

    // Reads the central directory of a ZIP file, whose bytes it keeps. False, with `error`, when it
    // is no ZIP this reads: no directory, more than kMaxEntries, encrypted entries, ZIP64. Entries that
    // are neither stored nor deflated are left out.
    bool Open(std::string bytes, std::string* error);

    // The part `name` (its path in the package; ASCII case does not count, as in Open XML), or
    // nullptr: none there, or damaged (sizes, CRC-32, the limits above). Read once and kept.
    std::shared_ptr<const std::string> Part(std::string_view name);
    bool Has(std::string_view name) const;
    // The names as the package has them, in its order.
    const std::vector<std::string>& Names() const { return names_; }

private:
    struct Entry {
        std::shared_ptr<const std::string> bytes;
        size_t header = 0;       // a ZIP entry's local header
        uint32_t packed = 0;
        uint32_t size = 0;
        uint32_t crc = 0;
        uint16_t method = 0;
        bool failed = false;
    };
    static std::string Key(std::string_view name);   // in ASCII lower case
    const char* ReadDirectory();   // nullptr, or why file_ is no ZIP this reads
    std::shared_ptr<const std::string> Read(const Entry& entry);

    std::string file_;
    std::vector<std::string> names_;
    std::map<std::string, Entry> entries_;   // by Key; ordered, as names that collide could make a hash slow
    size_t total_ = 0;                       // bytes inflated or copied out of file_
};

// `path` against the folder of `part` ("word/document.xml" and "media/image1.png" give
// "word/media/image1.png"; a path from the root starts with '/'), percent-escapes decoded, "." and ".."
// resolved. Empty when it leaves the package.
std::string ResolvePart(std::string_view part, std::string_view path);

} // namespace rgui::doc
