// SPDX-License-Identifier: Apache-2.0
#include "app/pdfpictures.h"

#include "app/safefile.h"
#include "common/file_io.h"
#include "core/image_source.h"
#include "core/pdf_page_row.h"

#include <algorithm>
#include <memory>
#include <vector>
#include <utility>

namespace rgui {
namespace {

using TinyPdf::Internal::PdfFile;
using TinyPdf::Internal::PdfPageRange;
using TinyPdf::Internal::PdfPageRule;
using Account = std::shared_ptr<RayoPdf::Account>;

// PdfFile asks a plain function.
thread_local const std::atomic<bool>* t_cancel = nullptr;
bool Cancelled() { return t_cancel && t_cancel->load(std::memory_order_relaxed); }

// Why no page of the file `name` can be shown; else `file` is open and this is empty.
std::string OpenFault(const std::string& bytes, const std::string& name, PdfPageRule rule, const Account& account,
                      std::shared_ptr<PdfFile>& file) {
    if (bytes.size() > TinyPdf::Internal::kMaxImageBytes) return name + " is larger than 32 MiB";
    if (!TinyPdf::Internal::LooksLikePdf(bytes)) return name + " is no PDF file";
    file = PdfFile::Open(std::make_shared<const std::vector<uint8_t>>(bytes.begin(), bytes.end()), rule, account, Cancelled);
    if (file) return {};
    if (rule != PdfPageRule::Any && PdfFile::Open(std::make_shared<const std::vector<uint8_t>>(bytes.begin(), bytes.end()), PdfPageRule::Any, account, Cancelled)) {
        return name + (rule == PdfPageRule::Archive ? " is no PDF/A file, as PDF/A needs"
                                                    : " is no PDF/A file of level A or U, as PDF/UA needs");
    }
    // A trailer is never compressed.
    if (bytes.find("/Encrypt") != std::string::npos) return name + " is encrypted";
    return name + " is damaged or too complex";
}

// Why page `page`, from 0, cannot be; empty when it can.
std::string PageFault(PdfFile& file, const std::string& name, int page, PdfPageRule rule) {
    double width = 0, height = 0;
    if (page >= file.PageCount()) return name + " has no page " + std::to_string(page + 1);
    if (file.Look(page, width, height)) return {};
    return "page " + std::to_string(page + 1) + " of " + name +
           (rule == PdfPageRule::Any ? " has layers that may be hidden, or is too complex"
                                     : " breaks a rule of PDF/A, or has layers that may be hidden");
}

} // namespace

bool IsPdfName(std::string_view source) {
    constexpr std::string_view kExtension = ".pdf";
    if (source.size() <= kExtension.size()) return false;
    source.remove_prefix(source.size() - kExtension.size());
    return std::equal(source.begin(), source.end(), kExtension.begin(),
                      [](char a, char b) { return (a >= 'A' && a <= 'Z' ? static_cast<char>(a - 'A' + 'a') : a) == b; });
}

PdfPageRule PdfPictureRule(const TinyPdf::PdfOptions& options) {
    return options.pdfua ? PdfPageRule::ArchiveTagged : options.pdfa ? PdfPageRule::Archive : PdfPageRule::Any;
}

std::string PdfPictureFault(const std::vector<PdfPicture>& pictures, PdfPageRule rule, bool slides,
                            const std::atomic<bool>* cancel) {
    t_cancel = cancel;
    const Account account = PdfFile::NewAccount();
    std::string fault;
    std::vector<std::pair<const std::filesystem::path*, std::shared_ptr<PdfFile>>> files;   // each opened once
    for (const PdfPicture& picture : pictures) {
        if (Cancelled()) break;
        const std::string name = RayoMd::File::PathToUtf8(picture.path.filename());
        auto known = std::find_if(files.begin(), files.end(), [&](const auto& file) { return *file.first == picture.path; });
        if (known == files.end()) {
            std::string bytes, error;
            if (!ReadRegularFile(picture.path, TinyPdf::Internal::kMaxImageBytes, bytes, &error)) {
                fault = name + " cannot be read (" + error + ")";
                break;
            }
            files.emplace_back(&picture.path, nullptr);
            known = files.end() - 1;
            fault = OpenFault(bytes, name, rule, account, known->second);
            if (!fault.empty()) break;
        }
        PdfFile& file = *known->second;
        PdfPageRange range;
        if (!TinyPdf::Internal::ReadPdfPageRange(picture.source, range)) range.first = range.last = 1;
        if (range.several && slides) {
            fault = "a slide shows one page of " + name + ", not #pages=";
            break;
        }
        const int last = range.last == PdfPageRange::kToTheEnd ? file.PageCount() : static_cast<int>(range.last);
        if (last - static_cast<int>(range.first) >= static_cast<int>(TinyPdf::Internal::kMaxPdfPagesOfAnImage)) {
            fault = "a picture shows at most 1,000 pages of " + name;
            break;
        }
        for (int page = static_cast<int>(range.first); page <= std::max(last, static_cast<int>(range.first)) && fault.empty(); page++) {
            fault = PageFault(file, name, page - 1, rule);
        }
        if (!fault.empty()) break;
    }
    t_cancel = nullptr;
    return fault;
}

PdfLink LookAtPdf(const std::string& bytes, const std::string& name) {
    PdfLink link;
    std::shared_ptr<PdfFile> file;
    link.fault = OpenFault(bytes, name, PdfPageRule::Any, PdfFile::NewAccount(), file);
    if (!link.fault.empty()) return link;
    link.pages = file->PageCount();
    link.fault = PageFault(*file, name, 0, PdfPageRule::Any);
    link.all = link.fault.empty() && link.pages <= kMaxPagesLinked;
    for (int page = 1; page < link.pages && link.all; page++) link.all = PageFault(*file, name, page, PdfPageRule::Any).empty();
    return link;
}

} // namespace rgui
