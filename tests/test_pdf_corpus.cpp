// SPDX-License-Identifier: Apache-2.0
// The preview renderer against poppler (pdftocairo) over pages of other programs' PDF files.
//
// RGUI_PDF_CORPUS names a folder of PDF files. The first page of each goes through the engine as a
// document that shows it (`![a](x.pdf)`), so the renderer sees what the app gives it; with
// RGUI_PDF_CORPUS_BUILT=1 the files are such documents already. RGUI_PDF_CORPUS_OUT (default:
// the build's corpus/) gets what was made:
//   built/x.pdf    the engine's document
//   poppler/x.png  poppler's page at 96 dpi, made again only when the document is newer
//   pages.tsv      a line a page: name, mean difference, percent of squares far off, the
//                  processor's milliseconds for a first and for the best later render at
//                  1,200 px, what was not drawn
//   worst.png      the worst pages, a row of ours, poppler's and the difference for each
// Without RGUI_PDFTOCAIRO only the times and what was not drawn are there.
#include "runner.h"

#include "pdf_compare.h"
#include "pdf_testing.h"

#include "common/file_io.h"
#include "gfx/png_write.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using rgui::gfx::Image;
using rgui::pdftest::Difference;

constexpr int kTimedWidth = 1200;
// A page of whole pixels at 96 dpi, near A4: both renderers then have the same scale.
constexpr double kPageWidth = 595.5, kPageHeight = 841.5;
constexpr int kPageWidthPx = 794;

struct Page {
    std::string name;
    std::string pdf;       // the path of the document that shows it
    bool built = false;
    bool compared = false;
    Difference difference;
    double firstMs = 0;
    double laterMs = 0;
    std::vector<std::string> unknown;
};

// Processor time since `start`: what others do on the machine counts little.
double MsSince(std::clock_t start) {
    return 1000.0 * static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC;
}

std::string Variable(const char* name, const std::string& fallback) {
    const char* value = std::getenv(name);
    return value && *value ? value : fallback;
}

// The document that shows the first page of `source`; false when the engine refuses the page.
bool BuildDocument(const fs::path& source, const std::string& target) {
    TinyPdf::PdfOptions options;
    options.sourcePath = (source.parent_path() / "page.md").string();
    options.pageSize = {kPageWidth, kPageHeight};
    std::string pdf;
    const TinyPdf::BuildResult result = TinyPdf::BuildPdf("![a](<" + source.filename().string() + ">)\n", options, pdf);
    return result.Ok() && result.failedImages == 0 && RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8(target), pdf);
}

// Poppler's picture of each page, on several threads: most of the run's time.
void DrawReferences(const std::string& tool, const std::vector<Page>& pages, const fs::path& folder) {
    std::atomic<size_t> next{0};
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < std::clamp(std::thread::hardware_concurrency(), 1u, 6u); i++) {
        threads.emplace_back([&] {
            for (size_t at = next++; at < pages.size(); at = next++) {
                if (!pages[at].built) continue;
                const std::string prefix = (folder / pages[at].name).string();
                std::error_code missing;
                const auto drawn = fs::last_write_time(prefix + ".png", missing);
                if (!missing && drawn >= fs::last_write_time(pages[at].pdf, missing)) continue;
                const std::string command = "\"" + tool + "\" -png -r 96 -f 1 -l 1 -singlefile \"" + pages[at].pdf + "\" \"" +
                                            prefix + "\" 2>/dev/null";
                if (std::system(command.c_str()) != 0) fs::remove(prefix + ".png", missing);
            }
        });
    }
    for (std::thread& thread : threads) thread.join();
}

// `image` at half its size into `sheet`, its top left corner at (x, y).
void Shrink(const Image& image, Image& sheet, int x, int y) {
    const Image half = rgui::pdf::ReduceImage(image, 1);
    const int columns = std::min(half.width, sheet.width - x), rows = std::min(half.height, sheet.height - y);
    for (int row = 0; row < rows; row++) {
        const auto from = half.pixels.begin() + static_cast<std::ptrdiff_t>(row) * half.width;
        std::copy(from, from + columns, sheet.AsSurface().Row(y + row) + x);
    }
}

// Three times how far two pictures are apart, dark where they differ.
Image Distance(const Image& a, const Image& b) {
    Image out = a;
    for (int y = 0; y < a.height; y++) {
        for (int x = 0; x < a.width; x++) {
            uint32_t& p = out.pixels[static_cast<size_t>(y) * static_cast<size_t>(a.width) + static_cast<size_t>(x)];
            const uint32_t q = x < b.width && y < b.height
                                   ? b.pixels[static_cast<size_t>(y) * static_cast<size_t>(b.width) + static_cast<size_t>(x)]
                                   : 0xFFFFFFFFu;
            uint32_t shown = 0xFF;
            for (int shift = 16; shift >= 0; shift -= 8) {
                const int d = static_cast<int>(p >> shift & 255) - static_cast<int>(q >> shift & 255);
                shown = shown << 8 | static_cast<uint32_t>(255 - std::min(255, 3 * std::abs(d)));
            }
            p = shown;
        }
    }
    return out;
}

// The time of `page` at 1,200 px: the first render with empty caches (but for the process's
// glyphs), and the best of three later ones.
void Time(const rgui::pdf::PdfFile& file, Page& page) {
    rgui::pdf::ImageCache images;
    rgui::pdf::FontCache fonts;
    const rgui::pdf::RenderEnvironment environment{&rgui::pdftest::TestFontIndex(), &images, &fonts};
    for (int run = 0; run < 4; run++) {
        const auto image = rgui::pdf::NewRecycledImage();
        const std::clock_t start = std::clock();
        CHECK(rgui::pdf::RenderPage(file, 0, kTimedWidth, *image, nullptr, environment));
        const double ms = MsSince(start);
        if (run == 0) page.firstMs = ms;
        page.laterMs = run <= 1 ? ms : std::min(page.laterMs, ms);
    }
}

double Percentile(std::vector<double> values, double share) {
    if (values.empty()) return 0;
    std::sort(values.begin(), values.end());
    return values[static_cast<size_t>(share * static_cast<double>(values.size() - 1))];
}

} // namespace

RGUI_TEST("pdf.corpus") {
    const fs::path corpus = Variable("RGUI_PDF_CORPUS", "");
    if (corpus.empty()) {
        std::printf("skip pdf.corpus: RGUI_PDF_CORPUS not set\n");
        return;
    }
    const bool built = Variable("RGUI_PDF_CORPUS_BUILT", "0") == "1";
    const std::string tool = Variable("RGUI_PDFTOCAIRO", "");
    const fs::path out = Variable("RGUI_PDF_CORPUS_OUT", std::string(rgui::test::BuildDir()) + "/corpus");
    fs::create_directories(out / "built");
    fs::create_directories(out / "poppler");

    std::vector<Page> pages;
    for (const fs::directory_entry& entry : fs::directory_iterator(corpus)) {
        if (entry.path().extension() != ".pdf") continue;
        Page page;
        page.name = entry.path().stem().string();
        page.pdf = built ? entry.path().string() : (out / "built" / entry.path().filename()).string();
        std::error_code missing;
        page.built = built || fs::exists(page.pdf, missing) || BuildDocument(entry.path(), page.pdf);
        if (!page.built) std::printf("corpus %s: the engine shows no page of it\n", page.name.c_str());
        pages.push_back(std::move(page));
    }
    std::sort(pages.begin(), pages.end(), [](const Page& a, const Page& b) { return a.name < b.name; });
    if (!tool.empty()) DrawReferences(tool, pages, out / "poppler");

    const auto draw = [](const Page& page, Image& image, rgui::pdf::RenderStats* stats) {
        std::string bytes;
        if (!RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(page.pdf), 1u << 30, bytes)) return std::shared_ptr<const rgui::pdf::PdfFile>();
        const auto file = rgui::pdf::PdfFile::Parse(std::move(bytes), nullptr);
        if (file) CHECK(rgui::pdf::RenderPage(*file, 0, kPageWidthPx, image, stats, rgui::pdftest::TestEnvironment()));
        return file;
    };
    std::map<std::string, int> missing;
    std::vector<double> first, later, means;
    for (Page& page : pages) {
        if (!page.built) continue;
        Image ours, theirs;
        rgui::pdf::RenderStats stats;
        const auto file = draw(page, ours, &stats);
        CHECK(file != nullptr);
        if (!file) continue;
        page.compared = rgui::pdftest::ReadPng((out / "poppler" / (page.name + ".png")).string(), theirs) &&
                        rgui::pdftest::Compare(ours, theirs, page.difference);
        Time(*file, page);
        page.unknown = std::move(stats.unknown);
        for (const std::string& what : page.unknown) missing[what]++;
        first.push_back(page.firstMs);
        later.push_back(page.laterMs);
        if (page.compared) means.push_back(page.difference.mean);
    }

    std::string table = "name\tmean\tfar\tfirst_ms\tlater_ms\tunknown\n";
    for (const Page& page : pages) {
        if (!page.built) continue;
        char numbers[128];
        std::snprintf(numbers, sizeof numbers, "\t%.4f\t%.4f\t%.3f\t%.3f\t", page.compared ? page.difference.mean : -1.0,
                      page.compared ? page.difference.farPercent : -1.0, page.firstMs, page.laterMs);
        table += page.name + numbers;
        for (const std::string& what : page.unknown) table += what + ' ';
        table += '\n';
    }
    CHECK(RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((out / "pages.tsv").string()), table));

    std::vector<std::pair<int, std::string>> order;
    for (const auto& [what, count] : missing) order.push_back({-count, what});
    std::sort(order.begin(), order.end());
    for (const auto& [count, what] : order) std::printf("corpus not drawn: %4d pages %s\n", -count, what.c_str());
    std::printf("corpus: %zu pages, %zu compared: mean difference %.3f, median %.3f, 95th percentile %.3f, worst %.3f\n",
                first.size(), means.size(), [&] {
                    double sum = 0;
                    for (const double mean : means) sum += mean;
                    return means.empty() ? 0 : sum / static_cast<double>(means.size());
                }(), Percentile(means, 0.5), Percentile(means, 0.95), Percentile(means, 1));
    std::printf("corpus at %d px, ms of processor time: first render median %.2f, 95th percentile %.2f, worst %.2f; later %.2f, %.2f, %.2f\n",
                kTimedWidth, Percentile(first, 0.5), Percentile(first, 0.95), Percentile(first, 1), Percentile(later, 0.5),
                Percentile(later, 0.95), Percentile(later, 1));

    // The worst pages side by side.
    constexpr size_t kShown = 16;
    std::vector<const Page*> worst;
    for (const Page& page : pages) {
        if (page.compared) worst.push_back(&page);
    }
    std::sort(worst.begin(), worst.end(),
              [](const Page* a, const Page* b) { return a->difference.mean > b->difference.mean; });
    worst.resize(std::min(worst.size(), kShown));
    if (worst.empty()) return;
    constexpr int kRow = static_cast<int>(kPageHeight * 96 / 72) / 2 + 8, kColumn = kPageWidthPx / 2 + 8;
    Image sheet;
    sheet.width = 6 * kColumn;
    sheet.height = static_cast<int>((worst.size() + 1) / 2) * kRow;
    sheet.pixels.assign(static_cast<size_t>(sheet.width) * static_cast<size_t>(sheet.height), 0xFF808080u);
    for (size_t i = 0; i < worst.size(); i++) {
        Image ours, theirs;
        draw(*worst[i], ours, nullptr);
        if (!rgui::pdftest::ReadPng((out / "poppler" / (worst[i]->name + ".png")).string(), theirs)) continue;
        const int x = static_cast<int>(i % 2) * 3 * kColumn, y = static_cast<int>(i / 2) * kRow;
        Shrink(ours, sheet, x, y);
        Shrink(theirs, sheet, x + kColumn, y);
        Shrink(Distance(ours, theirs), sheet, x + 2 * kColumn, y);
        std::printf("corpus worst %2zu: %s, mean %.3f, far %.2f %%\n", i + 1, worst[i]->name.c_str(),
                    worst[i]->difference.mean, worst[i]->difference.farPercent);
    }
    CHECK(rgui::gfx::WritePng(out / "worst.png", sheet.AsSurface()));
}
