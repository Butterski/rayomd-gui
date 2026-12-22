// SPDX-License-Identifier: Apache-2.0
// A ZIP's directory and parts, and the XML of each part: a part's bytes do not depend on what was read
// before it, the reader's tokens follow one another within the part, and decoded text is UTF-8.
#include "harness.h"

#include "common/text_utils.h"
#include "doc/package.h"
#include "doc/xml.h"

#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace rgui::fuzz {
namespace {

// Bytes of parts an input is checked with: more take time and tell nothing new.
constexpr size_t kEnough = size_t(32) << 20;

void CheckUtf8(std::string_view text) {
    uint32_t cp = 0;
    size_t length = 0;
    for (size_t i = 0; i < text.size(); i += length) {
        if (static_cast<uint8_t>(text[i]) < 0x80) length = 1;
        else if (!RayoMd::Text::DecodeUtf8(text, i, cp, length)) Fail("decoded text is not UTF-8");
    }
}

// Whether `view` lies in `xml` between `begin` and `end`.
void CheckWithin(std::string_view xml, std::string_view view, size_t begin, size_t end) {
    if (view.data() < xml.data() + begin || view.data() + view.size() > xml.data() + end) {
        Fail("a token's bytes lie outside it");
    }
}

void CheckXml(std::string_view xml) {
    using Token = doc::XmlReader::Token;
    doc::XmlReader reader(xml);
    std::string decoded;
    size_t end = 0;
    for (;;) {
        const Token token = reader.Next();
        if (token == Token::Error) {
            if (reader.Next() != Token::Error) Fail("a token after an error");
            return;
        }
        if (reader.TokenAt() < end || reader.At() < reader.TokenAt() || reader.At() > xml.size()) Fail("tokens overlap");
        end = reader.At();
        if (token == Token::Done) {
            if (reader.Depth() != 0) Fail("done inside an element");
            return;
        }
        if (reader.Depth() > doc::XmlReader::kMaxDepth) Fail("too deep");
        decoded.clear();
        if (token == Token::Text) {
            CheckWithin(xml, reader.Text(), reader.TokenAt(), end);
            doc::AppendDecoded(decoded, reader.Text());
        } else if (token == Token::Start) {
            CheckWithin(xml, reader.Name(), reader.TokenAt(), end);
            if (reader.Attributes().size() > doc::XmlReader::kMaxAttributes) Fail("too many attributes");
            for (const auto& pair : reader.Attributes()) {
                CheckWithin(xml, pair.name, reader.TokenAt(), end);
                CheckWithin(xml, pair.value, reader.TokenAt(), end);
                doc::AppendDecoded(decoded, pair.value);
            }
        }
        CheckUtf8(decoded);
    }
}

bool IsXml(std::string_view name) {
    for (const std::string_view extension : {".xml", ".rels", ".xhtml", ".opf"}) {
        if (name.size() >= extension.size() && name.substr(name.size() - extension.size()) == extension) return true;
    }
    return false;
}

} // namespace

int FuzzPackage(const uint8_t* data, size_t size) {
    const std::string bytes(reinterpret_cast<const char*>(data), size);
    doc::Package package;
    std::string error;
    if (!package.Open(bytes, &error)) {
        if (error.empty() || !package.Names().empty()) Fail("a refused package has names or no error");
        return 0;
    }
    if (package.Names().size() > doc::Package::kMaxEntries) Fail("too many entries");
    size_t total = 0;
    for (const std::string& name : package.Names()) {
        if (name.empty() || name.find('\\') != std::string::npos || name.back() == '/') Fail("a name no part has");
        if (!package.Has(name)) Fail("a name without its part");
        const auto part = package.Part(name);
        if (package.Part(name) != part) Fail("a second read differs");
        if (!part) continue;
        if (part->size() > doc::Package::kMaxPartBytes) Fail("a part past its limit");
        total += part->size();
        if (total > kEnough) return 0;
        if (IsXml(name)) CheckXml(*part);
        const std::string resolved = doc::ResolvePart(name, *part);
        if (!resolved.empty() && resolved.front() == '/') Fail("a resolved path from the root");
    }
    // Read from the last to the first; what is inflated here stays far from the limit of all parts.
    doc::Package backwards;
    if (!backwards.Open(bytes, nullptr)) Fail("a second open differs");
    for (size_t i = package.Names().size(); i-- > 0;) {
        const auto part = package.Part(package.Names()[i]);
        if (!part) continue;
        const auto again = backwards.Part(package.Names()[i]);
        if (!again || *again != *part) Fail("a part depends on the order of reading");
    }
    return 0;
}

} // namespace rgui::fuzz
