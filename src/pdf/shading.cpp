// SPDX-License-Identifier: Apache-2.0
#include "pdf/shading.h"

#include "gfx/canvas.h"
#include "gfx/kernels.h"
#include "pdf/numeric.h"

#include <algorithm>
#include <utility>

namespace rgui::pdf {
namespace {

using gfx::Matrix;
using gfx::RectI;
using gfx::Shader;
using RayoMd::ExactMath::Floor;
using RayoMd::ExactMath::Sqrt;

// Units of PageWork::Pay to place a shading, without its steps.
constexpr uint64_t kPlaceUnits = 1000;

// a x + b y + c at the centre of pixel (x, y): what a coordinate of another space is, seen from the device's.
struct Plane {
    double a = 0, b = 0, c = 0;

    double At(double x, double y) const { return a * (x + 0.5) + b * (y + 0.5) + c; }
    Plane Times(double k) const { return {a * k, b * k, c * k}; }
    Plane Plus(double k) const { return {a, b, c + k}; }
};
Plane operator+(const Plane& p, const Plane& q) {
    return {p.a + q.a, p.b + q.b, p.c + q.c};
}

// The planes of the coordinates of a space that `toDevice` maps; false when it cannot be undone.
bool FromDevice(const Matrix& toDevice, Plane& x, Plane& y) {
    Matrix m;
    if (!toDevice.Invert(m)) return false;
    x = {m.a, m.c, m.e};
    y = {m.b, m.d, m.f};
    return true;
}

// ---- axial ---------------------------------------------------------------------------

using Steps = std::shared_ptr<const ShadingColors::Steps>;

class AxialShader final : public Shader {
public:
    // `at`: the index of a pixel's step.
    AxialShader(Steps steps, const Plane& at) : steps_(std::move(steps)), at_(at) {}

    void Row(int y, int x0, int n, uint32_t* out) const override {
        kernels_.shadeLine(out, steps_->colors.data(), steps_->Last(), ToFloat(at_.At(0, y)), ToFloat(at_.a), x0,
                           static_cast<size_t>(n));
    }
    bool Opaque() const override { return steps_->Opaque(); }

private:
    Steps steps_;
    Plane at_;
    const gfx::Kernels& kernels_ = gfx::ActiveKernels();
};

class AxialShading final : public Shading {
public:
    AxialShading(ShadingColors colors, const double (&coords)[4]) : colors_(std::move(colors)) {
        std::copy(coords, coords + 4, coords_);
    }

    std::unique_ptr<Shader> Draw(const Matrix& toDevice, const RectI&, uint32_t nothing, PageWork& work) const override {
        Plane x, y;
        const double dx = coords_[2] - coords_[0], dy = coords_[3] - coords_[1], square = dx * dx + dy * dy;
        if (!(square > 0) || !FromDevice(toDevice, x, y)) return nullptr;
        // The place of the pixel's foot on the axis.
        const Plane t = x.Plus(-coords_[0]).Times(dx / square) + y.Plus(-coords_[1]).Times(dy / square);
        Steps steps = colors_.StepsOver(1 / Sqrt(t.a * t.a + t.b * t.b), nothing, work);
        if (!steps) return nullptr;
        const Plane at = t.Times(static_cast<double>(steps->Count())).Plus(1);
        return std::make_unique<AxialShader>(std::move(steps), at);
    }

private:
    ShadingColors colors_;
    double coords_[4];
};

// ---- radial --------------------------------------------------------------------------

// Two circles of which one holds the other: every pixel lies on exactly one circle between them or beyond.
class NestedShader final : public Shader {
public:
    // The index of a pixel's step is w + sign sqrt(u^2 + v^2).
    NestedShader(Steps steps, const Plane& u, const Plane& v, const Plane& w, float sign)
        : steps_(std::move(steps)), u_(u), v_(v), w_(w), sign_(sign) {}

    void Row(int y, int x0, int n, uint32_t* out) const override {
        const auto first = [y](const Plane& p) { return ToFloat(p.At(0, y)); };
        const auto step = [](const Plane& p) { return ToFloat(p.a); };
        const gfx::CirclesRow row{first(u_), step(u_), first(v_), step(v_), first(w_), step(w_), sign_};
        kernels_.shadeCircles(out, steps_->colors.data(), steps_->Last(), &row, x0, static_cast<size_t>(n));
    }
    bool Opaque() const override { return steps_->Opaque(); }

private:
    Steps steps_;
    Plane u_, v_, w_;
    float sign_;
    const gfx::Kernels& kernels_ = gfx::ActiveKernels();
};

struct Circles {
    double x, y, r;     // the first
    double dx, dy, dr;  // to the second
};

// The other circles, whose sides are two lines: a pixel between those lies on two of them or on none, and
// takes the later one that has a radius and is painted.
class ConeShader final : public Shader {
public:
    static constexpr uint64_t kUnits = 20;  // a pixel

    ConeShader(Steps steps, const Circles& circles, const bool (&extend)[2], const Plane& x, const Plane& y, uint32_t nothing,
               PageWork& work)
        : steps_(std::move(steps)), c_(circles), x_(x.Plus(-circles.x)), y_(y.Plus(-circles.y)), nothing_(nothing),
          work_(work) {
        std::copy(extend, extend + 2, extend_);
        a_ = c_.dx * c_.dx + c_.dy * c_.dy - c_.dr * c_.dr;
        // Of circles that touch it is 0 but for rounding, which would give them a second root far off.
        const double none = 1e-9 * c_.dr * c_.dr;
        if (a_ < none && a_ > -none) a_ = 0;
    }

    void Row(int y, int x0, int n, uint32_t* out) const override {
        std::fill(out, out + n, nothing_);
        if (!work_.Pay(kUnits * static_cast<uint64_t>(n))) return;
        const double count = static_cast<double>(steps_->Count());
        for (int i = 0; i < n; i++) {
            double t = 0;
            if (Place(x_.At(x0 + i, y), y_.At(x0 + i, y), t)) {
                out[i] = steps_->colors[static_cast<size_t>(1 + Within(t, 0, 1 - 1.0 / 4096) * count)];
            }
        }
    }

private:
    // Of |p - t d| = r + t dr, that is a t^2 - 2 b t + c = 0, the root for `x`, `y` from the first centre.
    bool Place(double x, double y, double& t) const {
        const double b = x * c_.dx + y * c_.dy + c_.r * c_.dr, c = x * x + y * y - c_.r * c_.r, square = b * b - a_ * c;
        if (!(square >= 0)) return false;
        const double q = b + (b < 0 ? -Sqrt(square) : Sqrt(square));
        const double one = q / a_, other = c / q;  // either may be no number, which is no root
        const double later = one > other ? one : other, earlier = one > other ? other : one;
        for (const double root : {later, earlier}) {
            t = root;
            if (Finite(t) && c_.r + t * c_.dr >= 0 && (t >= 0 || extend_[0]) && (t <= 1 || extend_[1])) return true;
        }
        return false;
    }

    Steps steps_;
    Circles c_;
    bool extend_[2];
    Plane x_, y_;
    uint32_t nothing_;
    PageWork& work_;
    double a_;
};

class RadialShading final : public Shading {
public:
    RadialShading(ShadingColors colors, const double (&coords)[6], const bool (&extend)[2])
        : colors_(std::move(colors)),
          c_{coords[0], coords[1], coords[2], coords[3] - coords[0], coords[4] - coords[1], coords[5] - coords[2]} {
        std::copy(extend, extend + 2, extend_);
    }

    std::unique_ptr<Shader> Draw(const Matrix& toDevice, const RectI&, uint32_t nothing, PageWork& work) const override {
        Plane x, y;
        if (!FromDevice(toDevice, x, y)) return nullptr;
        const double distance = Sqrt(c_.dx * c_.dx + c_.dy * c_.dy), dr = c_.dr < 0 ? -c_.dr : c_.dr;
        const double area = toDevice.a * toDevice.d - toDevice.b * toDevice.c;
        if (!(distance + dr > 0)) return nullptr;
        const double pixels = (distance + dr) * Sqrt(area < 0 ? -area : area);
        Steps steps = colors_.StepsOver(pixels, nothing, work);
        if (!steps) return nullptr;
        // Nearly touching circles want more digits than a float has.
        if (distance > 0.99 * dr) return std::make_unique<ConeShader>(std::move(steps), c_, extend_, x, y, nothing, work);
        // Along the line of the centres and across it, from the first centre. With a = distance^2 - dr^2 < 0
        // the discriminant is a sum of squares, (dr along + r distance)^2 - a across^2.
        const double ux = distance > 0 ? c_.dx / distance : 1, uy = distance > 0 ? c_.dy / distance : 0;
        const Plane fromX = x.Plus(-c_.x), fromY = y.Plus(-c_.y);
        const Plane along = fromX.Times(ux) + fromY.Times(uy), across = fromX.Times(-uy) + fromY.Times(ux);
        const double a = dr * dr - distance * distance, scale = static_cast<double>(steps->Count()) / a;
        const Plane u = along.Times(c_.dr * scale).Plus(c_.r * distance * scale), v = across.Times(Sqrt(a) * scale);
        const Plane w = along.Times(-distance * scale).Plus(-c_.r * c_.dr * scale + 1);
        return std::make_unique<NestedShader>(std::move(steps), u, v, w, c_.dr < 0 ? -1.0f : 1.0f);
    }

private:
    ShadingColors colors_;
    Circles c_;
    bool extend_[2];
};

// ---- function-based ------------------------------------------------------------------

class FunctionShading final : public Shading {
public:
    FunctionShading(const ColorSpace& space, std::shared_ptr<const PdfFunction> function, const double (&domain)[4],
                    const Matrix& matrix)
        : space_(space), function_(std::move(function)), matrix_(matrix) {
        std::copy(domain, domain + 4, domain_);
    }

    std::unique_ptr<Shader> Draw(const Matrix& toDevice, const RectI&, uint32_t nothing, PageWork& work) const override {
        Plane x, y;
        if (!FromDevice(matrix_.Multiply(toDevice), x, y)) return nullptr;
        return std::make_unique<ValueShader>(*this, x, y, nothing, work);
    }

private:
    class ValueShader final : public Shader {
    public:
        ValueShader(const FunctionShading& shading, const Plane& x, const Plane& y, uint32_t nothing, PageWork& work)
            : s_(shading), x_(x), y_(y), nothing_(nothing), work_(work),
              cost_(shading.function_->Cost() + shading.space_.Cost()) {}

        void Row(int y, int x0, int n, uint32_t* out) const override {
            double values[ColorSpace::kMaxComponents];
            for (int i = 0; i < n; i++) {
                const double in[2] = {x_.At(x0 + i, y), y_.At(x0 + i, y)};
                const double* const d = s_.domain_;
                const bool inside = in[0] >= d[0] && in[0] <= d[1] && in[1] >= d[2] && in[1] <= d[3];
                out[i] = nothing_;
                if (!inside || !work_.Pay(cost_)) continue;
                s_.function_->Eval(in, values);
                out[i] = s_.space_.Rgb(values);
            }
        }

    private:
        const FunctionShading& s_;
        Plane x_, y_;
        uint32_t nothing_;
        PageWork& work_;
        uint32_t cost_;
    };

    const ColorSpace& space_;
    std::shared_ptr<const PdfFunction> function_;
    double domain_[4];
    Matrix matrix_;
};

// ---- the box -------------------------------------------------------------------------

// Another shader where a rectangle of the shading's space is.
class BoxedShader final : public Shader {
public:
    BoxedShader(std::unique_ptr<Shader> inner, const PdfRect& box, const Plane& x, const Plane& y)
        : inner_(std::move(inner)), box_(box), x_(x), y_(y) {}

    void Row(int y, int x0, int n, uint32_t* out) const override {
        // In columns of the device, so that its edges are the same from wherever a row begins.
        double from = x0, to = x0 + n;
        Cut(x_.At(0, y), x_.a, box_.x0, box_.x1, from, to);
        Cut(y_.At(0, y), y_.a, box_.y0, box_.y1, from, to);
        from = Within(from, x0, x0 + n);
        const int first = static_cast<int>(-Floor(-from)) - x0, end = static_cast<int>(-Floor(-Within(to, from, x0 + n))) - x0;
        std::fill(out, out + first, 0u);
        if (first < end) inner_->Row(y, x0 + first, end - first, out + first);
        std::fill(out + end, out + n, 0u);
    }
    size_t Bytes() const override { return inner_->Bytes(); }

private:
    // Cuts [from, to) to the x of which at + by x lies within [low, high).
    static void Cut(double at, double by, double low, double high, double& from, double& to) {
        if (by == 0) {
            if (!(at >= low && at < high)) to = from;
            return;
        }
        const double a = (low - at) / by, b = (high - at) / by;
        from = std::max(from, std::min(a, b));
        to = std::min(to, std::max(a, b));
    }

    std::unique_ptr<Shader> inner_;
    PdfRect box_;
    Plane x_, y_;
};

} // namespace

// ---- colours -------------------------------------------------------------------------

double ShadingColors::PlaceOf(double input) const {
    return Within((input - from_) / (to_ - from_), 0, 1);
}

std::shared_ptr<const ShadingColors::Steps> ShadingColors::StepsOver(double pixels, uint32_t nothing, PageWork& work) const {
    size_t count = kMinSteps;
    while (count < kMaxSteps && static_cast<double>(count) < 2 * pixels) count *= 2;
    if (last_ && last_->Count() == count && last_->nothing == nothing) return last_;
    if (!work.Pay((count + 2) * ((function_ ? function_->Cost() : 0) + space_.Cost()))) return nullptr;
    const auto color = [this](double place) {
        const double at = from_ + (to_ - from_) * place;
        if (!function_) return space_.Rgb(&at);
        double values[ColorSpace::kMaxComponents];
        function_->Eval(&at, values);
        return space_.Rgb(values);
    };
    auto steps = std::make_shared<Steps>(Steps{std::vector<uint32_t>(count + 2), nothing});
    for (size_t i = 0; i < count; i++) {
        steps->colors[i + 1] = color((static_cast<double>(i) + 0.5) / static_cast<double>(count));
    }
    steps->colors.front() = before_ ? color(0) : nothing;
    steps->colors.back() = past_ ? color(1) : nothing;
    last_ = steps;
    return steps;
}

// ---- reading -------------------------------------------------------------------------

std::unique_ptr<const Shading> Shading::Read(const PdfFile& file, const PdfValue& entry, const ColorSpace& space,
                                             StreamCache* streams, PageWork& work, std::string* reason) {
    const auto fail = [&](const char* what) {
        if (reason) *reason = std::string("shading:") + what;
        return nullptr;
    };
    const PdfValue& dict = file.Resolve(entry);
    const int64_t type = file.Get(dict, "ShadingType").Int(0);
    const PdfValue& function = file.Get(dict, "Function");
    std::shared_ptr<const PdfFunction> values;
    if (!function.IsNull() || type <= 3) {
        values = PdfFunction::Read(file, function, type == 1 ? 2 : 1, work, nullptr);
        if (!values || values->Outputs() != space.Components()) return fail("function");
    }
    double domain[4] = {0, 1, 0, 1};
    file.Numbers(file.Get(dict, "Domain"), domain, type == 1 ? 4 : 2);
    bool extend[2] = {};
    const PdfSpan<PdfValue> ends = file.Get(dict, "Extend").Array();
    for (size_t i = 0; i < 2 && ends.size() == 2; i++) extend[i] = file.Resolve(ends[i]).Bool();

    std::unique_ptr<Shading> out;
    ShadingColors colors(space, values, domain[0], domain[1], extend[0], extend[1]);
    const PdfValue& coords = file.Get(dict, "Coords");
    double c[6];
    switch (type) {
        case 1: {
            double m[6] = {1, 0, 0, 1, 0, 0};
            file.Numbers(file.Get(dict, "Matrix"), m, 6);
            const Matrix matrix{m[0], m[1], m[2], m[3], m[4], m[5]};
            out = std::make_unique<FunctionShading>(space, std::move(values), domain, matrix);
            break;
        }
        case 2: {
            double ends4[4];
            if (!file.Numbers(coords, ends4, 4)) return fail("coords");
            out = std::make_unique<AxialShading>(std::move(colors), ends4);
            break;
        }
        case 3:
            if (!file.Numbers(coords, c, 6) || c[2] < 0 || c[5] < 0) return fail("coords");
            out = std::make_unique<RadialShading>(std::move(colors), c, extend);
            break;
        case 4: case 5: case 6: case 7: {
            PdfData data;
            const bool read = streams ? streams->Load(file, entry, work, data, nullptr)
                                      : DecodeContent(file, entry, work, data, nullptr);
            if (!read) return fail("data");
            if (!values && space.Components() > kMeshInks) fail("inks");  // drawn, with their colours mixed as seen
            out = ReadMesh(file, dict, static_cast<int>(type), std::move(data), space, std::move(values));
            if (!out) return fail("mesh");
            break;
        }
        default: return fail(std::to_string(type).c_str());
    }
    const int components = space.Components();
    double background[ColorSpace::kMaxComponents];
    if (file.Numbers(file.Get(dict, "Background"), background, static_cast<size_t>(components))) {
        out->background_ = space.Rgb(background);
    }
    out->boxed_ = file.Rect(file.Get(dict, "BBox"), out->box_);
    return out;
}

std::unique_ptr<Shader> Shading::Place(const Matrix& toDevice, const RectI& area, bool ground, PageWork& work) const {
    if (area.Empty() || !work.Pay(kPlaceUnits)) return nullptr;
    std::unique_ptr<Shader> shader = Draw(toDevice, area, ground ? background_ : 0, work);
    Plane x, y;
    if (!shader || !boxed_ || !FromDevice(toDevice, x, y)) return shader;
    return std::make_unique<BoxedShader>(std::move(shader), box_, x, y);
}

} // namespace rgui::pdf
