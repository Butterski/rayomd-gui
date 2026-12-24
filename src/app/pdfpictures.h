// SPDX-License-Identifier: Apache-2.0
// Pages of PDF files as a document's pictures (external/rayomd/docs/development/pdf_pages.md), read with the engine's own
// reader: what a dropped file is linked as, and why one is not shown, which the engine only counts.
#pragma once

#include "core/pdf_page.h"
#include "rayomd/tiny_pdf.h"

#include <atomic>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace rgui {

// Whether `source` names a PDF file by its extension, any case.
bool IsPdfName(std::string_view source);

// A picture of a PDF file's page or pages.
struct PdfPicture {
    std::string source;           // as written: "a.pdf", "a.pdf#page=3", "a.pdf#pages=2-"
    std::filesystem::path path;   // the file, there or not
};

// What a PDF built with `options` asks of the pages it takes.
TinyPdf::Internal::PdfPageRule PdfPictureRule(const TinyPdf::PdfOptions& options);

// Why the first of `pictures` that cannot be shown is not, as a clause ("offer.pdf is encrypted"); empty when all can.
// `slides`: on a slide, which shows one page a picture. The files share the memory and work of one build's (PdfFile), and
// `cancel`, if any, ends the search when it is set.
std::string PdfPictureFault(const std::vector<PdfPicture>& pictures, TinyPdf::Internal::PdfPageRule rule, bool slides,
                            const std::atomic<bool>* cancel);

// A document gets every page of a dropped file of at most this many.
constexpr int kMaxPagesLinked = 10;
struct PdfLink {
    int pages = 0;       // of the file
    bool all = false;    // each can be shown, and they are few enough
    std::string fault;   // why the first page cannot be shown, as a clause; empty when it can
};
// `bytes` of a file `name`.
PdfLink LookAtPdf(const std::string& bytes, const std::string& name);

} // namespace rgui
