// SPDX-License-Identifier: Apache-2.0
// A pull reader for the XML of EPUB and DOCX parts: tags with their attributes and text as views of
// the input, nothing copied and no tree. Fails closed on markup that is not well formed as far as a
// reader must know (unclosed tags and quotes, end tags that do not match, more than kMaxDepth levels,
// a DOCTYPE with declarations); every byte is read once.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rgui::doc {

class XmlReader {
public:
    static constexpr size_t kMaxDepth = 512;
    static constexpr size_t kMaxAttributes = 128;

    enum class Token : uint8_t { Start, End, Text, Done, Error };

    explicit XmlReader(std::string_view xml, size_t at = 0) : xml_(xml), at_(at) {}

    // The next tag or text. An empty element gives Start, then End. Comments, processing
    // instructions, the XML declaration and a DOCTYPE without declarations are passed over; a CDATA
    // section is Text (Cdata() then tells that it holds no references). After Error always Error.
    Token Next();

    // Start and End: the element's qualified name ("w:p").
    std::string_view Name() const { return name_; }
    // Its name without a prefix ("p").
    std::string_view LocalName() const;
    // Start: the value of an attribute by its qualified name, as written, references included; an
    // empty view with a null pointer when it has none.
    std::string_view Attribute(std::string_view name) const;
    bool HasAttribute(std::string_view name) const { return Attribute(name).data() != nullptr; }
    struct Pair {
        std::string_view name;
        std::string_view value;
    };
    const std::vector<Pair>& Attributes() const { return attributes_; }
    // Text: as written, references included.
    std::string_view Text() const { return text_; }
    bool Cdata() const { return cdata_; }

    // Passes over text to the start tag that comes next: a part's root. False, at another token, for none.
    bool ToStart();
    // After Start: passes over the element's content and end tag. False on an error.
    bool Skip();
    // For a reader that starts inside elements (`at`): opens `tag` as its start tag would have. The view must
    // last as long as the reader.
    void Enter(std::string_view tag) { open_.push_back(tag); }
    // Elements open: 1 inside the root.
    size_t Depth() const { return open_.size(); }
    // Where the token just given starts, and where the next one does.
    size_t TokenAt() const { return tokenAt_; }
    size_t At() const { return at_; }

private:
    Token Fail();
    Token ReadTag();
    bool SkipMarkup();

    std::string_view xml_;
    size_t at_ = 0;
    size_t tokenAt_ = 0;
    std::string_view name_;
    std::string_view text_;
    std::vector<Pair> attributes_;
    std::vector<std::string_view> open_;
    bool pendingEnd_ = false;   // an empty element's End comes next
    bool cdata_ = false;
    bool failed_ = false;
};

// Appends `text` with its character references decoded: the five of XML, HTML's &nbsp;, and numeric
// ones; one that names no character is kept as written. Bytes that are not UTF-8 become U+FFFD.
void AppendDecoded(std::string& out, std::string_view text);
std::string Decoded(std::string_view text);

// Appends a scalar value as UTF-8.
void AppendUtf8(std::string& out, uint32_t codePoint);

// Numbers as attribute values hold them; `fallback` for anything else.
int ToInt(std::string_view text, int fallback = 0);
// "12", "-1.5", ".5e1": the number at the start of `text`; `length` gets the bytes it took, 0 for none.
double ToDouble(std::string_view text, size_t* length = nullptr);

} // namespace rgui::doc
