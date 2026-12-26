// SPDX-License-Identifier: Apache-2.0
// The files a preview takes from the disk besides the document: the notes it embeds (Obsidian's dialect), and the
// pictures and PDF files that it and those notes show. The build worker watches them, so that a note edited elsewhere
// or a plot drawn again by a script shows, and asks here why a PDF file's page does not.
#pragma once

#include "app/pdfpictures.h"
#include "common/file_io.h"
#include "rayomd/tiny_pdf.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace rgui {

// Found by their syntax (`![](a.png)`, `<img src>`, `[label]: a.png`, `![[a.png]]`) wherever it stands, code included: a
// file watched for nothing costs a stat. Not watched: a theme's logo, the pictures that a slide's front matter names,
// URLs, and files outside the folders the engine reads from. Worker thread only.
class ShownFiles {
public:
    // Files watched at most, a stat each a look; past them the rest go unwatched.
    static constexpr size_t kMaxFiles = 256;
    // Places that may show one looked at in an update at most, in the text and the notes it embeds together, and the bytes
    // read at each: beside the search for them an update reads no more than 4 MB, whatever the texts are.
    static constexpr size_t kMaxPlaces = 1024;
    static constexpr size_t kMaxPlaceBytes = 4096;

    // Before a preview build of `text` with `options`. The files are looked up only when a name in the text, its path or
    // the vault changed, or an embedded note did; else nothing is opened and no file asked for. Ends early once
    // options.cancel is set: the next one looks again.
    void Update(std::string_view text, const TinyPdf::PdfOptions& options);
    // Whether a file changed, came or went (RayoMd::File::Stamp) since the last look or, new here, since the Update that
    // found it. Each change is told once.
    bool Changed();
    bool Empty() const { return files_.empty(); }
    size_t Count() const { return files_.size(); }
    void Clear();

    // Why the first of the PDF files' pages that a PDF built with `options` lacks is not in it (PdfPictureFault); empty when
    // all can be shown. Kept until a file changes.
    const std::string& PdfFault(const TinyPdf::PdfOptions& options, bool slides);
    // Whether a page of a PDF file is shown.
    bool HasPdfPictures() const { return !pdfs_.empty(); }

private:
    struct File {
        RayoMd::File::Path path;
        RayoMd::File::Stamp stamp;
        bool note = false;
    };
    class Finder;

    std::string key_;   // the vault, the document's path and what its text names
    std::vector<File> files_;
    std::vector<PdfPicture> pdfs_;
    // PdfFault's last answer and what it was asked for.
    bool faultKnown_ = false;
    TinyPdf::Internal::PdfPageRule faultRule_ = TinyPdf::Internal::PdfPageRule::Any;
    bool faultSlides_ = false;
    std::string fault_;
};

} // namespace rgui
