// SPDX-License-Identifier: Apache-2.0
#include "pdf/function.h"

#include "pdf/approx.h"
#include "pdf/filters.h"
#include "pdf/numeric.h"
#include "pdf/syntax.h"

#include <algorithm>
#include <iterator>
#include <string_view>

namespace rgui::pdf {
namespace {

using RayoMd::ExactMath::Floor;

constexpr size_t kMaxSampledInputs = 4;
// PostScript calculator functions: the stack Adobe's limits ask for, and braces within braces.
constexpr int kStack = 100;
constexpr int kMaxBraces = 32;
constexpr double kHuge = 1e300;

double Truncate(double v) {
    return v < 0 ? -Floor(-v) : Floor(v);
}

int32_t ToInt(double v) {
    return static_cast<int32_t>(Within(v, -2147483648.0, 2147483647.0));
}

enum class Op : uint8_t {
    Push, PushTruth, Jump, JumpUnless,
    Abs, Add, Atan, Ceiling, Cos, Cvi, Cvr, Div, Exp, Floor, Idiv, Ln, Log, Mod, Mul, Neg, Round, Sin, Sqrt, Sub, Truncate,
    And, Bitshift, Eq, Ge, Gt, Le, Lt, Ne, Not, Or, Xor,
    Copy, Dup, Exch, Index, Pop, Roll,
};

struct OpName {
    std::string_view name;
    Op op;
    uint8_t operands;  // it needs on the stack
};

constexpr OpName kOps[] = {
    {"abs", Op::Abs, 1},     {"add", Op::Add, 2},     {"atan", Op::Atan, 2},         {"ceiling", Op::Ceiling, 1},
    {"cos", Op::Cos, 1},     {"cvi", Op::Cvi, 1},     {"cvr", Op::Cvr, 1},           {"div", Op::Div, 2},
    {"exp", Op::Exp, 2},     {"floor", Op::Floor, 1}, {"idiv", Op::Idiv, 2},         {"ln", Op::Ln, 1},
    {"log", Op::Log, 1},     {"mod", Op::Mod, 2},     {"mul", Op::Mul, 2},           {"neg", Op::Neg, 1},
    {"round", Op::Round, 1}, {"sin", Op::Sin, 1},     {"sqrt", Op::Sqrt, 1},         {"sub", Op::Sub, 2},
    {"and", Op::And, 2},     {"eq", Op::Eq, 2},       {"truncate", Op::Truncate, 1}, {"bitshift", Op::Bitshift, 2},
    {"ge", Op::Ge, 2},       {"gt", Op::Gt, 2},       {"le", Op::Le, 2},             {"lt", Op::Lt, 2},
    {"ne", Op::Ne, 2},       {"not", Op::Not, 1},     {"or", Op::Or, 2},             {"xor", Op::Xor, 2},
    {"copy", Op::Copy, 1},   {"dup", Op::Dup, 1},     {"exch", Op::Exch, 2},         {"index", Op::Index, 1},
    {"pop", Op::Pop, 1},     {"roll", Op::Roll, 2},
};

} // namespace

struct PdfFunction::Step {
    Op op;
    uint8_t operands;
    uint32_t target;  // of a jump
    double value;     // pushed
};

struct PdfFunction::Part {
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

PdfFunction::PdfFunction() = default;
PdfFunction::~PdfFunction() = default;

class PdfFunction::Reader {
public:
    Reader(const PdfFile& file, PageWork& work, PdfFunction& out) : file_(file), work_(work), out_(out) {}

    // Reads one function; its index in the parts, or -1.
    int64_t Read(const PdfValue& value, size_t inputs, int depth) {
        const PdfValue& dict = file_.Resolve(value);
        if (!dict.IsDict() || depth > kMaxDepth || ++read_ > kMaxParts || !work_.Decode(kReadUnits)) return -1;
        Part part;
        part.type = static_cast<int>(std::clamp<int64_t>(file_.Get(dict, "FunctionType").Int(-1), -1, 5));
        part.inputs = inputs;
        if (!Pairs(dict, "Domain", part.domain) || !Pairs(dict, "Range", part.range)) return -1;
        if (part.domain.empty() && inputs == 1) part.domain = {0, 1};
        if (part.domain.size() != 2 * inputs) return -1;
        part.outputs = part.range.size() / 2;
        const bool read = part.type == 0   ? Sampled(dict, part)
                          : part.type == 2 ? Exponential(dict, part)
                          : part.type == 3 ? Stitching(dict, part, depth)
                                           : part.type == 4 && Calculator(dict, part);
        if (!read || part.outputs == 0 || part.outputs > kMaxValues) return -1;
        if (part.range.size() != 2 * part.outputs) part.range.clear();
        out_.parts_.push_back(std::move(part));
        return static_cast<int64_t>(out_.parts_.size()) - 1;
    }

private:
    static constexpr uint64_t kReadUnits = 500;  // to read a dictionary

    bool Numbers(const PdfValue& dict, std::string_view key, size_t most, std::vector<double>& out) const {
        const auto items = file_.Get(dict, key).Array();
        if (items.size() > most) return false;
        out.resize(items.size());
        for (size_t i = 0; i < items.size(); i++) {
            if (!file_.Number(items[i], out[i])) return false;
            out[i] = Within(out[i], -kHuge, kHuge);
        }
        return true;
    }
    // Pairs of a lower and an upper bound; none when absent.
    bool Pairs(const PdfValue& dict, std::string_view key, std::vector<double>& out) const {
        if (!Numbers(dict, key, 2 * kMaxValues, out) || out.size() % 2 != 0) return false;
        for (size_t i = 0; i < out.size(); i += 2) {
            if (out[i] > out[i + 1]) return false;
        }
        return true;
    }

    bool Data(const PdfValue& dict, DecodedStream& out) {
        return DecodeStream(file_, dict, kMaxTableBytes, work_, out, nullptr) && out.codec == ImageCodec::None;
    }

    bool Sampled(const PdfValue& dict, Part& part) {
        std::vector<double> sizes, decode;
        if (part.outputs == 0 || part.inputs > kMaxSampledInputs || !Numbers(dict, "Size", kMaxSampledInputs, sizes) ||
            sizes.size() != part.inputs || !Numbers(dict, "Encode", 2 * kMaxSampledInputs, part.encode) ||
            !Numbers(dict, "Decode", 2 * kMaxValues, decode)) {
            return false;
        }
        size_t count = part.outputs;
        const bool encoded = part.encode.size() == 2 * part.inputs;
        if (!encoded) part.encode.resize(2 * part.inputs);
        for (size_t i = 0; i < part.inputs; i++) {
            part.size[i] = static_cast<size_t>(Within(sizes[i], 0, static_cast<double>(kMaxSamples + 1)));
            if (part.size[i] == 0 || part.size[i] > kMaxSamples / count) return false;
            count *= part.size[i];
            if (!encoded) {
                part.encode[2 * i] = 0;
                part.encode[2 * i + 1] = static_cast<double>(part.size[i] - 1);
            }
        }
        samples_ += count;
        const int64_t bits = file_.Get(dict, "BitsPerSample").Int(0);
        DecodedStream data;
        if (samples_ > kMaxSamples ||
            (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 12 && bits != 16 && bits != 24 && bits != 32) ||
            !Data(dict, data)) {
            return false;
        }
        const size_t depth = static_cast<size_t>(bits);
        if (data.data.bytes.size() < (count * depth + 7) / 8 || !work_.Decode(4 * count)) return false;
        if (decode.size() != part.range.size()) decode = part.range;
        const double most = static_cast<double>((uint64_t(1) << depth) - 1);
        const uint8_t* at = reinterpret_cast<const uint8_t*>(data.data.bytes.data());
        uint64_t held = 0;
        size_t have = 0;
        part.samples.resize(count);
        for (size_t i = 0; i < count; i++) {
            while (have < depth) {
                held = held << 8 | *at++;
                have += 8;
            }
            have -= depth;
            const double sample = static_cast<double>(held >> have & ((uint64_t(1) << depth) - 1));
            const double* const pair = &decode[2 * (i % part.outputs)];
            part.samples[i] = static_cast<float>(Within(pair[0] + sample * (pair[1] - pair[0]) / most, -1e30, 1e30));
        }
        part.cost = static_cast<uint32_t>(10 + (part.outputs << part.inputs) * 2);
        return true;
    }

    bool Exponential(const PdfValue& dict, Part& part) const {
        if (part.inputs != 1 || !Numbers(dict, "C0", kMaxValues, part.c0) || !Numbers(dict, "C1", kMaxValues, part.c1)) {
            return false;
        }
        const size_t outputs = std::max<size_t>({part.c0.size(), part.c1.size(), 1});
        if (part.c0.empty()) part.c0.assign(outputs, 0);
        if (part.c1.empty()) part.c1.assign(outputs, 1);
        if (part.c0.size() != outputs || part.c1.size() != outputs) return false;
        part.outputs = outputs;
        file_.Number(file_.Get(dict, "N"), part.exponent);
        part.cost = static_cast<uint32_t>((part.exponent == 1 ? 5 : 60) + 2 * outputs);
        return true;
    }

    bool Stitching(const PdfValue& dict, Part& part, int depth) {
        const auto pieces = file_.Get(dict, "Functions").Array();
        if (part.inputs != 1 || pieces.empty() || pieces.size() > kMaxParts ||
            !Numbers(dict, "Bounds", kMaxParts, part.bounds) || !Numbers(dict, "Encode", 2 * kMaxParts, part.encode) ||
            part.bounds.size() != pieces.size() - 1 || part.encode.size() != 2 * pieces.size()) {
            return false;
        }
        part.bounds.insert(part.bounds.begin(), part.domain[0]);
        part.bounds.push_back(part.domain[1]);
        part.outputs = 0;
        for (const PdfValue& piece : pieces) {
            const int64_t index = Read(piece, 1, depth + 1);
            if (index < 0) return false;
            const Part& own = out_.parts_[static_cast<size_t>(index)];
            if (part.outputs != 0 && own.outputs != part.outputs) return false;
            part.outputs = own.outputs;
            part.cost = std::max(part.cost, own.cost);
            part.pieces.push_back(static_cast<uint32_t>(index));
        }
        part.cost += 10;
        return true;
    }

    bool Calculator(const PdfValue& dict, Part& part) {
        DecodedStream data;
        if (part.outputs == 0 || !Data(dict, data)) return false;
        syntax::Cursor cursor{data.data.bytes, 0};
        syntax::SkipSpace(cursor);
        if (cursor.Peek() != '{') return false;
        cursor.pos++;
        if (!Braces(cursor, part.steps, 0)) return false;
        part.cost = static_cast<uint32_t>(20 + 4 * part.steps.size());
        return true;
    }

    bool AddStep(std::vector<Step>& steps, const Step& step) {
        steps.push_back(step);
        return ++steps_ <= kMaxSteps;
    }

    // The code up to the closing brace. What `if` and `ifelse` choose from becomes jumps forward, so
    // that no function runs longer than it is.
    bool Braces(syntax::Cursor& c, std::vector<Step>& steps, int depth) {
        if (depth > kMaxBraces) return false;
        for (;;) {
            syntax::SkipSpace(c);
            if (c.AtEnd()) return false;
            if (c.Peek() == '}') {
                c.pos++;
                return true;
            }
            if (c.Peek() == '{') {
                if (!Choice(c, steps, depth)) return false;
                continue;
            }
            const std::string_view token = syntax::ReadToken(c);
            PdfValue number;
            if (token == "true" || token == "false") {
                if (!AddStep(steps, {Op::PushTruth, 0, 0, token == "true" ? 1.0 : 0.0})) return false;
            } else if (syntax::ParseNumber(token, number)) {
                if (!AddStep(steps, {Op::Push, 0, 0, Within(number.Number(), -kHuge, kHuge)})) return false;
            } else {
                const auto op = std::find_if(std::begin(kOps), std::end(kOps), [&](const OpName& o) { return o.name == token; });
                if (op == std::end(kOps) || !AddStep(steps, {op->op, op->operands, 0, 0})) return false;
            }
        }
    }

    // `{...} if` or `{...} {...} ifelse`, the cursor at the first brace.
    bool Choice(syntax::Cursor& c, std::vector<Step>& steps, int depth) {
        const size_t unless = steps.size();
        c.pos++;
        if (!AddStep(steps, {Op::JumpUnless, 1, 0, 0}) || !Braces(c, steps, depth + 1)) return false;
        syntax::SkipSpace(c);
        if (c.Peek() != '{') {
            steps[unless].target = static_cast<uint32_t>(steps.size());
            return syntax::ReadToken(c) == "if";
        }
        const size_t past = steps.size();
        c.pos++;
        if (!AddStep(steps, {Op::Jump, 0, 0, 0})) return false;
        steps[unless].target = static_cast<uint32_t>(steps.size());
        if (!Braces(c, steps, depth + 1)) return false;
        steps[past].target = static_cast<uint32_t>(steps.size());
        syntax::SkipSpace(c);
        return syntax::ReadToken(c) == "ifelse";
    }

    const PdfFile& file_;
    PageWork& work_;
    PdfFunction& out_;
    size_t read_ = 0;
    size_t samples_ = 0;
    size_t steps_ = 0;
};

std::shared_ptr<const PdfFunction> PdfFunction::Read(const PdfFile& file, const PdfValue& value, int inputs, PageWork& work,
                                                     std::string* reason) {
    const auto fail = [&] {
        if (reason) *reason = work.Stopped() ? "budget" : "function";
        return nullptr;
    };
    if (inputs < 1 || inputs > kMaxValues) return fail();
    const std::shared_ptr<PdfFunction> out(new PdfFunction());
    Reader reader(file, work, *out);
    const PdfValue& resolved = file.Resolve(value);
    const bool list = resolved.IsArray();
    const size_t count = list ? resolved.Array().size() : 1;
    if (count == 0 || count > static_cast<size_t>(kMaxValues)) return fail();
    for (size_t i = 0; i < count; i++) {
        const int64_t root = reader.Read(list ? resolved.Array()[i] : resolved, static_cast<size_t>(inputs), 0);
        if (root < 0) return fail();
        const Part& part = out->parts_[static_cast<size_t>(root)];
        if (count > 1 && part.outputs != 1) return fail();
        out->outputs_ += static_cast<int>(part.outputs);
        out->cost_ += part.cost;
        out->roots_.push_back(static_cast<uint32_t>(root));
    }
    out->inputs_ = inputs;
    return out;
}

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
        size_t piece = 0;
        while (piece + 1 < part.pieces.size() && x[0] >= part.bounds[piece + 1]) piece++;
        const double from = part.bounds[piece], span = part.bounds[piece + 1] - from;
        const double e0 = part.encode[2 * piece], e1 = part.encode[2 * piece + 1];
        const double encoded = span > 0 ? e0 + (x[0] - from) * (e1 - e0) / span : e0;
        Eval(parts_[part.pieces[piece]], &encoded, out);
    } else {
        Calculate(part, x, out);
    }
    const bool ranged = !part.range.empty();
    for (size_t j = 0; j < part.outputs; j++) {
        out[j] = ranged ? Within(out[j], part.range[2 * j], part.range[2 * j + 1]) : Within(out[j], -kHuge, kHuge);
    }
}

// Linear between the samples around the point, in every input.
void PdfFunction::Sample(const Part& part, const double* in, double* out) {
    size_t base = 0, stride = part.outputs;
    size_t steps[kMaxSampledInputs];
    double weights[kMaxSampledInputs];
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
            b = Within(value, -kHuge, kHuge);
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
