// SPDX-License-Identifier: Apache-2.0
// Comparing the preview renderer's pages with another renderer's PNG files.
#pragma once

#include "gfx/surface.h"

#include <string>

namespace rgui::pdftest {

// Reads an 8-bit RGB or RGBA PNG (RGBA over white), as pdftocairo writes them, into opaque pixels.
bool ReadPng(const std::string& path, gfx::Image& out);

// How far two pictures are apart: over the means of 4 x 4 pixels, which hide where an edge falls
// within a pixel, the red, green and blue differences.
struct Difference {
    double mean = 0;        // of the three channels, 0..255
    double farPercent = 0;  // the share of squares with a channel more than kFar apart

    static constexpr int kFar = 48;
};

// Over the area both have. False when they are not the same size but for a pixel, or under 4 x 4.
bool Compare(const gfx::Image& a, const gfx::Image& b, Difference& out);

} // namespace rgui::pdftest
