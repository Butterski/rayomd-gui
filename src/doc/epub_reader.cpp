// SPDX-License-Identifier: Apache-2.0
#include "doc/epub_reader.h"

namespace rgui::doc {

struct EpubReader::Impl {};
EpubReader::EpubReader() : impl_(new Impl) {}
EpubReader::~EpubReader() = default;
std::shared_ptr<const Flow> EpubReader::Read(Package&, bool, std::string*, const std::atomic<bool>*) { return nullptr; }

} // namespace rgui::doc
