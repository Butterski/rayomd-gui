// SPDX-License-Identifier: Apache-2.0
// Meshes of triangles and patches (shading types 4 to 7) into pixels of their own. The data are read
// anew each time a mesh is placed: what they become depends on its size.
#include "pdf/shading.h"

#include "gfx/mesh.h"
#include "gfx/surface.h"
#include "pdf/numeric.h"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <utility>
#include <vector>

namespace rgui::pdf {
namespace {

using gfx::Matrix;
using gfx::MeshPoint;
using gfx::RectI;

// Units of PageWork::Pay to read a vertex, without its colour, and to set out a patch.
constexpr uint64_t kVertexUnits = 60, kPatchUnits = 400;
// The squares of a patch along one side at most, a power of two.
constexpr int kMaxSquares = 64;
// How often the sides of a triangle are halved to follow the colours of its space, and by how many levels
// they may be off from those between the ends.
constexpr int kMaxHalvings = 5;
constexpr int kMostOff = 2;
constexpr double kInfinity = std::numeric_limits<double>::infinity();

// Numbers of up to 32 bits, most significant bit first; zeros past the end, which PastEnd tells of.
class BitReader {
public:
    explicit BitReader(std::string_view data) : data_(data) {}

    bool AtEnd() const { return at_ >= data_.size(); }
    bool PastEnd() const { return at_ > data_.size(); }
    uint32_t Bits(int n) {
        while (have_ < n) {
            held_ = held_ << 8 | (at_ < data_.size() ? static_cast<uint8_t>(data_[at_]) : 0u);
            at_++;
            have_ += 8;
        }
        have_ -= n;
        return static_cast<uint32_t>(held_ >> have_ & ((uint64_t(1) << n) - 1));
    }
    // On to the next whole byte.
    void Align() { have_ = 0; }

private:
    std::string_view data_;
    size_t at_ = 0;
    uint64_t held_ = 0;
    int have_ = 0;
};

// How a mesh's data are written.
struct Format {
    int type = 4;
    int coordinateBits = 0, componentBits = 0, flagBits = 0;
    int perRow = 0;     // type 5: vertices
    int components = 0;  // of a colour, or 1 for the input of the function
    double decode[4 + 2 * ColorSpace::kMaxComponents] = {};
};

class MeshShader final : public gfx::Shader {
public:
    // Covers `area`; `nothing` where no triangle is, too.
    MeshShader(const RectI& area, uint32_t nothing) : area_(area), nothing_(nothing) {
        gfx::Fill(pixels_, static_cast<size_t>(area.Width()) * static_cast<size_t>(area.Height()), nothing);
    }

    uint32_t* Pixels() { return pixels_.data(); }
    size_t Bytes() const override { return pixels_.capacity() * sizeof(uint32_t); }
    void Row(int y, int x0, int n, uint32_t* out) const override {
        const int from = std::clamp(area_.x0 - x0, 0, n), to = std::clamp(area_.x1 - x0, from, n);
        if (y < area_.y0 || y >= area_.y1 || from == to) {
            std::fill(out, out + n, nothing_);
            return;
        }
        std::fill(out, out + from, nothing_);
        const uint32_t* const row = pixels_.data() + static_cast<ptrdiff_t>(y - area_.y0) * area_.Width();
        std::copy(row + (x0 + from - area_.x0), row + (x0 + to - area_.x0), out + from);
        std::fill(out + to, out + n, nothing_);
    }

private:
    RectI area_;
    uint32_t nothing_;
    gfx::PixelVector pixels_;
};

// Reads a mesh's data and draws its triangles.
class MeshReader {
public:
    MeshReader(std::string_view data, const Format& format, const ShadingColors& colors, const ShadingColors::Steps* steps,
               const Matrix& toDevice, const RectI& area, uint32_t* pixels, PageWork& work)
        : bits_(data), format_(format), colors_(colors), steps_(steps),
          inks_(!steps && colors.Space().Kind() == ColorSpace::Family::Cmyk), partScale_(PartScale(steps, colors.Space())),
          toDevice_(toDevice), area_(area), work_(work),
          painter_(pixels, area, steps ? steps->colors.data() : nullptr, steps ? steps->Last() : 0, work, inks_) {}

    void Draw() {
        if (format_.type == 4) {
            Triangles();
        } else if (format_.type == 5) {
            Lattice();
        } else {
            Patches();
        }
    }

private:
    bool More() const { return !bits_.AtEnd() && !work_.Stopped(); }

    double Value(int bits, int pair) {
        const double most = static_cast<double>((uint64_t(1) << bits) - 1);
        const double low = format_.decode[2 * pair], high = format_.decode[2 * pair + 1];
        return low + bits_.Bits(bits) * (high - low) / most;
    }
    void ReadPlace(double& x, double& y) {
        const double u = Value(format_.coordinateBits, 0), v = Value(format_.coordinateBits, 1);
        toDevice_.Apply(u, v, x, y);
    }
    void ReadColor(float (&out)[4]) {
        double c[ColorSpace::kMaxComponents];
        for (int i = 0; i < format_.components; i++) c[i] = Value(format_.componentBits, 2 + i);
        if (steps_) {
            out[0] = static_cast<float>(1 + colors_.PlaceOf(c[0]) * static_cast<double>(steps_->Count()));
            return;
        }
        if (inks_) {
            for (int i = 0; i < 4; i++) out[i] = static_cast<float>(Within(c[i], 0, 1) * 255);
            return;
        }
        if (partScale_ > 0) {
            for (int i = 0; i < format_.components; i++) out[i] = ToFloat(c[i] * partScale_);
            return;
        }
        Levels(colors_.Space().Rgb(c), out);
    }
    static void Levels(uint32_t color, float (&out)[4]) {
        for (int i = 0; i < 3; i++) out[i] = static_cast<float>(color >> 8 * i & 255);
    }

    // For a space whose colours do not lie on straight lines between two of them, Lab and those of several
    // inks: what its components are times in MeshPoint::c, to be about levels. Else 0, and so for more inks
    // than MeshPoint holds, whose colours are mixed as they are seen.
    static double PartScale(const ShadingColors::Steps* steps, const ColorSpace& space) {
        if (steps || space.Components() > kMeshInks) return 0;
        return space.Kind() == ColorSpace::Family::Lab ? 1 : space.Kind() == ColorSpace::Family::Tint ? 255 : 0;
    }

    // Draws a triangle of the points read.
    void Triangle(const MeshPoint& a, const MeshPoint& b, const MeshPoint& c) {
        if (partScale_ > 0) {
            Bent({a, Seen(a)}, {b, Seen(b)}, {c, Seen(c)}, 0);
        } else {
            painter_.Triangle(a, b, c);
        }
    }

    // A corner by its components and by the colour they are.
    struct Corner {
        MeshPoint parts, seen;
    };
    MeshPoint Seen(const MeshPoint& parts) {
        MeshPoint seen = parts;
        if (!work_.Pay(ColorUnits())) return seen;
        double c[ColorSpace::kMaxComponents];
        for (int i = 0; i < format_.components; i++) c[i] = static_cast<double>(parts.c[i]) / partScale_;
        Levels(colors_.Space().Rgb(c), seen.c);
        return seen;
    }
    // The middle of a side; false where the colour there is about the mean of those at its ends. It depends on
    // the side alone, so that both triangles at it are cut there or neither is.
    bool Cut(const Corner& a, const Corner& b, Corner& middle) {
        MeshPoint& parts = middle.parts;
        parts.x = (a.parts.x + b.parts.x) / 2;
        parts.y = (a.parts.y + b.parts.y) / 2;
        for (int i = 0; i < 4; i++) parts.c[i] = (a.parts.c[i] + b.parts.c[i]) / 2;
        middle.seen = Seen(parts);
        for (int i = 0; i < 3; i++) {
            if (std::abs(middle.seen.c[i] - (a.seen.c[i] + b.seen.c[i]) / 2) > static_cast<float>(kMostOff)) return true;
        }
        return false;
    }
    // Cut where a side's colours bend, then drawn with straight ones.
    void Bent(const Corner& a, const Corner& b, const Corner& c, int halvings) {
        if (work_.Stopped()) return;
        const Corner* const corners[3] = {&a, &b, &c};
        Corner middles[3];
        const Corner* around[6];  // the corners and the cuts between them, the first cut first
        int count = 0, first = -1;
        for (int i = 0; i < 3 && halvings < kMaxHalvings; i++) {
            around[count++] = corners[i];
            if (!Cut(*corners[i], *corners[(i + 1) % 3], middles[i])) continue;
            if (first < 0) first = count;
            around[count++] = &middles[i];
        }
        if (first < 0) return painter_.Triangle(a.seen, b.seen, c.seen);
        std::rotate(around, around + first, around + count);
        for (int i = 2; i < count; i++) Bent(*around[0], *around[i - 1], *around[i], halvings + 1);
    }
    uint64_t ColorUnits() const {
        return steps_ ? 10 : colors_.Space().Cost() + 8 * static_cast<uint64_t>(format_.components);
    }
    // False once the work or the data are at an end; of a vertex cut short nothing is drawn.
    bool ReadVertex(MeshPoint& out) {
        if (!work_.Pay(kVertexUnits + ColorUnits())) return false;
        ReadPlace(out.x, out.y);
        ReadColor(out.c);
        bits_.Align();
        return !bits_.PastEnd();
    }

    void Triangles() {
        MeshPoint a, b, c;
        while (More()) {
            const uint32_t flag = bits_.Bits(format_.flagBits) & 3;
            if (flag == 0) {
                if (!ReadVertex(a)) return;
                bits_.Bits(format_.flagBits);
                if (!ReadVertex(b)) return;
                bits_.Bits(format_.flagBits);
            } else {
                if (flag == 1) a = b;  // beside the side b c, else beside a c
                b = c;
            }
            if (!ReadVertex(c)) return;
            Triangle(a, b, c);
        }
    }

    void Lattice() {
        const size_t n = static_cast<size_t>(format_.perRow);
        std::vector<MeshPoint> above, row;
        while (More()) {
            row.clear();
            while (row.size() < n && More()) {
                row.emplace_back();
                if (!ReadVertex(row.back())) return;
            }
            if (row.size() < n) return;
            for (size_t i = 1; i < above.size(); i++) {
                Triangle(above[i - 1], above[i], row[i - 1]);
                Triangle(above[i], row[i - 1], row[i]);
            }
            std::swap(above, row);
        }
    }

    // A patch: its control points by the way round it, 0 to 11, and within, as type 7 writes them; the
    // colours of the corners 0, 3, 6 and 9.
    struct Place {
        double x, y;
    };
    struct Patch {
        Place at[16];
        float colors[4][4];
    };

    void Patches() {
        const int points = format_.type == 6 ? 12 : 16;
        Patch patch{};
        while (More()) {
            const uint32_t flag = bits_.Bits(format_.flagBits) & 3;
            if (!work_.Pay(kPatchUnits + 4 * ColorUnits())) return;
            int point = 0, color = 0;
            if (flag != 0) {  // its first side is one of the last patch's
                const Patch last = patch;
                for (; point < 4; point++) patch.at[point] = last.at[(3 * flag + static_cast<uint32_t>(point)) % 12];
                for (; color < 2; color++) {
                    std::copy_n(last.colors[(flag + static_cast<uint32_t>(color)) % 4], 4, patch.colors[color]);
                }
            }
            for (; point < points; point++) ReadPlace(patch.at[point].x, patch.at[point].y);
            for (; color < 4; color++) ReadColor(patch.colors[color]);
            bits_.Align();
            if (bits_.PastEnd()) return;
            DrawPatch(patch);
        }
    }

    // How many pieces a side needs to stay within a quarter of a pixel of its curve: a power of two, so that
    // both patches at it make the same.
    static int Pieces(const Place& a, const Place& b, const Place& c, const Place& d) {
        const auto bend = [](const Place& p, const Place& q, const Place& r) {
            const double x = p.x - 2 * q.x + r.x, y = p.y - 2 * q.y + r.y;
            return x * x + y * y;
        };
        const double most = 9 * std::max(bend(a, b, c), bend(b, c, d));  // the 4th power of the count
        int n = 1;
        while (n < kMaxSquares && static_cast<double>(n * n) * (n * n) < most) n *= 2;
        return n;
    }

    // The control points of a tensor-product patch, i along u and j along v (ISO 32000-1 section 8.7.4.5.8).
    using Net = Place[4][4];

    void NetOf(const Patch& patch, Net& p) const {
        const Place* const q = patch.at;
        const Net net = {{q[0], q[1], q[2], q[3]},
                         {q[11], q[12], q[13], q[4]},
                         {q[10], q[15], q[14], q[5]},
                         {q[9], q[8], q[7], q[6]}};
        std::copy(&net[0][0], &net[0][0] + 16, &p[0][0]);
        if (format_.type == 7) return;
        // The inner points that make it a Coons patch.
        for (const int i : {1, 2}) {
            for (const int j : {1, 2}) {
                const int i0 = i < 2 ? 0 : 3, j0 = j < 2 ? 0 : 3, i1 = 3 - i0, j1 = 3 - j0;
                const auto mix = [&](double Place::*v) {
                    return (-4 * p[i0][j0].*v + 6 * (p[i0][j].*v + p[i][j0].*v) - 2 * (p[i0][j1].*v + p[i1][j0].*v) +
                            3 * (p[i1][j].*v + p[i][j1].*v) - p[i1][j1].*v) / 9;
                };
                p[i][j] = {mix(&Place::x), mix(&Place::y)};
            }
        }
    }

    // Whether the points, which hold their surface, are finite and touch the area; `pixels`: of their box.
    bool Touches(const Net& p, double& pixels) const {
        double x0 = kInfinity, y0 = kInfinity, x1 = -kInfinity, y1 = -kInfinity, sum = 0;
        for (const auto& row : p) {
            for (const Place& at : row) {
                x0 = std::min(x0, at.x);
                x1 = std::max(x1, at.x);
                y0 = std::min(y0, at.y);
                y1 = std::max(y1, at.y);
                sum += at.x + at.y;
            }
        }
        pixels = (x1 - x0) * (y1 - y0);
        return Finite(sum) && x1 >= area_.x0 && x0 <= area_.x1 && y1 >= area_.y0 && y0 <= area_.y1;
    }

    // A cubic's four weights at each of n + 1 places.
    static void Weights(int n, double (&out)[kMaxSquares + 1][4]) {
        for (int i = 0; i <= n; i++) {
            const double t = static_cast<double>(i) / n, s = 1 - t;
            const double at[4] = {s * s * s, 3 * s * s * t, 3 * s * t * t, t * t * t};
            std::copy(at, at + 4, out[i]);
        }
    }
    static Place Mix(const double (&w)[4], const Place& a, const Place& b, const Place& c, const Place& d) {
        return {w[0] * a.x + w[1] * b.x + w[2] * c.x + w[3] * d.x, w[0] * a.y + w[1] * b.y + w[2] * c.y + w[3] * d.y};
    }

    // Puts the points between the ends of `pieces` pieces of a side, n + 1 points `stride` apart, on the
    // straight lines that the patch beside it may have there: no gap opens.
    static void Straighten(MeshPoint* side, size_t stride, int n, int pieces) {
        const int each = n / pieces;
        for (int i = 0; i < n; i++) {
            const int in = i % each;
            if (in == 0) continue;
            const MeshPoint& from = side[static_cast<size_t>(i - in) * stride];
            const MeshPoint& to = side[static_cast<size_t>(i - in + each) * stride];
            MeshPoint& at = side[static_cast<size_t>(i) * stride];
            at.x = from.x + (to.x - from.x) * in / each;
            at.y = from.y + (to.y - from.y) * in / each;
        }
    }

    void DrawPatch(const Patch& patch) {
        Net p;
        NetOf(patch, p);
        double pixels = 0;
        if (!Touches(p, pixels)) return;
        int alongU[4], alongV[4];
        for (int i = 0; i < 4; i++) {
            alongU[i] = Pieces(p[0][i], p[1][i], p[2][i], p[3][i]);
            alongV[i] = Pieces(p[i][0], p[i][1], p[i][2], p[i][3]);
        }
        int nu = *std::max_element(alongU, alongU + 4), nv = *std::max_element(alongV, alongV + 4);
        // Two triangles are off from the colours of their square by a quarter of its twist: under a level, or a
        // step, with squares enough, but none smaller than a pixel.
        const auto& c = patch.colors;
        float twist = 0;
        for (int i = 0; i < 4; i++) twist = std::max(twist, std::abs(c[0][i] - c[1][i] + c[2][i] - c[3][i]));
        while (static_cast<float>(4 * nu * nv) < twist && nu * nv < pixels && std::min(nu, nv) < kMaxSquares) {
            (nu < nv ? nu : nv) *= 2;
        }

        Weights(nu, weightsU_);
        Weights(nv, weightsV_);
        const size_t stride = static_cast<size_t>(nu) + 1;
        grid_.resize(stride * (static_cast<size_t>(nv) + 1));
        MeshPoint* at = grid_.data();
        for (int j = 0; j <= nv; j++) {
            Place curve[4];
            for (int i = 0; i < 4; i++) curve[i] = Mix(weightsV_[j], p[i][0], p[i][1], p[i][2], p[i][3]);
            const float v = static_cast<float>(j) / static_cast<float>(nv);
            for (int i = 0; i <= nu; i++, at++) {
                const Place place = Mix(weightsU_[i], curve[0], curve[1], curve[2], curve[3]);
                at->x = place.x;
                at->y = place.y;
                const float u = static_cast<float>(i) / static_cast<float>(nu);
                for (int k = 0; k < 4; k++) {
                    const float from = c[0][k] + v * (c[1][k] - c[0][k]), to = c[3][k] + v * (c[2][k] - c[3][k]);
                    at->c[k] = from + u * (to - from);
                }
            }
        }
        MeshPoint* const first = grid_.data();
        MeshPoint* const last = first + static_cast<size_t>(nv) * stride;
        Straighten(first, 1, nu, alongU[0]);
        Straighten(last, 1, nu, alongU[3]);
        Straighten(first, stride, nv, alongV[0]);
        Straighten(first + nu, stride, nv, alongV[3]);
        for (const MeshPoint* row = first; row < last && !work_.Stopped(); row += stride) {
            for (int i = 0; i < nu; i++) {
                Triangle(row[i], row[i + 1], row[stride + static_cast<size_t>(i)]);
                Triangle(row[i + 1], row[stride + static_cast<size_t>(i)], row[stride + static_cast<size_t>(i) + 1]);
            }
        }
    }

    BitReader bits_;
    const Format& format_;
    const ShadingColors& colors_;
    const ShadingColors::Steps* steps_;
    const bool inks_;         // colours are mixed as inks, pixel by pixel
    const double partScale_;  // over 0: MeshPoint::c are components times this
    const Matrix toDevice_;
    const RectI area_;
    PageWork& work_;
    gfx::MeshPainter painter_;
    double weightsU_[kMaxSquares + 1][4];
    double weightsV_[kMaxSquares + 1][4];
    std::vector<MeshPoint> grid_;
};

class MeshShading final : public Shading {
public:
    MeshShading(const Format& format, PdfData data, ShadingColors colors)
        : format_(format), data_(std::move(data)), colors_(std::move(colors)) {}

    std::unique_ptr<gfx::Shader> Draw(const Matrix& toDevice, const RectI& area, uint32_t nothing,
                                      PageWork& work) const override {
        // No point lies outside the ranges of /Decode, no patch outside its points.
        double x0 = kInfinity, y0 = kInfinity, x1 = -kInfinity, y1 = -kInfinity;
        for (int i = 0; i < 4; i++) {
            double x = 0, y = 0;
            toDevice.Apply(format_.decode[i & 1], format_.decode[2 + (i >> 1)], x, y);
            x0 = std::min(x0, x);
            x1 = std::max(x1, x);
            y0 = std::min(y0, y);
            y1 = std::max(y1, y);
        }
        const auto within = [](double v, int low, int high) { return static_cast<int>(Within(v, low, high)); };
        const RectI part{within(x0, area.x0, area.x1), within(y0, area.y0, area.y1), within(x1 + 1, area.x0, area.x1),
                         within(y1 + 1, area.y0, area.y1)};
        if (part.Empty()) return nothing != 0 ? std::make_unique<MeshShader>(RectI{}, nothing) : nullptr;
        const uint64_t pixels = static_cast<uint64_t>(part.Width()) * static_cast<uint64_t>(part.Height());
        std::shared_ptr<const ShadingColors::Steps> steps;
        if (colors_.Stepped()) steps = colors_.StepsOver(x1 - x0 + y1 - y0, 0, work);
        if ((colors_.Stepped() && !steps) || !work.Take(work.pixels, pixels, PageWork::Stop::Pixels)) return nullptr;
        auto shader = std::make_unique<MeshShader>(part, nothing);
        MeshReader(data_.bytes, format_, colors_, steps.get(), toDevice, part, shader->Pixels(), work).Draw();
        return shader;
    }

private:
    Format format_;
    PdfData data_;
    ShadingColors colors_;
};

} // namespace

std::unique_ptr<Shading> ReadMesh(const PdfFile& file, const PdfValue& dict, int type, PdfData data, const ColorSpace& space,
                                  std::shared_ptr<const PdfFunction> function) {
    Format format;
    format.type = type;
    format.components = function ? 1 : space.Components();
    const auto bits = [&](std::string_view key, int most, int& out) {
        out = static_cast<int>(std::clamp<int64_t>(file.Get(dict, key).Int(0), 0, most + 1));
        return out >= 1 && out <= most;
    };
    if (!bits("BitsPerCoordinate", 32, format.coordinateBits) || !bits("BitsPerComponent", 16, format.componentBits) ||
        !(type == 5 ? bits("VerticesPerRow", 1 << 16, format.perRow) && format.perRow > 1
                    : bits("BitsPerFlag", 8, format.flagBits)) ||
        !file.Numbers(file.Get(dict, "Decode"), format.decode, static_cast<size_t>(4 + 2 * format.components))) {
        return nullptr;
    }
    // What steps are taken of is the numbers of the vertices, as /Decode has them.
    ShadingColors colors(space, std::move(function), format.decode[4], format.decode[5], true, true);
    return std::make_unique<MeshShading>(format, std::move(data), std::move(colors));
}

} // namespace rgui::pdf
