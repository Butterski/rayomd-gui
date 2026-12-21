// SPDX-License-Identifier: Apache-2.0
// An EPUB's parts: those the engine writes for Markdown (the first byte even), or a chapter of any bytes, its
// style sheet after a NUL. Each is read, then read again by the same reader with a change in its middle, which
// must give what a new reader gives.
#include "harness.h"

#include "doc/epub_reader.h"
#include "doc_testing.h"

#include "core/epub.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace rgui::fuzz {

namespace {

using Parts = std::vector<std::pair<std::string, std::string>>;

Parts FromMarkdown(const std::string& markdown) {
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    Parts parts;
    if (!TinyPdf::Internal::BuildEpubEntries(markdown, TinyPdf::PdfOptions(), entries)) return parts;
    for (const auto& entry : entries) parts.push_back({entry.name, entry.Bytes()});
    return parts;
}

// Between paragraphs enough for several chunks.
Parts FromChapter(const std::string& xhtml, const std::string& css) {
    static const std::string* const kFiller = [] {
        auto* filler = new std::string;
        for (int i = 0; i < 400; i++) *filler += "<p>Paragraph " + std::to_string(i) + " <i>of text</i> between.</p>\n";
        return filler;
    }();
    return {{"META-INF/container.xml", "<container><rootfiles><rootfile full-path=\"p.opf\"/></rootfiles></container>"},
            {"p.opf", "<package><manifest><item id=\"a\" href=\"a.xhtml\" media-type=\"application/xhtml+xml\"/></manifest>"
                      "<spine><itemref idref=\"a\"/></spine></package>"},
            {"s.css", css},
            {"a.xhtml", "<html><head><link rel=\"stylesheet\" href=\"s.css\"/></head><body><div>" + *kFiller + xhtml + *kFiller + *kFiller +
                            "</div></body></html>"}};
}

std::shared_ptr<const doc::Flow> Read(doc::EpubReader& reader, const Parts& parts, bool notes) {
    doc::Package package;
    for (const auto& part : parts) package.Add(part.first, std::make_shared<const std::string>(part.second));
    std::shared_ptr<const doc::Flow> flow = reader.Read(package, notes, nullptr);
    if (!flow) return flow;
    const std::string problem = test::CheckFlow(*flow);
    if (!problem.empty()) Fail(problem.c_str());
    return flow;
}

} // namespace

int FuzzEpub(const uint8_t* data, size_t size) {
    if (size == 0) return 0;
    std::string text(reinterpret_cast<const char*>(data) + 1, size - 1);
    const bool markdown = data[0] % 2 == 0;
    std::string css;
    if (!markdown) {
        const size_t nul = text.find('\0');
        if (nul != std::string::npos) {
            css = text.substr(nul + 1);
            text.resize(nul);
        }
    }
    const auto make = [&] { return markdown ? FromMarkdown(text) : FromChapter(text, css); };
    const Parts first = make();
    // The first byte says how the middle changes.
    const size_t middle = text.size() / 2;
    switch (data[0] / 2 % 4) {
    case 0: text.insert(middle, "x"); break;
    case 1: text.erase(middle, 7); break;
    case 2: text.insert(middle, markdown ? "\n\n# a\n\n" : "<p id=\"i\">a</p>"); break;
    default: text.insert(middle, text.substr(middle / 2, 200)); break;
    }
    const Parts second = make();
    doc::EpubReader reader;
    Read(reader, first, false);
    const std::shared_ptr<const doc::Flow> again = Read(reader, second, false);
    doc::EpubReader other;
    const std::shared_ptr<const doc::Flow> fresh = Read(other, second, false);
    if (!again != !fresh) Fail("one of two readers read it");
    if (again && test::DumpFlow(*again) != test::DumpFlow(*fresh)) Fail("a second reading differs from a new reader's");
    Read(other, first, true);
    return 0;
}

} // namespace rgui::fuzz
