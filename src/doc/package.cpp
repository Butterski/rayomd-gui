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
std::string ResolvePart(std::string_view, std::string_view) { return {}; }

} // namespace rgui::doc
