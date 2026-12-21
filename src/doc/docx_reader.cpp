// SPDX-License-Identifier: Apache-2.0
#include "doc/docx_reader.h"

namespace rgui::doc {

struct DocxReader::Impl {};
DocxReader::DocxReader() : impl_(new Impl) {}
DocxReader::~DocxReader() = default;
std::shared_ptr<const Flow> DocxReader::Read(Package&, std::vector<Source>, const std::vector<Source>&, std::string*,
                                             const std::atomic<bool>*) {
    return nullptr;
}

} // namespace rgui::doc
