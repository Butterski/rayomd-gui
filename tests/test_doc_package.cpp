// SPDX-License-Identifier: Apache-2.0
#include "doc/package.h"
#include "runner.h"

#include "common/crc32.h"
#include "core/docx.h"
#include "core/epub.h"
#include "core/flate.h"
#include "rayomd/tiny_pdf.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using rgui::doc::Package;
using rgui::doc::ResolvePart;

namespace {

uint32_t Crc(std::string_view data) { return RayoMd::Crc32(reinterpret_cast<const uint8_t*>(data.data()), data.size()); }

void Put16(std::string& out, uint32_t value) {
    out += static_cast<char>(value & 0xFF);
    out += static_cast<char>(value >> 8 & 0xFF);
}
void Put32(std::string& out, uint32_t value) {
    Put16(out, value & 0xFFFF);
    Put16(out, value >> 16);
}
void Set16(std::string& out, size_t at, uint32_t value) {
    out[at] = static_cast<char>(value & 0xFF);
    out[at + 1] = static_cast<char>(value >> 8 & 0xFF);
}
void Set32(std::string& out, size_t at, uint32_t value) {
    Set16(out, at, value & 0xFFFF);
    Set16(out, at + 2, value >> 16);
}

std::string Deflated(std::string_view data) {
    std::vector<uint8_t> out(RayoMd::Flate::ZlibBound(data.size()));
    RayoMd::Flate::Scratch scratch;
    const size_t size = RayoMd::Flate::ZlibCompress(data, out.data(), scratch);
    return std::string(reinterpret_cast<const char*>(out.data()) + 2, size - 6);
}

// A ZIP file and where its records are, for tests that damage them.
struct Zip {
    struct Item {
        size_t local, data, record;
    };
    std::string bytes;
    std::string directory;
    std::vector<Item> items;
    size_t end = 0;

    // `packed` holds the entry's bytes as stored; `streamed` leaves the sizes to a data descriptor.
    void Add(std::string_view name, std::string_view packed, size_t size, uint32_t crc, uint16_t method, bool streamed = false,
             std::string_view extra = {}) {
        Item item;
        item.local = bytes.size();
        const uint32_t flags = streamed ? 8 : 0;
        Put32(bytes, 0x04034B50);
        for (const uint32_t value : {20u, flags, static_cast<uint32_t>(method), 0u, 0x21u}) Put16(bytes, value);
        Put32(bytes, streamed ? 0 : crc);
        Put32(bytes, streamed ? 0 : static_cast<uint32_t>(packed.size()));
        Put32(bytes, streamed ? 0 : static_cast<uint32_t>(size));
        Put16(bytes, static_cast<uint32_t>(name.size()));
        Put16(bytes, static_cast<uint32_t>(extra.size()));
        bytes.append(name).append(extra);
        item.data = bytes.size();
        bytes.append(packed);
        if (streamed) {
            Put32(bytes, 0x08074B50);
            Put32(bytes, crc);
            Put32(bytes, static_cast<uint32_t>(packed.size()));
            Put32(bytes, static_cast<uint32_t>(size));
        }
        Record(name, item.local, packed.size(), size, crc, method, flags);
        item.record = items.back().record;
        items.back() = item;
    }
    // A record of the directory alone, for the local header at `local`.
    void Record(std::string_view name, size_t local, size_t packed, size_t size, uint32_t crc, uint16_t method,
                uint32_t flags = 0) {
        items.push_back({local, 0, directory.size()});
        Put32(directory, 0x02014B50);
        for (const uint32_t value : {20u, 20u, flags, static_cast<uint32_t>(method), 0u, 0x21u}) Put16(directory, value);
        Put32(directory, crc);
        Put32(directory, static_cast<uint32_t>(packed));
        Put32(directory, static_cast<uint32_t>(size));
        for (const uint32_t value : {static_cast<uint32_t>(name.size()), 0u, 0u, 0u, 0u}) Put16(directory, value);
        Put32(directory, 0);
        Put32(directory, static_cast<uint32_t>(local));
        directory.append(name);
    }
    void Stored(std::string_view name, std::string_view data) { Add(name, data, data.size(), Crc(data), 0); }
    void Deflate(std::string_view name, std::string_view data, bool streamed = false, std::string_view extra = {}) {
        Add(name, Deflated(data), data.size(), Crc(data), 8, streamed, extra);
    }
    // The directory and the end record; the items' records are then places in `bytes`.
    const std::string& Finish(std::string_view comment = {}) {
        const size_t at = bytes.size();
        for (Item& item : items) item.record += at;
        bytes += directory;
        end = bytes.size();
        Put32(bytes, 0x06054B50);
        for (const size_t value : {size_t(0), size_t(0), items.size(), items.size()}) Put16(bytes, static_cast<uint32_t>(value));
        Put32(bytes, static_cast<uint32_t>(directory.size()));
        Put32(bytes, static_cast<uint32_t>(at));
        Put16(bytes, static_cast<uint32_t>(comment.size()));
        bytes.append(comment);
        return bytes;
    }
};

// The part's bytes, or "(none)".
std::string Read(Package& package, std::string_view name) {
    const auto part = package.Part(name);
    return part ? *part : std::string("(none)");
}

std::string Joined(const std::vector<std::string>& names) {
    std::string out;
    for (const std::string& name : names) out += name + "|";
    return out;
}

std::string Text(size_t size) {
    std::string out;
    uint32_t state = 7;
    while (out.size() < size) {
        state = state * 1103515245 + 12345;
        out += "<w:t>word " + std::to_string(state >> 20) + "</w:t>";
    }
    out.resize(size);
    return out;
}

// DEFLATE data of `size` zero bytes, size % 258 == 1, in a fixed-code block at 158 to 1.
std::string DeflatedZeros(size_t size) {
    std::string out;
    uint32_t buffer = 0;
    unsigned count = 0;
    // The bits as they go into the stream, first one first.
    const auto put = [&](const char* bits) {
        for (; *bits; bits++) {
            buffer |= static_cast<uint32_t>(*bits - '0') << count;
            if (++count == 8) {
                out += static_cast<char>(buffer);
                buffer = count = 0;
            }
        }
    };
    put("110");        // the last block, fixed codes
    put("00110000");   // the literal 0
    for (size_t made = 1; made < size; made += 258) put("1100010100000");   // 258 bytes from one before
    put("0000000");
    put("0000000");    // fills the last byte
    return out;
}

const char kMarkdown[] =
    "---\ntitle: Parts\n---\n# One\n\nText *and* **bold** `code` [link](https://example.com) and $x^2 + \\frac{1}{2}$.[^1]\n\n"
    "- a\n- b\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n```cpp\nint main() { return 0; }\n```\n\n```mermaid\ngraph TD; A-->B;\n```\n\n"
    "## Two\n\n$$\\int_0^1 x\\,dx$$\n\n[^1]: A note.\n";

void CheckEngine(const std::vector<TinyPdf::Internal::PackageEntry>& entries, std::string bytes) {
    Package package;
    std::string error;
    CHECK(package.Open(std::move(bytes), &error));
    CHECK_EQ(error, std::string());
    CHECK_EQ(package.Names().size(), entries.size());
    CHECK(entries.size() > 5);
    for (size_t i = 0; i < entries.size() && i < package.Names().size(); i++) {
        CHECK_EQ(package.Names()[i], entries[i].name);
        const auto part = package.Part(entries[i].name);
        CHECK(part && *part == entries[i].Bytes());
    }
}

} // namespace

RGUI_TEST("doc.package.engine") {
    const TinyPdf::PdfOptions options;
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    std::string bytes;
    CHECK(TinyPdf::Internal::BuildEpubEntries(kMarkdown, options, entries).Ok());
    CHECK(TinyPdf::BuildEpub(kMarkdown, options, bytes).Ok());
    CheckEngine(entries, bytes);
    entries.clear();
    CHECK(TinyPdf::Internal::BuildDocxEntries(kMarkdown, options, entries).Ok());
    CHECK(TinyPdf::BuildDocx(kMarkdown, options, bytes).Ok());
    CheckEngine(entries, bytes);
}

RGUI_TEST("doc.package.memory") {
    Package package;
    const auto bytes = std::make_shared<const std::string>("<a/>");
    package.Add("word/Document.xml", bytes);
    package.Add("b.xml", std::make_shared<const std::string>("b"));
    CHECK(package.Part("word/document.XML") == bytes);   // shared, not copied
    CHECK(package.Has("WORD/document.xml"));
    CHECK(!package.Has("word/document"));
    CHECK(package.Part("c.xml") == nullptr);
    package.Add("B.XML", std::make_shared<const std::string>("new"));
    CHECK_EQ(Read(package, "b.xml"), std::string("new"));
    CHECK_EQ(Joined(package.Names()), std::string("word/Document.xml|b.xml|"));
}

RGUI_TEST("doc.package.entries") {
    const std::string large = Text(700000);   // past the inflater's window
    Zip zip;
    zip.Stored("mimetype", "application/epub+zip");
    zip.Deflate("large.xml", large);
    zip.Deflate("streamed.xml", large, true, std::string("\x55\x54\x01\x00x", 5));
    zip.Stored("empty", "");
    zip.Deflate("empty.xml", "");
    zip.Stored("folder/", "");
    zip.Stored("/rooted.xml", "rooted");
    zip.Stored("word\\media\\a.png", "picture");
    zip.Stored("Twice.xml", "first");
    zip.Stored("twice.xml", "second");
    zip.Add("bzip.xml", "??", 9, 0, 12);
    zip.Stored("na\xC3\xAFve \xFF.txt", "odd");
    zip.Stored("", "nameless");
    zip.Stored("/", "root");
    // An end record's signature in the comment does not hide the real one.
    zip.Finish("comment PK\x05\x06 and more of it, long enough to hold a record");
    Package package;
    std::string error;
    CHECK(package.Open(zip.bytes, &error));
    CHECK_EQ(Joined(package.Names()), std::string("mimetype|large.xml|streamed.xml|empty|empty.xml|rooted.xml|word/media/a.png|"
                                                  "Twice.xml|na\xC3\xAFve \xFF.txt|"));
    CHECK_EQ(Read(package, "mimetype"), std::string("application/epub+zip"));
    CHECK(Read(package, "large.xml") == large);
    CHECK(Read(package, "streamed.xml") == large);
    CHECK(package.Part("LARGE.xml") == package.Part("large.xml"));   // read once
    CHECK_EQ(Read(package, "empty"), std::string());
    CHECK_EQ(Read(package, "empty.xml"), std::string());
    CHECK_EQ(Read(package, "rooted.xml"), std::string("rooted"));
    CHECK_EQ(Read(package, "word/media/A.PNG"), std::string("picture"));
    CHECK_EQ(Read(package, "twice.xml"), std::string("first"));
    CHECK_EQ(Read(package, "na\xC3\xAFve \xFF.txt"), std::string("odd"));
    CHECK(!package.Has("bzip.xml"));
    CHECK(!package.Has("folder/"));

    // The longest comment a ZIP can have, and a package moved and opened again.
    Zip commented;
    commented.Deflate("a.xml", "commented");
    commented.Finish(std::string(65535, 'P'));
    CHECK(package.Open(commented.bytes, &error));
    Package moved = std::move(package);
    CHECK_EQ(Read(moved, "a.xml"), std::string("commented"));
    CHECK(!moved.Has("mimetype"));
    Zip none;
    CHECK(moved.Open(none.Finish(), &error));
    CHECK(moved.Names().empty());
}

RGUI_TEST("doc.package.refused") {
    const auto refused = [](const std::string& bytes, const char* what) {
        Package package;
        std::string error;
        const bool opened = package.Open(bytes, &error);
        CHECK(!opened);
        CHECK(package.Names().empty());
        if (error.find(what) == std::string::npos) CHECK_EQ(error, std::string(what));
        CHECK(!package.Open(bytes, nullptr));
    };
    refused("", "not a ZIP");
    refused(std::string(100000, 'P'), "not a ZIP");
    Zip zip;
    zip.Stored("a", "one");
    zip.Deflate("b", "two");
    zip.Finish();
    const auto with = [&](size_t at, uint32_t value, bool wide = false) {
        std::string bytes = zip.bytes;
        if (wide) Set32(bytes, at, value);
        else Set16(bytes, at, value);
        return bytes;
    };
    refused(with(zip.items[1].record + 8, 1), "encrypted");
    refused(with(zip.items[1].record + 34, 1), "disks");
    refused(with(zip.end + 4, 1), "disks");
    refused(with(zip.end + 8, 1), "disks");
    refused(with(zip.items[0].record + 24, 0xFFFFFFFF, true), "ZIP64");
    refused(with(zip.end + 16, 0xFFFFFFFF, true), "ZIP64");
    refused(with(zip.end + 16, static_cast<uint32_t>(zip.end), true), "damaged");
    refused(with(zip.end + 12, 0x7FFFFFFF, true), "damaged");
    refused(with(zip.items[1].record, 0), "damaged");
    refused(with(zip.items[1].record + 28, 60000), "damaged");
    std::string more = with(zip.end + 8, 3);
    Set16(more, zip.end + 10, 3);
    refused(more, "damaged");
    std::string fewer = with(zip.end + 8, 1);
    Set16(fewer, zip.end + 10, 1);
    refused(fewer, "too many");
    std::string locator("PK\x06\x07", 4);
    locator.resize(20);
    std::string zip64 = zip.bytes;
    refused(zip64.insert(zip.end, locator), "ZIP64");
}

RGUI_TEST("doc.package.damaged") {
    const std::string text = Text(3000);
    Zip zip;
    zip.Deflate("a.xml", text);
    zip.Stored("b.xml", "stored bytes");
    zip.Finish();
    const auto read = [&](size_t at, uint32_t value, bool wide, const char* name) {
        std::string bytes = zip.bytes;
        if (wide) Set32(bytes, at, value);
        else Set16(bytes, at, value);
        Package package;
        CHECK(package.Open(std::move(bytes), nullptr));
        const std::string got = Read(package, name);
        CHECK(Read(package, name) == got);
        // The other part is whole.
        if (name[0] == 'a') CHECK_EQ(Read(package, "b.xml"), std::string("stored bytes"));
        else CHECK(Read(package, "a.xml") == text);
        return got;
    };
    const std::string none = "(none)";
    const size_t a = zip.items[0].record, b = zip.items[1].record;
    const uint32_t packed = static_cast<uint32_t>(zip.items[1].local - zip.items[0].data);
    CHECK_EQ(read(a + 16, 1, true, "a.xml"), none);              // CRC
    CHECK_EQ(read(b + 16, 1, true, "b.xml"), none);
    CHECK_EQ(read(a + 24, 2999, true, "a.xml"), none);           // sizes
    CHECK_EQ(read(a + 24, 3001, true, "a.xml"), none);
    CHECK_EQ(read(a + 24, 0, true, "a.xml"), none);
    CHECK_EQ(read(a + 24, 0xFFFFFFF0, true, "a.xml"), none);
    CHECK_EQ(read(a + 20, packed / 2, true, "a.xml"), none);
    CHECK_EQ(read(a + 20, 0, true, "a.xml"), none);
    CHECK_EQ(read(a + 20, 0xFFFFFFF0, true, "a.xml"), none);
    CHECK_EQ(read(b + 20, 11, true, "b.xml"), none);
    CHECK_EQ(read(b + 24, 13, true, "b.xml"), none);
    CHECK_EQ(read(a + 42, 1, true, "a.xml"), none);              // the local header's place
    CHECK_EQ(read(a + 42, 0xFFFFFFF0, true, "a.xml"), none);
    CHECK_EQ(read(a + 42, static_cast<uint32_t>(zip.bytes.size()) - 29, true, "a.xml"), none);
    CHECK_EQ(read(a + 42, static_cast<uint32_t>(zip.items[1].local), true, "a.xml"), none);
    CHECK_EQ(read(zip.items[0].local, 0, false, "a.xml"), none);   // the local header
    CHECK_EQ(read(zip.items[0].local + 28, 0xFFFF, false, "a.xml"), none);
    CHECK_EQ(read(zip.items[0].data, 0xFFFF, false, "a.xml"), none);   // the data
    // The local header's own sizes do not count.
    CHECK(read(zip.items[0].local + 18, 0, true, "a.xml") == text);

    // A cut file has no end record, whatever its length.
    for (size_t size = 0; size < zip.bytes.size(); size++) {
        Package package;
        if (package.Open(zip.bytes.substr(0, size), nullptr)) CHECK_EQ(size, zip.bytes.size());
    }
    // Any byte changed: a part is right or missing.
    for (size_t at = 0; at < zip.bytes.size(); at++) {
        for (const int bit : {1, 128}) {
            std::string bytes = zip.bytes;
            bytes[at] = static_cast<char>(bytes[at] ^ bit);
            Package package;
            if (!package.Open(std::move(bytes), nullptr)) continue;
            for (const std::string& name : package.Names()) {
                const auto part = package.Part(name);
                if (part && !part->empty()) CHECK(*part == text || *part == "stored bytes");
            }
        }
    }
}

RGUI_TEST("doc.package.overlapping") {
    // `inner.xml` lies in the bytes of the stored `outer.zip`; both read right in either order.
    Zip inner;
    const std::string text = Text(5000);
    inner.Deflate("inner.xml", text);
    Zip zip;
    zip.Stored("outer.zip", inner.bytes);
    zip.Record("inner.xml", zip.items[0].data, inner.bytes.size() - inner.items[0].data, text.size(), Crc(text), 8);
    zip.Record("again.xml", zip.items[0].data, inner.bytes.size() - inner.items[0].data, text.size(), Crc(text), 8);
    zip.Finish();
    for (const bool outerFirst : {true, false}) {
        Package package;
        CHECK(package.Open(zip.bytes, nullptr));
        if (outerFirst) CHECK(Read(package, "outer.zip") == inner.bytes);
        CHECK(Read(package, "inner.xml") == text);
        CHECK(Read(package, "outer.zip") == inner.bytes);
        CHECK(Read(package, "again.xml") == text);
    }
}

RGUI_TEST("doc.package.limits") {
    // One part past its limit, and its size beyond what its data could give.
    const size_t part = Package::kMaxPartBytes;
    const std::string zeros = DeflatedZeros(part / 258 * 258 + 1);
    Zip zip;
    zip.Add("small.xml", Deflated("small"), 5, Crc("small"), 8);
    zip.Add("bomb.xml", zeros, part + 1, 0, 8);
    zip.Add("claim.xml", "\x03", 100000000, 0, 8);
    // Five inflated whole and found damaged leave less than two thousand bytes of what may be read.
    const size_t share = (Package::kMaxTotalBytes / 5 - 1) / 258 * 258 + 1;
    const std::string shared = DeflatedZeros(share);
    zip.Add("share0.xml", shared, share, 1, 8);
    for (int i = 1; i < 5; i++) {
        zip.Record("share" + std::to_string(i) + ".xml", zip.items[3].local, shared.size(), share, 1, 8);
    }
    zip.Stored("last.xml", std::string(2000, 'x'));
    zip.Finish();
    Package package;
    CHECK(package.Open(zip.bytes, nullptr));
    CHECK(package.Part("bomb.xml") == nullptr);
    CHECK(package.Part("claim.xml") == nullptr);
    CHECK_EQ(Read(package, "small.xml"), std::string("small"));
    for (int i = 0; i < 5; i++) CHECK(package.Part("share" + std::to_string(i) + ".xml") == nullptr);
    CHECK(package.Part("last.xml") == nullptr);   // nothing left for it
    CHECK_EQ(Read(package, "small.xml"), std::string("small"));
    Package fresh;
    CHECK(fresh.Open(zip.bytes, nullptr));
    CHECK_EQ(Read(fresh, "last.xml"), std::string(2000, 'x'));
}

RGUI_TEST("doc.package.resolve") {
    const auto check = [](std::string_view part, std::string_view path, const char* want) {
        CHECK_EQ(ResolvePart(part, path), std::string(want));
    };
    check("word/document.xml", "media/image1.png", "word/media/image1.png");
    check("word/document.xml", "/word/media/a.png", "word/media/a.png");
    check("word/document.xml", "../docProps/core.xml", "docProps/core.xml");
    check("content.opf", "text/ch1.xhtml", "text/ch1.xhtml");
    check("", "a.xml", "a.xml");
    check("/OEBPS/x.opf", "a.xml", "OEBPS/a.xml");
    check("/x.opf", "a.xml", "a.xml");
    check("a/b/c.xhtml", "./../././d//e.css", "a/d/e.css");
    check("a/b/c.xhtml", "../../e.css", "e.css");
    check("a/b/c.xhtml", "x/../y.css", "a/b/y.css");
    check("a/b.xhtml", "My%20picture%C5%BC.png", "a/My picture\xC5\xBC.png");
    check("a/b.xhtml", "%2e%2E/c%2Fd.png", "c/d.png");
    check("a/b.xhtml", "100%.png", "a/100%.png");
    check("a/b.xhtml", "%zz%4", "a/%zz%4");
    check("a/b.xhtml", "...", "a/...");
    // Out of the package, or no name a part has.
    check("a/b.xhtml", "../../c.png", "");
    check("a/b.xhtml", "../%2e./c.png", "");
    check("a/b.xhtml", "/../c.png", "");
    check("b.xhtml", "../a/../b.png", "");
    check("a/b.xhtml", "c%00.png", "");
    check("a/b.xhtml", "c%5Cd.png", "");
    check("a/b.xhtml", "c\\d.png", "");
    check("a/b.xhtml", "", "");
    check("a/b.xhtml", "/", "");
    check("a/b.xhtml", "..", "");
    CHECK_EQ(ResolvePart("a/b", std::string("c\0d", 3)), std::string());
    // Long paths take time in line with their length.
    std::string path;
    for (int i = 0; i < 200000; i++) path += "x/../";
    CHECK_EQ(ResolvePart("a/b", path + "c"), std::string("a/c"));
}
