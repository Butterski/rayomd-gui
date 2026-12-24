// SPDX-License-Identifier: Apache-2.0
// What the tests and fuzz harnesses of the EPUB and DOCX readers share: a check of all a Flow promises, and
// its content as text, to compare two of them.
#pragma once

#include "doc/flow.h"

#include <string>

namespace rgui::test {

// Empty when every range, index and nesting of `flow` holds (doc/flow.h), else what does not.
std::string CheckFlow(const doc::Flow& flow);

// Everything `flow` says, its styles, lists and media written out instead of their numbers, and without where
// its chunks begin: two flows that show the same are the same text.
std::string DumpFlow(const doc::Flow& flow);

// `jpeg` with an EXIF segment that gives it `orientation`, 1 to 8, as cameras write it.
std::string WithOrientation(const std::string& jpeg, int orientation);

} // namespace rgui::test
