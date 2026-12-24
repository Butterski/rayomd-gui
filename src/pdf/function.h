// SPDX-License-Identifier: Apache-2.0
// PDF functions (ISO 32000-1 section 7.10): sampled (type 0, up to 4 inputs), exponential (2),
// stitching (3) and PostScript calculator functions (4), alone or as an array of functions of one
// output each. Immutable once read; any thread may evaluate one.
#pragma once

#include "pdf/pagework.h"
#include "pdf/reader.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rgui::pdf {

class PdfFunction {
public:
    ~PdfFunction();

    // Inputs and outputs of a function at most, functions within a function, the samples and the
    // steps of all of them together, and how deep they nest.
    static constexpr int kMaxValues = 32;
    static constexpr size_t kMaxParts = 1024;
    static constexpr size_t kMaxSamples = size_t(1) << 20;
    static constexpr size_t kMaxSteps = 4096;
    static constexpr int kMaxDepth = 8;

    // The function `value` (or a reference to it) of `inputs` inputs. nullptr, with `reason` when
    // given ("function", or "budget"), for one that is malformed, larger than the limits above or
    // of another number of inputs.
    static std::shared_ptr<const PdfFunction> Read(const PdfFile& file, const PdfValue& value, int inputs, PageWork& work,
                                                   std::string* reason);

    int Inputs() const { return inputs_; }
    int Outputs() const { return outputs_; }
    // Outputs() values for Inputs() values, clamped to /Domain and /Range; never a NaN.
    void Eval(const double* in, double* out) const;
    // What an Eval takes in units of PageWork::Decode, for those who call it in a loop.
    uint32_t Cost() const { return cost_; }

private:
    class Reader;
    struct Step;
    struct Part;

    void Eval(const Part& part, const double* in, double* out) const;
    static void Sample(const Part& part, const double* in, double* out);
    static void Calculate(const Part& part, const double* in, double* out);
    static void Finish(const Part& part, const double* stack, int top, double* out);

    PdfFunction();

    std::vector<Part> parts_;       // a stitching's parts before it
    std::vector<uint32_t> roots_;   // the function, or those of an array
    int inputs_ = 0;
    int outputs_ = 0;
    uint32_t cost_ = 0;
};

} // namespace rgui::pdf
