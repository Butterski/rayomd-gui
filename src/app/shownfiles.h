// SPDX-License-Identifier: Apache-2.0
// The files a preview takes from the disk besides the document: the notes it embeds (Obsidian's dialect), and the
// pictures and PDF files that it and those notes show. The build worker watches them, so that a note edited elsewhere
// or a plot drawn again by a script shows.
#pragma once

#include "common/file_io.h"
#include "rayomd/tiny_pdf.h"

#include <cstddef>
#include <cstdint>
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
    // Another number once the files were looked up again or one changed: what is known of them holds until then.
    uint32_t Version() const { return version_; }
    // The file of the picture that the text, or else a note it embeds, names `source`; empty when there is none in the
    // folders the engine reads from.
    RayoMd::File::Path PathOf(const std::string& source, const TinyPdf::PdfOptions& options) const;

private:
    struct File {
        RayoMd::File::Path path;
        RayoMd::File::Stamp stamp;
        bool note = false;
    };
    class Finder;

    std::string key_;   // the vault, the document's path and what its text names
    std::vector<File> files_;
    uint32_t version_ = 0;
};

} // namespace rgui
