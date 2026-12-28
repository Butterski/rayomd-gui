// SPDX-License-Identifier: Apache-2.0
// The processor time of drawing pages again with warm caches, what scrolling and an edit elsewhere
// cost: tester.md's pages, one of every WinAnsi character, and those of the PDF files RGUI_PDF_BENCH names
// (separated by colons), at 1,200 px, the best of RGUI_PDF_BENCH_ROUNDS (20), and a checksum of the pixels,
// by which two builds are seen to draw the same. For instruction counts, one round under
//   valgrind --tool=callgrind --toggle-collect='*DrawWarmPage*' rayomd-gui-tests bench.pdf_pages
// less those of memset (`rep stosb`, counted by the byte): the white of the pages, more than half of them all.
#include "runner.h"

#include "pdf_testing.h"

#include "common/file_io.h"
#include "gfx/crc32.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

namespace rgui::pdftest {

__attribute__((noinline)) bool DrawWarmPage(const pdf::PdfFile& file, int page, const pdf::RenderEnvironment& environment) {
    const auto image = pdf::NewRecycledImage();
    return pdf::RenderPage(file, page, 1200, *image, nullptr, environment);
}

namespace {

void BenchPages(const std::string& name, std::string bytes, int rounds) {
    const auto file = pdf::PdfFile::Parse(std::move(bytes), nullptr);
    CHECK(file != nullptr);
    if (!file) return;
    double sum = 0;
    for (int page = 0; page < file->PageCount(); page++) {
        gfx::Image first;
        CHECK(pdf::RenderPage(*file, page, 1200, first, nullptr, TestEnvironment()));
        double best = 1e9;
        for (int round = 0; round < rounds; round++) {
            const std::clock_t start = std::clock();
            CHECK(DrawWarmPage(*file, page, TestEnvironment()));
            best = std::min(best, 1000.0 * static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC);
        }
        sum += best;
        std::printf("bench %s page %d: %.3f ms, pixels %08x\n", name.c_str(), page + 1, best,
                    rgui_crc32(0, first.pixels.data(), first.pixels.size() * sizeof(uint32_t)));
    }
    std::printf("bench %s: %.3f ms\n", name.c_str(), sum);
}

} // namespace

RGUI_TEST("bench.pdf_pages") {
    const char* const wanted = std::getenv("RGUI_PDF_BENCH_ROUNDS");
    const int rounds = std::max(1, wanted ? std::atoi(wanted) : 20);
    std::string tester;
    CHECK(RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(TesterMarkdownPath()), 1u << 24, tester));
    TinyPdf::PdfOptions options;
    options.sourcePath = TesterMarkdownPath();
    BenchPages("tester.md", BuildPreview(tester, options), rounds);
    // Every character of the standard fonts, of which tester.md has a few.
    options.sourcePath = std::string(rgui::test::SourceDir()) + "/tests/corpus/winansi.md";
    std::string characters;
    CHECK(RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(options.sourcePath), 1u << 24, characters));
    BenchPages("winansi.md", BuildPreview(characters, options), rounds);
    const char* const list = std::getenv("RGUI_PDF_BENCH");
    std::string files = list ? list : "";
    while (!files.empty()) {
        const size_t end = std::min(files.find(':'), files.size());
        const std::string path = files.substr(0, end);
        files.erase(0, end + 1);
        std::string bytes;
        CHECK(RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(path), 1u << 28, bytes));
        BenchPages(path.substr(path.rfind('/') + 1), std::move(bytes), rounds);
    }
}

} // namespace rgui::pdftest
