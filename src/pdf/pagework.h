// SPDX-License-Identifier: Apache-2.0
// What drawing a page may still cost: the canvas's work, and the decoding of its streams, fonts and
// images. One page, one thread.
#pragma once

#include "gfx/budget.h"

namespace rgui::pdf {

struct PageWork : gfx::WorkBudget {
    // What decoding may still take, in units of about a nanosecond on one core.
    uint64_t decode = kUnlimited;

    // Pays `units` and looks at the cancel flag, so whoever decodes calls it at least every half
    // millisecond. False once the page is stopped, for any reason: stop with what there is.
    bool Decode(uint64_t units) { return Take(decode, units, Stop::Decode) && Poll(); }
};

} // namespace rgui::pdf
