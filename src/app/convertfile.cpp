// SPDX-License-Identifier: Apache-2.0
#include "app/convertfile.h"

#include "app/safefile.h"
#include "doc/docx_reader.h"
#include "doc/epub_reader.h"
#include "doc/markdown.h"
#include "doc/package.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <string_view>
#include <system_error>
#include <utility>

namespace rgui {
namespace {

namespace fs = std::filesystem;

// Names tried for a folder or a picture: `name`, then `name-2` to `name-999`.
constexpr int kMaxNameTries = 999;
// A picture's name keeps at most this many bytes of the document's.
constexpr size_t kMaxStemBytes = 60;

std::string LowerExtension(const fs::path& path) {
    std::string extension = path.extension().u8string();
    for (char& c : extension) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return extension;
}

std::string Numbered(const std::string& stem, int n, const std::string& extension) {
    return n == 1 ? stem + extension : stem + "-" + std::to_string(n) + extension;
}

// `name` for pictures' names: ASCII letters, digits, `-` and `_` as they are, anything else `-`, one for a
// run; "picture" for a name of nothing else.
std::string PictureStem(std::string_view name) {
    std::string stem;
    bool letters = false;
    for (char c : name) {
        const bool kept = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (kept) stem += c;
        else if (!stem.empty() && stem.back() != '-') stem += '-';
        letters = letters || kept;
        if (stem.size() >= kMaxStemBytes) break;
    }
    while (!stem.empty() && stem.back() == '-') stem.pop_back();
    return letters ? stem : "picture";
}

// A new folder in `cache`, or nullptr. Its creation tells whose it is: a name that is there is never used.
std::shared_ptr<const MediaFolder> MakeFolder(const fs::path& cache, const std::string& stem) {
    std::error_code error;
    if (fs::create_directories(cache, error)) {
#ifndef _WIN32
        // What is opened may be private; on Windows the user's own folder's ACL is.
        fs::permissions(cache, fs::perms::owner_all, fs::perm_options::replace, error);
#endif
    }
    const auto now = fs::file_time_type::clock::now();
    fs::directory_iterator entries(cache, fs::directory_options::skip_permission_denied, error);
    for (; !error && entries != fs::directory_iterator(); entries.increment(error)) {
        std::error_code ignored;
        const fs::file_time_type written = entries->last_write_time(ignored);
        if (ignored || now - written < std::chrono::hours(24 * kMaxMediaAgeDays)) continue;
        fs::remove_all(entries->path(), ignored);
    }
    for (int n = 1; n <= kMaxNameTries; n++) {
        const fs::path folder = cache / fs::u8path(Numbered(stem, n, ""));
        if (fs::create_directory(folder, error)) return std::make_shared<const MediaFolder>(folder);
        if (error) return nullptr;
    }
    return nullptr;
}

// The names in `folder` in their order: a rerun copies in the same one.
std::vector<fs::path> FilesOf(const fs::path& folder) {
    std::vector<fs::path> names;
    std::error_code error;
    for (fs::directory_iterator it(folder, error); !error && it != fs::directory_iterator(); it.increment(error)) {
        std::error_code ignored;
        if (it->is_regular_file(ignored)) names.push_back(it->path().filename());
    }
    std::sort(names.begin(), names.end());
    return names;
}

} // namespace

MediaFolder::~MediaFolder() {
    std::error_code error;
    fs::remove_all(path_, error);
}

bool IsConvertible(const fs::path& path) {
    const std::string extension = LowerExtension(path);
    return extension == ".docx" || extension == ".epub";
}

bool ConvertFile(const fs::path& path, const fs::path& cache, ConvertedFile& converted, std::string& error) {
    converted = ConvertedFile();
    std::string bytes;
    if (!ReadRegularFile(path, kMaxConvertedFileBytes, bytes, &error)) return false;
    doc::Package package;
    if (!package.Open(std::move(bytes), &error)) return false;
    std::shared_ptr<const doc::Flow> flow;
    if (LowerExtension(path) == ".epub") flow = doc::EpubReader().Read(package, true, &error);
    else flow = doc::DocxReader().Read(package, {}, {}, &error);
    if (!flow) return false;
    const std::string stem = PictureStem(path.stem().u8string());
    doc::MarkdownDocument document = doc::ToMarkdown(*flow, "images/" + stem + "-");
    converted.text = std::move(document.text);
    if (document.pictures.empty() || cache.empty()) return true;
    converted.media = MakeFolder(cache, stem);
    std::error_code failed;
    if (!converted.media || !fs::create_directory(converted.media->Path() / "images", failed)) {
        // The text is there; its pictures show their names.
        converted.media.reset();
        return true;
    }
    for (const doc::MarkdownDocument::Picture& picture : document.pictures) {
        if (picture.bytes && WriteFileAtomically(converted.media->Path() / fs::u8path(picture.name), *picture.bytes,
                                                 WriteMode::NewFile, nullptr)) {
            converted.pictures++;
        }
    }
    return true;
}

bool CopyMedia(const fs::path& folder, const fs::path& document, std::vector<RenamedMedia>& renamed, std::string& error) {
    renamed.clear();
    const fs::path to = document.parent_path() / "images";
    std::error_code ec;
    for (const fs::path& name : FilesOf(folder / "images")) {
        std::string bytes;
        if (!ReadRegularFile(folder / "images" / name, kMaxConvertedFileBytes, bytes, &error)) return false;
        fs::create_directory(to, ec);
        const std::string stem = name.stem().u8string(), extension = name.extension().u8string();
        bool placed = false;
        for (int n = 1; n <= kMaxNameTries && !placed; n++) {
            const std::string tried = Numbered(stem, n, extension);
            const fs::path target = to / fs::u8path(tried);
            if (!WriteFileAtomically(target, bytes, WriteMode::NewFile, &error)) {
                if (error != kFileExistsError) return false;
                // The same picture from an earlier save is as good as a new copy.
                std::string there;
                if (!ReadRegularFile(target, bytes.size(), there, nullptr) || there != bytes) continue;
            }
            placed = true;
            if (n > 1) renamed.push_back({"images/" + name.u8string(), "images/" + tried});
        }
        if (!placed) {
            error = "no free name for " + name.u8string() + " in images/";
            return false;
        }
    }
    error.clear();
    return true;
}

std::string WithRenamedMedia(std::string text, const std::vector<RenamedMedia>& renamed) {
    if (renamed.empty()) return text;
    // One pass: a new name may be another picture's old one.
    static constexpr std::string_view kFolder = "images/";
    std::map<std::string_view, std::string_view> names;
    for (const RenamedMedia& picture : renamed) names.emplace(picture.from, picture.to);
    std::string out;
    out.reserve(text.size() + 16 * renamed.size());
    size_t copied = 0;
    for (size_t at = text.find(kFolder); at != std::string::npos; at = text.find(kFolder, at + 1)) {
        const std::string_view rest = std::string_view(text).substr(at);
        // The last name not after what is there, if it is what is there.
        auto found = names.upper_bound(rest);
        if (found == names.begin()) continue;
        --found;
        if (rest.compare(0, found->first.size(), found->first) != 0) continue;
        out.append(text, copied, at - copied);
        out += found->second;
        copied = at + found->first.size();
    }
    out.append(text, copied, std::string::npos);
    return out;
}

} // namespace rgui
