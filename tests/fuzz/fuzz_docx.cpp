// SPDX-License-Identifier: Apache-2.0
// A DOCX's parts: those the engine writes for Markdown (the first byte even), or a word/document.xml whose body
// is any bytes, in a fixed package. Each is read, then read again by the same reader with a change in its middle,
// which must give what a new reader gives; and written as Markdown, which the engine must take.
#include "harness.h"

#include "doc/docx_reader.h"
#include "doc/markdown.h"
#include "doc_testing.h"

#include "common/text_utils.h"
#include "core/docx.h"
#include "core/markdown_parser.h"

#include <string>
#include <utility>
#include <vector>

namespace rgui::fuzz {

namespace {

using Parts = std::vector<std::pair<std::string, std::string>>;

// The viewer's build, which starts no helper thread for the body.
Parts FromMarkdown(const std::string& markdown) {
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    Parts parts;
    TinyPdf::Internal::DocxSource source;
    if (!TinyPdf::Internal::BuildDocxEntriesWithSource(markdown, TinyPdf::PdfOptions(), entries, source)) return parts;
    for (const auto& entry : entries) parts.push_back({entry.name, entry.Bytes()});
    return parts;
}

Parts FromBody(const std::string& body) {
    static const std::string* const kFiller = [] {
        auto* filler = new std::string;
        for (int i = 0; i < 250; i++) *filler += "<w:p><w:r><w:t>Paragraph " + std::to_string(i) + " between.</w:t></w:r></w:p>";
        return filler;
    }();
    static const char kStyles[] =
        "<w:styles><w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"N\"><w:name w:val=\"Normal\"/></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"H\"><w:name w:val=\"heading 1\"/><w:rPr><w:b/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Q\"><w:name w:val=\"Quote\"/><w:pPr><w:pBdr><w:left w:val=\"single\" w:sz=\"18\" w:color=\"0A69D9\"/></w:pBdr></w:pPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"C\"><w:name w:val=\"Source Code\"/><w:pPr><w:shd w:fill=\"EEEEEE\"/></w:pPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"E\"><w:name w:val=\"endnote text\"/></w:style>"
        "<w:style w:type=\"table\" w:styleId=\"T\"><w:name w:val=\"Grid\"/><w:tblPr><w:tblBorders><w:insideH w:val=\"single\" w:sz=\"4\"/></w:tblBorders></w:tblPr>"
        "<w:tblStylePr w:type=\"firstRow\"><w:rPr><w:b/></w:rPr></w:tblStylePr></w:style></w:styles>";
    static const char kNumbering[] =
        "<w:numbering><w:abstractNum w:abstractNumId=\"0\"><w:lvl w:ilvl=\"0\"><w:numFmt w:val=\"bullet\"/><w:lvlText w:val=\"o\"/><w:pPr><w:ind w:left=\"720\"/></w:pPr></w:lvl>"
        "<w:lvl w:ilvl=\"1\"><w:start w:val=\"3\"/><w:numFmt w:val=\"decimal\"/><w:lvlText w:val=\"%2.\"/><w:pPr><w:ind w:left=\"1440\"/></w:pPr></w:lvl></w:abstractNum>"
        "<w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num><w:num w:numId=\"2\"><w:abstractNumId w:val=\"0\"/><w:lvlOverride w:ilvl=\"1\"><w:startOverride w:val=\"7\"/></w:lvlOverride></w:num></w:numbering>";
    return {{"word/document.xml", "<w:document><w:body>" + *kFiller + body + *kFiller + *kFiller + "<w:sectPr/></w:body></w:document>"},
            {"word/styles.xml", kStyles},
            {"word/numbering.xml", kNumbering},
            {"word/_rels/document.xml.rels", "<Relationships><Relationship Id=\"n\" Type=\"x/footnotes\" Target=\"footnotes.xml\"/><Relationship Id=\"e\" Type=\"x/endnotes\" Target=\"footnotes.xml\"/>"
                                             "<Relationship Id=\"i\" Type=\"x/image\" Target=\"media/i.png\"/><Relationship Id=\"l\" Type=\"x/hyperlink\" Target=\"https://x.org/(a\" TargetMode=\"External\"/></Relationships>"},
            {"word/footnotes.xml", "<w:footnotes><w:footnote w:id=\"1\">" + body + "</w:footnote><w:footnote w:id=\"2\"><w:p><w:r><w:footnoteRef/><w:t>two</w:t></w:r></w:p></w:footnote></w:footnotes>"},
            {"word/media/i.png", "\x89PNG\r\n\x1a\nxxxx"}};
}

std::shared_ptr<const doc::Flow> Read(doc::DocxReader& reader, const Parts& parts) {
    doc::Package package;
    for (const auto& part : parts) package.Add(part.first, std::make_shared<const std::string>(part.second));
    std::shared_ptr<const doc::Flow> flow = reader.Read(package, {}, {}, nullptr);
    if (!flow) return flow;
    const std::string problem = test::CheckFlow(*flow);
    if (!problem.empty()) Fail(problem.c_str());
    return flow;
}

void CheckMarkdown(const doc::Flow& flow) {
    const doc::MarkdownDocument document = doc::ToMarkdown(flow);
    const std::string_view text = document.text;
    for (size_t at = 0; at < text.size();) {
        uint32_t cp = 0;
        size_t length = 1;
        if (static_cast<unsigned char>(text[at]) >= 0x80 && !RayoMd::Text::DecodeUtf8(text, at, cp, length)) Fail("Markdown that is not UTF-8");
        at += length;
    }
    for (const doc::MarkdownDocument::Picture& picture : document.pictures) {
        if (!picture.bytes || text.find(picture.name) == std::string_view::npos) Fail("a picture the Markdown does not show");
    }
    TinyPdf::Internal::Footnotes notes;
    TinyPdf::Internal::ParseMarkdown(document.text, &notes);
}

} // namespace

int FuzzDocx(const uint8_t* data, size_t size) {
    if (size == 0) return 0;
    std::string text(reinterpret_cast<const char*>(data) + 1, size - 1);
    const bool markdown = data[0] % 2 == 0;
    const auto make = [&] { return markdown ? FromMarkdown(text) : FromBody(text); };
    const Parts first = make();
    // The first byte says how the middle changes.
    const size_t middle = text.size() / 2;
    switch (data[0] / 2 % 4) {
    case 0: text.insert(middle, "x"); break;
    case 1: text.erase(middle, 7); break;
    case 2: text.insert(middle, markdown ? "\n\n# a\n\n" : "<w:p><w:r><w:t>a</w:t></w:r></w:p>"); break;
    default: text.insert(middle, text.substr(middle / 2, 200)); break;
    }
    const Parts second = make();
    doc::DocxReader reader;
    if (const std::shared_ptr<const doc::Flow> flow = Read(reader, first)) CheckMarkdown(*flow);
    const std::shared_ptr<const doc::Flow> again = Read(reader, second);
    doc::DocxReader other;
    const std::shared_ptr<const doc::Flow> fresh = Read(other, second);
    if (!again != !fresh) Fail("one of two readers read it");
    if (again && test::DumpFlow(*again) != test::DumpFlow(*fresh)) Fail("a second reading differs from a new reader's");
    return 0;
}

} // namespace rgui::fuzz
