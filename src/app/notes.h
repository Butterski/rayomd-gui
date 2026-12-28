// SPDX-License-Identifier: Apache-2.0
// The notes around a document, for Obsidian's dialect: the names `[[` and `![[` complete, listed on the
// document loader's thread, bounded.
#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace rgui {

// ListNoteNames' bounds: names kept, folder levels below the one listed, and directory entries
// looked at in all.
constexpr size_t kMaxNoteNames = 5000;
constexpr int kMaxNoteDepth = 8;
constexpr size_t kMaxNoteScanEntries = 50000;

// The names of the notes under `folder`: the stems (UTF-8) of its `.md` files (any case),
// breadth first, at most kMaxNoteDepth folders down and `maxNames` names (kMaxNoteNames; lower in
// tests, as thousands of files are slow to make on Windows) from at most kMaxNoteScanEntries
// entries. Hidden files and folders (a name beginning with `.`: `.obsidian`, `.trash`, `.git`)
// are passed over and links to folders not followed. A name a wiki link cannot hold (`[`, `]`,
// `|`, `#`, `^`) is left out. Sorted ASCII case-insensitively, each once.
std::vector<std::string> ListNoteNames(const std::filesystem::path& folder, size_t maxNames = kMaxNoteNames);

} // namespace rgui
