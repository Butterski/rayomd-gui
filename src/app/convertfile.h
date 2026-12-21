// SPDX-License-Identifier: Apache-2.0
// EPUB and DOCX files opened as Markdown, and what becomes of their pictures: files in a folder of the
// user's cache while the document is open, in `images` beside it once it is saved.
#pragma once

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace rgui {

// A folder in the cache, removed with the last document that uses it.
class MediaFolder {
public:
    explicit MediaFolder(std::filesystem::path path) : path_(std::move(path)) {}
    ~MediaFolder();
    MediaFolder(const MediaFolder&) = delete;
    MediaFolder& operator=(const MediaFolder&) = delete;

    const std::filesystem::path& Path() const { return path_; }

private:
    std::filesystem::path path_;
};

// The largest EPUB or DOCX file opened.
constexpr size_t kMaxConvertedFileBytes = size_t(256) << 20;
// Folders this old are nobody's any more: what a crash left.
constexpr int kMaxMediaAgeDays = 30;

// Whether `path` names an EPUB or DOCX, by its extension (any case).
bool IsConvertible(const std::filesystem::path& path);

struct ConvertedFile {
    std::string text;
    std::shared_ptr<const MediaFolder> media;   // nullptr without pictures
    size_t pictures = 0;
};
// The EPUB or DOCX at `path` as Markdown, its pictures as `images/<name>-1.png` and on in a new folder of
// `cache` (made when missing, open to its owner only; empty: the pictures are left out). False with the
// reason in `error` when it cannot be read or is none.
bool ConvertFile(const std::filesystem::path& path, const std::filesystem::path& cache, ConvertedFile& converted,
                 std::string& error);

// A picture that lies beside the document under another name than the text links to.
struct RenamedMedia {
    std::string from, to;   // "images/report-1.png", "images/report-1-2.png"
};
// Copies the pictures in `folder`/images into the `images` folder beside `document` (made when missing).
// A name taken there by another picture is never written over: the copy gets a free one, told in `renamed`.
bool CopyMedia(const std::filesystem::path& folder, const std::filesystem::path& document,
               std::vector<RenamedMedia>& renamed, std::string& error);
// `text` with the links to `renamed` pictures changed.
std::string WithRenamedMedia(std::string text, const std::vector<RenamedMedia>& renamed);

} // namespace rgui
