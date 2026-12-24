// SPDX-License-Identifier: Apache-2.0
#include "app/notes.h"

#include "common/file_io.h"

#include <algorithm>
#include <deque>
#include <string_view>
#include <system_error>
#include <utility>

namespace rgui {
namespace {

namespace fs = std::filesystem;
constexpr size_t kNone = std::string_view::npos;

char Lower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool LessIgnoringCase(const std::string& a, const std::string& b) {
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; i++) {
        const char x = Lower(a[i]), y = Lower(b[i]);
        if (x != y) return static_cast<unsigned char>(x) < static_cast<unsigned char>(y);
    }
    if (a.size() != b.size()) return a.size() < b.size();
    return a < b;
}

} // namespace

std::vector<std::string> ListNoteNames(const fs::path& folder, size_t maxNames) {
    std::vector<std::string> names;
    if (folder.empty()) return names;
    struct Folder {
        fs::path path;
        int depth;
    };
    std::deque<Folder> folders;
    folders.push_back({folder, 0});
    size_t entries = 0;
    while (!folders.empty() && names.size() < maxNames && entries < kMaxNoteScanEntries) {
        Folder current = std::move(folders.front());
        folders.pop_front();
        std::error_code error;
        fs::directory_iterator it(current.path, fs::directory_options::skip_permission_denied, error);
        for (; !error && it != fs::directory_iterator(); it.increment(error)) {
            if (++entries > kMaxNoteScanEntries || names.size() >= maxNames) break;
            const fs::directory_entry& entry = *it;
            // As RayoMd::File::PathToUtf8 makes it: never a throw on a name that is not UTF-16.
            const std::string name = RayoMd::File::PathToUtf8(entry.path().filename());
            if (name.empty() || name[0] == '.') continue;
            // A folder, by the type the listing gave where the file system tells it (no stat
            // then); a link to one is not followed.
            std::error_code typeError;
            if (entry.is_directory(typeError) && !entry.is_symlink(typeError) && !typeError) {
                if (current.depth < kMaxNoteDepth) folders.push_back({entry.path(), current.depth + 1});
                continue;
            }
            const size_t n = name.size();
            if (n < 4 || name[n - 3] != '.' || Lower(name[n - 2]) != 'm' || Lower(name[n - 1]) != 'd') continue;
            const std::string_view stem(name.data(), n - 3);
            if (stem.find_first_of("[]|#^") != kNone) continue;
            names.emplace_back(stem);
        }
    }
    std::sort(names.begin(), names.end(), LessIgnoringCase);
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

} // namespace rgui
