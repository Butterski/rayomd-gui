// SPDX-License-Identifier: Apache-2.0
#include "pdf/function_parts.h"

#include "pdf/filters.h"
#include "pdf/numeric.h"
#include "pdf/syntax.h"

#include <algorithm>
#include <iterator>
#include <string_view>

namespace rgui::pdf {
namespace {

// Braces within braces of a calculator function.
constexpr int kMaxBraces = 32;

using Op = PdfFunction::Step::Op;

struct OpName {
    std::string_view name;
    Op op;
    uint8_t operands;   // it needs on the stack
    uint8_t units = 5;  // of PageWork::Pay that it takes at most
};

constexpr OpName kOps[] = {
    {"abs", Op::Abs, 1},        {"add", Op::Add, 2},        {"atan", Op::Atan, 2, 35},        {"ceiling", Op::Ceiling, 1, 9},
    {"cos", Op::Cos, 1, 32},    {"cvi", Op::Cvi, 1, 9},     {"cvr", Op::Cvr, 1},              {"div", Op::Div, 2},
    {"exp", Op::Exp, 2, 60},    {"floor", Op::Floor, 1, 9}, {"idiv", Op::Idiv, 2, 18},        {"ln", Op::Ln, 1, 20},
    {"log", Op::Log, 1, 20},    {"mod", Op::Mod, 2, 8},     {"mul", Op::Mul, 2},              {"neg", Op::Neg, 1},
    {"round", Op::Round, 1, 9}, {"sin", Op::Sin, 1, 32},    {"sqrt", Op::Sqrt, 1, 9},         {"sub", Op::Sub, 2},
    {"and", Op::And, 2},        {"eq", Op::Eq, 2},          {"truncate", Op::Truncate, 1, 9}, {"bitshift", Op::Bitshift, 2},
    {"ge", Op::Ge, 2},          {"gt", Op::Gt, 2},          {"le", Op::Le, 2},                {"lt", Op::Lt, 2},
    {"ne", Op::Ne, 2},          {"not", Op::Not, 1},        {"or", Op::Or, 2},                {"xor", Op::Xor, 2},
    {"copy", Op::Copy, 1, 80},  {"dup", Op::Dup, 1},        {"exch", Op::Exch, 2},            {"index", Op::Index, 1},
    {"pop", Op::Pop, 1},        {"roll", Op::Roll, 2, 200},
};

} // namespace

PdfFunction::PdfFunction() = default;
PdfFunction::~PdfFunction() = default;

class PdfFunction::Reader {
public:
    Reader(const PdfFile& file, PageWork& work, PdfFunction& out) : file_(file), work_(work), out_(out) {}

    // Reads one function; its index in the parts, or -1.
    int64_t Read(const PdfValue& value, size_t inputs, int depth) {
        const PdfValue& dict = file_.Resolve(value);
        if (!dict.IsDict() || depth > kMaxDepth || ++read_ > kMaxParts || !work_.Pay(kReadUnits)) return -1;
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
        if (!file_.Numbers(file_.Get(dict, key), out.data(), out.size())) return items.empty();
        for (double& v : out) v = Within(v, -kHugeValue, kHugeValue);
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
        constexpr size_t kMost = Part::kMaxSampledInputs;
        if (part.outputs == 0 || part.inputs > kMost || !Numbers(dict, "Size", kMost, sizes) ||
            sizes.size() != part.inputs || !Numbers(dict, "Encode", 2 * kMost, part.encode) ||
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
        if (data.data.bytes.size() < (count * depth + 7) / 8 || !work_.Pay(4 * count)) return false;
        if (decode.size() != part.range.size()) decode = part.range;
        const double most = static_cast<double>((uint64_t(1) << depth) - 1);
        const uint8_t* at = reinterpret_cast<const uint8_t*>(data.data.bytes.data());
        uint64_t held = 0;
        size_t have = 0;
        part.samples.resize(count);
        float* const samples = part.samples.data();
        const double* pair = decode.data();
        for (size_t i = 0; i < count; i++) {
            while (have < depth) {
                held = held << 8 | *at++;
                have += 8;
            }
            have -= depth;
            const double sample = static_cast<double>(held >> have & ((uint64_t(1) << depth) - 1));
            samples[i] = static_cast<float>(Within(pair[0] + sample * (pair[1] - pair[0]) / most, -1e30, 1e30));
            pair += 2;
            if (pair == decode.data() + decode.size()) pair = decode.data();
        }
        part.cost = static_cast<uint32_t>(20 + 20 * part.inputs + ((10 + part.outputs + part.outputs / 2) << part.inputs));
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
        part.cost = static_cast<uint32_t>((part.exponent == 1 ? 25 : 80) + 3 * outputs);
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
        part.cost += 60;
        return true;
    }

    bool Calculator(const PdfValue& dict, Part& part) {
        DecodedStream data;
        if (part.outputs == 0 || !Data(dict, data)) return false;
        if (!work_.Pay(data.data.bytes.size())) return false;
        units_ = 0;
        syntax::Cursor cursor{data.data.bytes, 0};
        syntax::SkipSpace(cursor);
        if (cursor.Peek() != '{') return false;
        cursor.pos++;
        if (!Braces(cursor, part.steps, 0)) return false;
        part.cost = 20 + units_;
        return true;
    }

    bool AddStep(std::vector<Step>& steps, const Step& step, uint32_t units = 4) {
        steps.push_back(step);
        units_ += units;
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
                if (!AddStep(steps, {Op::Push, 0, 0, Within(number.Number(), -kHugeValue, kHugeValue)})) return false;
            } else {
                const auto named = [&](const OpName& o) { return o.name == token; };
                const auto op = std::find_if(std::begin(kOps), std::end(kOps), named);
                if (op == std::end(kOps) || !AddStep(steps, {op->op, op->operands, 0, 0}, op->units)) return false;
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
    uint32_t units_ = 0;  // of the program being read: each of its steps runs once at most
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
    return out;
}

} // namespace rgui::pdf
