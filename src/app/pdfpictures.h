// SPDX-License-Identifier: Apache-2.0
// Pages of PDF files as a document's pictures (external/rayomd/docs/development/pdf_pages.md), read with the engine's own
// reader: what a dropped file is linked as, and why one is not shown, which the engine only counts.
#pragma once

#include "core/pdf_operators.h"
#include "rayomd/tiny_pdf.h"

#include <atomic>
#include <filesystem>
#include <string>
#include <string_view>

namespace rgui {

// Whether `source` names a PDF file by its extension, any case.
bool IsPdfName(std::string_view source);

// The PDF file that a picture's `source` names, the pages after it left out: of "a.pdf", "a.pdf#page=3", "a.pdf#pages=2-".
// Empty for a source that names none.
std::string_view PdfNameIn(std::string_view source);

// What a PDF built with `options` asks of the pages it takes.
TinyPdf::Internal::PdfPageRule PdfPictureRule(const TinyPdf::PdfOptions& options);

// Why the picture `source` of pages of the PDF file `path` cannot be shown, as a clause ("offer.pdf is encrypted"); empty
// when it can. `slides`: on a slide, which shows one page a picture. `cancel`, if any, ends the search when it is set: the
// answer is then not to be shown.
std::string PdfPictureFault(std::string_view source, const std::filesystem::path& path, TinyPdf::Internal::PdfPageRule rule,
                            bool slides, const std::atomic<bool>* cancel);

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
