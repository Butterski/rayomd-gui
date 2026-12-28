// SPDX-License-Identifier: Apache-2.0
#include "harness.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#define RGUI_GETPID _getpid
#else
#include <unistd.h>
#define RGUI_GETPID getpid
#endif

namespace rgui::fuzz {

void Fail(const char* what) {
    std::fprintf(stderr, "fuzz invariant broken: %s\n", what);
    std::fflush(stderr);
    std::abort();
}

namespace {

std::string& TempDirPath() {
    static std::string path;
    return path;
}

void RemoveTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(TempDirPath(), ec);
}

} // namespace

const char* TempDir() {
    std::string& path = TempDirPath();
    if (path.empty()) {
        std::error_code ec;
        std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
        if (ec) dir = ".";
        dir /= "rgui-fuzz-" + std::to_string(RGUI_GETPID());
        std::filesystem::create_directories(dir, ec);
        if (ec) Fail("cannot create the temporary directory");
        path = dir.string();
        std::atexit(RemoveTempDir);
    }
    return path.c_str();
}

std::string PdfOfObjects(std::string_view input) {
    constexpr std::string_view kEnd = "\nendobj";
    std::string out = "%PDF-1.7\n";
    std::vector<size_t> offsets;
    const auto object = [&](std::string_view body) {
        offsets.push_back(out.size());
        out += std::to_string(offsets.size()) + " 0 obj\n";
        out += body;
        out += "\nendobj\n";
    };
    while (offsets.size() < 16) {
        const size_t end = std::min(input.find(kEnd), input.size());
        object(input.substr(0, end));
        if (end == input.size()) break;
        input.remove_prefix(end + kEnd.size());
    }
    const std::string root = std::to_string(offsets.size() + 1), pages = std::to_string(offsets.size() + 2),
                      page = std::to_string(offsets.size() + 3);
    object("<< /Pages " + pages + " 0 R >>");
    object("<< /Kids [" + page + " 0 R] /Count 1 >>");
    object("<< /Type /Page >>");
    const size_t xref = out.size();
    out += "xref\n0 " + std::to_string(offsets.size() + 1) + "\n0000000000 65535 f \n";
    for (const size_t offset : offsets) {
        char entry[32];
        std::snprintf(entry, sizeof entry, "%010zu 00000 n \n", offset);
        out += entry;
    }
    return out + "trailer\n<< /Size " + std::to_string(offsets.size() + 1) + " /Root " + root + " 0 R >>\nstartxref\n" +
           std::to_string(xref) + "\n%%EOF\n";
}

} // namespace rgui::fuzz
