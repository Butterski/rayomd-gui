// SPDX-License-Identifier: Apache-2.0
// The values of functions: what images in several inks ask for each colour and shadings for each step
// or pixel.
#include "pdf/function_parts.h"

#include "common/exact_math.h"
#include "pdf/approx.h"
#include "pdf/numeric.h"

#include <algorithm>

namespace rgui::pdf {
namespace {

using RayoMd::ExactMath::Floor;

using Op = PdfFunction::Step::Op;

// The stack Adobe's limits ask for.
constexpr int kStack = 100;

double Truncate(double v) {
    return v < 0 ? -Floor(-v) : Floor(v);
}

int32_t ToInt(double v) {
    return static_cast<int32_t>(Within(v, -2147483648.0, 2147483647.0));
}

} // namespace

void PdfFunction::Eval(const double* in, double* out) const {
    for (const uint32_t root : roots_) {
        const Part& part = parts_[root];
        Eval(part, in, out);
        out += part.outputs;
    }
}

void PdfFunction::Eval(const Part& part, const double* in, double* out) const {
    double x[kMaxValues];
    for (size_t i = 0; i < part.inputs; i++) x[i] = Within(in[i], part.domain[2 * i], part.domain[2 * i + 1]);
    if (part.type == 0) {
        Sample(part, x, out);
    } else if (part.type == 2) {
        const double t = part.exponent == 1 ? x[0] : approx::Power(x[0], part.exponent);
        for (size_t j = 0; j < part.outputs; j++) out[j] = part.c0[j] + t * (part.c1[j] - part.c0[j]);
    } else if (part.type == 3) {
        const auto inner = part.bounds.begin() + 1;
        const size_t piece = static_cast<size_t>(std::upper_bound(inner, part.bounds.end() - 1, x[0]) - inner);
        const double from = part.bounds[piece], span = part.bounds[piece + 1] - from;
        const double e0 = part.encode[2 * piece], e1 = part.encode[2 * piece + 1];
        const double encoded = span > 0 ? e0 + (x[0] - from) * (e1 - e0) / span : e0;
        Eval(parts_[part.pieces[piece]], &encoded, out);
    } else {
        Calculate(part, x, out);
    }
    const bool ranged = !part.range.empty();
    for (size_t j = 0; j < part.outputs; j++) {
        out[j] = ranged ? Within(out[j], part.range[2 * j], part.range[2 * j + 1]) : Within(out[j], -kHugeValue, kHugeValue);
    }
}

// Linear between the samples around the point, in every input.
void PdfFunction::Sample(const Part& part, const double* in, double* out) {
    size_t base = 0, stride = part.outputs;
    size_t steps[Part::kMaxSampledInputs];
    double weights[Part::kMaxSampledInputs];
    for (size_t i = 0; i < part.inputs; i++) {
        const double lo = part.domain[2 * i], span = part.domain[2 * i + 1] - lo;
        const double e0 = part.encode[2 * i], e1 = part.encode[2 * i + 1];
        const double last = static_cast<double>(part.size[i] - 1);
        const double at = Within(span > 0 ? e0 + (in[i] - lo) * (e1 - e0) / span : e0, 0, last);
        const double whole = std::min(Floor(at), std::max(last - 1, 0.0));
        base += static_cast<size_t>(whole) * stride;
        steps[i] = part.size[i] > 1 ? stride : 0;
        weights[i] = at - whole;
        stride *= part.size[i];
    }
    std::fill(out, out + part.outputs, 0.0);
    for (size_t corner = 0; corner < size_t(1) << part.inputs; corner++) {
        size_t index = base;
        double weight = 1;
        for (size_t i = 0; i < part.inputs; i++) {
            const bool upper = (corner >> i & 1) != 0;
            index += upper ? steps[i] : 0;
            weight *= upper ? weights[i] : 1 - weights[i];
        }
        if (weight == 0) continue;
        for (size_t j = 0; j < part.outputs; j++) out[j] += weight * static_cast<double>(part.samples[index + j]);
    }
}

void PdfFunction::Calculate(const Part& part, const double* in, double* out) {
    double stack[kStack + 1];  // stack[0] stays unused, so that an empty stack has a top
    bool truth[kStack + 1] = {};
    int top = 0;
    for (size_t i = 0; i < part.inputs; i++) stack[++top] = in[i];
    for (size_t at = 0; at < part.steps.size(); at++) {
        const Step& step = part.steps[at];
        // A program that takes what is not there, or puts too much: its results are what it has.
        if (top < step.operands || top >= kStack) break;
        double& a = stack[top];
        double& b = stack[std::max(top - 1, 0)];  // the one below, of two operands the first
        const auto two = [&](double value) {      // both replaced by `value`
            b = Within(value, -kHugeValue, kHugeValue);
            top--;
        };
        const auto decide = [&](bool value) {
            two(value ? 1 : 0);
            truth[top] = true;
        };
        const auto bits = [&](int32_t value) {
            const bool both = truth[top] && truth[top - 1];
            two(value);
            truth[top] = both;
        };
        bool number = true;  // the result on top is no truth value
        switch (step.op) {
            case Op::Push: stack[++top] = step.value; break;
            case Op::PushTruth: stack[++top] = step.value; truth[top] = true; number = false; break;
            case Op::Jump: at = step.target - size_t(1); number = false; break;
            case Op::JumpUnless:
                if (a == 0) at = step.target - size_t(1);
                top--;
                number = false;
                break;
            case Op::Abs: a = a < 0 ? -a : a; break;
            case Op::Add: two(b + a); break;
            case Op::Atan: two(approx::AtanDegrees(b, a)); break;
            case Op::Ceiling: a = -Floor(-a); break;
            case Op::Cos: a = approx::CosDegrees(a); break;
            case Op::Cvi: case Op::Truncate: a = Truncate(a); break;
            case Op::Cvr: break;
            case Op::Div: two(a != 0 ? b / a : 0); break;
            case Op::Exp: two(approx::Power(b, a)); break;
            case Op::Floor: a = Floor(a); break;
            case Op::Idiv: two(ToInt(a) != 0 ? Truncate(static_cast<double>(ToInt(b)) / ToInt(a)) : 0); break;
            case Op::Ln: a = approx::Ln(a); break;
            case Op::Log: a = approx::Ln(a) / 2.30258509299404568; break;
            case Op::Mod: two(ToInt(a) != 0 ? static_cast<double>(int64_t(ToInt(b)) % ToInt(a)) : 0); break;
            case Op::Mul: two(b * a); break;
            case Op::Neg: a = -a; break;
            case Op::Round: a = Floor(a + 0.5); break;
            case Op::Sin: a = approx::SinDegrees(a); break;
            case Op::Sqrt: a = a > 0 ? RayoMd::ExactMath::Sqrt(a) : 0; break;
            case Op::Sub: two(b - a); break;
            case Op::And: bits(ToInt(b) & ToInt(a)); number = false; break;
            case Op::Or: bits(ToInt(b) | ToInt(a)); number = false; break;
            case Op::Xor: bits(ToInt(b) ^ ToInt(a)); number = false; break;
            case Op::Bitshift: {
                const int32_t by = ToInt(a);
                const uint32_t value = static_cast<uint32_t>(ToInt(b));
                two(by <= -32 || by >= 32 ? 0 : static_cast<int32_t>(by < 0 ? value >> -by : value << by));
                break;
            }
            case Op::Eq: decide(b == a); number = false; break;
            case Op::Ge: decide(b >= a); number = false; break;
            case Op::Gt: decide(b > a); number = false; break;
            case Op::Le: decide(b <= a); number = false; break;
            case Op::Lt: decide(b < a); number = false; break;
            case Op::Ne: decide(b != a); number = false; break;
            case Op::Not: a = truth[top] ? (a == 0 ? 1 : 0) : ~ToInt(a); number = false; break;
            case Op::Copy: {
                const int n = ToInt(a);
                top--;
                number = false;
                if (n < 0 || n > top || top + n > kStack) return Finish(part, stack, top, out);
                for (int i = 0; i < n; i++, top++) {
                    stack[top + 1] = stack[top + 1 - n];
                    truth[top + 1] = truth[top + 1 - n];
                }
                break;
            }
            case Op::Dup:
                stack[top + 1] = a;
                truth[top + 1] = truth[top];
                top++;
                number = false;
                break;
            case Op::Exch:
                std::swap(a, b);
                std::swap(truth[top], truth[top - 1]);
                number = false;
                break;
            case Op::Index: {
                const int n = ToInt(a);
                number = false;
                if (n < 0 || n >= top - 1) return Finish(part, stack, top - 1, out);
                truth[top] = truth[top - 1 - n];
                a = stack[top - 1 - n];
                break;
            }
            case Op::Pop: top--; number = false; break;
            case Op::Roll: {
                const int by = ToInt(a), n = ToInt(b);
                top -= 2;
                number = false;
                if (n < 0 || n > top) return Finish(part, stack, top, out);
                if (n == 0) break;
                const int turn = ((by % n) + n) % n;
                double* const first = stack + top - n + 1;
                bool* const firstTruth = truth + top - n + 1;
                std::rotate(first, first + (n - turn), first + n);
                std::rotate(firstTruth, firstTruth + (n - turn), firstTruth + n);
                break;
            }
        }
        if (number) truth[top] = false;
    }
    Finish(part, stack, top, out);
}

// The results: what lies on top of the stack, zeros for what is not there.
void PdfFunction::Finish(const Part& part, const double* stack, int top, double* out) {
    for (size_t j = 0; j < part.outputs; j++) {
        const int at = top - static_cast<int>(part.outputs - 1 - j);
        out[j] = at > 0 ? stack[at] : 0;
    }
}

} // namespace rgui::pdf
