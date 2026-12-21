// SPDX-License-Identifier: Apache-2.0
#include "doc/pictures.h"

namespace rgui::doc {

PictureType TypeOf(std::string_view) { return PictureType::Unknown; }
bool PictureSize(std::string_view, int&, int&) { return false; }
bool DecodePicture(std::string_view, int, int, gfx::Image&) { return false; }

} // namespace rgui::doc
