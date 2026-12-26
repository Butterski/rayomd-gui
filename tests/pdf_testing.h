// SPDX-License-Identifier: Apache-2.0
// Helpers of the renderer tests: PDFs built by the engine or by hand, and the render environment
// the tests share.
#pragma once

#include "runner.h"

#include "common/file_io.h"
#include "core/flate.h"
#include "pdf/renderer.h"
#include "rayomd/tiny_pdf.h"
#include "text/fontindex.h"

#include <cstdio>
#include <string>
#include <vector>

namespace rgui::pdftest {

// One font index of the system's fonts for every renderer test, scanned on first use.
inline const text::FontIndex& TestFontIndex() {
    static text::FontIndex index;
    index.Wait();
    return index;
}

// The test environment: TestFontIndex() and caches of its own.
inline const pdf::RenderEnvironment& TestEnvironment() {
    static pdf::ImageCache images;
    static pdf::FontCache fonts;
    static const pdf::RenderEnvironment environment{&TestFontIndex(), &images, &fonts};
    return environment;
}

// The preview's PDF of `markdown`, as the app builds previews: uncompressed. Empty on failure.
inline std::string BuildPreview(const std::string& markdown, TinyPdf::PdfOptions options = {}) {
    options.compress = false;
    std::string pdf;
    if (!TinyPdf::BuildPdf(markdown, options, pdf).Ok()) pdf.clear();
    return pdf;
}

// The engine's tester.md, its path.
inline std::string TesterMarkdownPath() {
    return std::string(test::SourceDir()) + "/external/rayomd/tester.md";
}

// tester.md `copies` times over without its page breaks: every kind of block, about 2,000
// points of A4 page a copy (8 copies fill a page 14,400 points tall). Empty when unreadable.
inline std::string LongMarkdown(int copies) {
    std::string tester;
    if (!RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(TesterMarkdownPath()), 1u << 24, tester)) return {};
    for (const char* marker : {"\\pagebreak", "<!-- pagebreak -->"}) {
        for (size_t at = tester.find(marker); at != std::string::npos; at = tester.find(marker, at)) {
            tester.erase(at, std::string(marker).size());
        }
    }
    std::string out;
    for (int i = 0; i < copies; i++) out += tester + "\n\n";
    return out;
}

// `data` as a zlib stream (FlateDecode).
inline std::string Compress(const std::string& data) {
    std::vector<uint8_t> out(RayoMd::Flate::ZlibBound(data.size()));
    RayoMd::Flate::Scratch scratch;
    const size_t n = RayoMd::Flate::ZlibCompress(data, out.data(), scratch);
    return std::string(reinterpret_cast<const char*>(out.data()), n);
}

// A stream object's body.
inline std::string Stream(const std::string& data, const std::string& extra = "") {
    return "<< /Length " + std::to_string(data.size()) + extra + " >>\nstream\n" + data + "\nendstream";
}

// Objects 1..n with these bodies, a classic cross-reference table and a trailer with /Root 1 0 R.
inline std::string MakePdf(const std::vector<std::string>& bodies) {
    std::string out = "%PDF-1.7\n";
    std::vector<size_t> offsets;
    for (size_t i = 0; i < bodies.size(); i++) {
        offsets.push_back(out.size());
        out += std::to_string(i + 1) + " 0 obj\n" + bodies[i] + "\nendobj\n";
    }
    const size_t xref = out.size();
    out += "xref\n0 " + std::to_string(bodies.size() + 1) + "\n0000000000 65535 f \n";
    for (size_t offset : offsets) {
        char entry[32];
        std::snprintf(entry, sizeof entry, "%010zu 00000 n \n", offset);
        out += entry;
    }
    out += "trailer\n<< /Size " + std::to_string(bodies.size() + 1) + " /Root 1 0 R >>\nstartxref\n" +
           std::to_string(xref) + "\n%%EOF\n";
    return out;
}

// A one-page PDF: the page's MediaBox [0 0 width height], its /Resources dictionary `resources`
// and content `content`; objects 5 on are `extra` (refer to them as "5 0 R", ...).
inline std::string PagePdf(const std::string& content, const std::string& resources = "<< >>", double width = 100,
                           double height = 100, const std::vector<std::string>& extra = {}) {
    char box[96];
    std::snprintf(box, sizeof box, "[0 0 %g %g]", width, height);
    std::vector<std::string> bodies = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox " + std::string(box) + " /Resources " + resources +
            " /Contents 4 0 R >>",
        Stream(content)};
    bodies.insert(bodies.end(), extra.begin(), extra.end());
    return MakePdf(bodies);
}

// Whether the system has no face for Helvetica; says that `test` is skipped then.
inline bool NoHelvetica(const char* test) {
    const auto file = pdf::PdfFile::Parse(
        PagePdf("BT /F1 10 Tf (H) Tj ET",
                "<< /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >>"), nullptr);
    gfx::Image image;
    pdf::RenderStats stats;
    if (file) pdf::RenderPage(*file, 0, 20, image, &stats, TestEnvironment());
    for (const std::string& what : stats.unknown) {
        if (what != "font:no-substitute:Helvetica") continue;
        std::printf("skip %s: no face for Helvetica (Liberation Sans, Arimo, ...)\n", test);
        return true;
    }
    return false;
}

} // namespace rgui::pdftest
