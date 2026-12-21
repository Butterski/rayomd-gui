// SPDX-License-Identifier: Apache-2.0
#include "doc/package.h"

namespace rgui::doc {

void Package::Add(std::string name, std::shared_ptr<const std::string> bytes) {
    Entry& entry = entries_[Key(name)];
    entry.bytes = std::move(bytes);
    names_.push_back(std::move(name));
}
bool Package::Open(std::string, std::string*) { return false; }
std::shared_ptr<const std::string> Package::Part(std::string_view name) {
    const auto it = entries_.find(Key(name));
    return it == entries_.end() ? nullptr : it->second.bytes;
}
bool Package::Has(std::string_view name) const { return entries_.find(Key(name)) != entries_.end(); }
std::string Package::Key(std::string_view name) { return std::string(name); }
std::string ResolvePart(std::string_view part, std::string_view path) {
    std::string out;
    if (path.empty() || path[0] != '/') out = part.substr(0, part.rfind('/') + 1);
    for (size_t at = 0; at <= path.size();) {
        size_t end = path.find('/', at);
        if (end == std::string_view::npos) end = path.size();
        const std::string_view name = path.substr(at, end - at);
        at = end + 1;
        if (name.empty() || name == ".") continue;
        if (name == "..") {
            if (out.empty()) return {};
            const size_t slash = out.find_last_of('/', out.size() - 2);
            out.resize(out.size() < 2 || slash == std::string::npos ? 0 : slash + 1);
            continue;
        }
        out += name;
        if (end < path.size()) out += '/';
    }
    return out;
}

} // namespace rgui::doc
