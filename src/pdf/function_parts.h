// SPDX-License-Identifier: Apache-2.0
// What a PdfFunction is made of, for the two files that know: function.cpp reads one,
// function_eval.cpp evaluates it.
#pragma once

#include "pdf/function.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rgui::pdf {

// Every value of a function lies within this and its negative.
inline constexpr double kHugeValue = 1e300;

struct PdfFunction::Step {
    enum class Op : uint8_t {
        Push, PushTruth, Jump, JumpUnless,
        Abs, Add, Atan, Ceiling, Cos, Cvi, Cvr, Div, Exp, Floor, Idiv, Ln, Log, Mod, Mul, Neg, Round, Sin, Sqrt, Sub, Truncate,
        And, Bitshift, Eq, Ge, Gt, Le, Lt, Ne, Not, Or, Xor,
        Copy, Dup, Exch, Index, Pop, Roll,
    };

    Op op;
    uint8_t operands;
    uint32_t target;  // of a jump
    double value;     // pushed
};

struct PdfFunction::Part {
    static constexpr size_t kMaxSampledInputs = 4;

    int type = 0;
    size_t inputs = 0;
    size_t outputs = 0;
    std::vector<double> domain;  // a pair an input
    std::vector<double> range;   // a pair an output, or empty
    std::vector<double> encode;  // sampled: a pair an input; stitching: a pair a piece
    // Sampled: samples along each input, and the values, the first input's running fastest.
    size_t size[kMaxSampledInputs] = {};
    std::vector<float> samples;
    // Exponential.
    std::vector<double> c0, c1;
    double exponent = 1;
    // Stitching: where pieces start and end, one more than them, and their parts.
    std::vector<double> bounds;
    std::vector<uint32_t> pieces;
    std::vector<Step> steps;
    uint32_t cost = 0;
};

} // namespace rgui::pdf
