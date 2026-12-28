// SPDX-License-Identifier: Apache-2.0
// Shadings (ISO 32000-1 section 8.7.4.5) as shaders of device pixels:
//
// - function-based (type 1), evaluated at every pixel;
// - axial (2) and radial (3), their function read into up to 1,024 steps, as many as the gradient has
//   half pixels;
// - free-form and lattice-form triangle meshes (4, 5), Coons and tensor-product patch meshes (6, 7), as
//   triangles drawn into pixels of their own.
//
// A /BBox cuts them at pixels; /AntiAlias is passed over.
#pragma once

#include "gfx/geometry.h"
#include "gfx/shader.h"
#include "pdf/colorspace.h"
#include "pdf/filters.h"
#include "pdf/function.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rgui::pdf {

// The colours along a gradient or of a mesh: those of a space, by its components or by a function of one input.
class ShadingColors {
public:
    static constexpr size_t kMinSteps = 128, kMaxSteps = 1024;

    // The colours of equal steps from the start of the domain to its end, each its middle's, between those
    // before it and past it: a place of [0, 1] in the domain is index 1 + floor(place * count).
    struct Steps {
        std::vector<uint32_t> colors;
        uint32_t nothing;  // it was asked for with
        size_t Count() const { return colors.size() - 2; }
        float Last() const { return static_cast<float>(colors.size() - 1); }
        bool Opaque() const { return colors.front() >> 24 == 255 && colors.back() >> 24 == 255; }  // those between are
    };

    // The domain is [from, to]; `before` and `past`: whether the end colours go on there.
    ShadingColors(const ColorSpace& space, std::shared_ptr<const PdfFunction> function, double from, double to, bool before,
                  bool past)
        : space_(space), function_(std::move(function)), from_(from), to_(to), before_(before), past_(past) {}

    const ColorSpace& Space() const { return space_; }
    // Whether one number says a colour, that is, steps hold them: with a function, or in a space of one ink.
    bool Stepped() const { return function_ || (space_.Kind() == ColorSpace::Family::Tint && space_.Components() == 1); }
    // The place of `input` in the domain, [0, 1].
    double PlaceOf(double input) const;
    // Of kMinSteps to kMaxSteps steps, two for each of `pixels`; `nothing`: where the end colours do not go on.
    // nullptr once `work` is stopped. The last ones are kept, for a gradient drawn in many places: one thread
    // at a time.
    std::shared_ptr<const Steps> StepsOver(double pixels, uint32_t nothing, PageWork& work) const;

private:
    const ColorSpace& space_;
    std::shared_ptr<const PdfFunction> function_;
    double from_, to_;
    bool before_, past_;
    mutable std::shared_ptr<const Steps> last_;
};

class Shading {
public:
    // The shading `entry` is, a dictionary or stream or a reference to one, in the colour space `space`,
    // which must outlive it. nullptr, with `reason`, for one that cannot be drawn: "shading:<what>".
    // A mesh of more inks than kMeshInks is drawn, and says so there too.
    static std::unique_ptr<const Shading> Read(const PdfFile& file, const PdfValue& entry, const ColorSpace& space,
                                               StreamCache* streams, PageWork& work, std::string* reason);
    virtual ~Shading() = default;

    // The shader of the pixels of `area`, the shading's space mapped to the device's by `toDevice`; `ground`:
    // over the shading's /Background, as patterns are. nullptr where it paints nothing. The shader may use
    // the shading and `work`, for what its rows cost.
    std::unique_ptr<gfx::Shader> Place(const gfx::Matrix& toDevice, const gfx::RectI& area, bool ground, PageWork& work) const;

protected:
    // The same without the box; `nothing`: the colour where the shading has none.
    virtual std::unique_ptr<gfx::Shader> Draw(const gfx::Matrix& toDevice, const gfx::RectI& area, uint32_t nothing,
                                              PageWork& work) const = 0;

private:
    uint32_t background_ = 0;  // 0: none
    bool boxed_ = false;
    PdfRect box_;
};

// Components a corner of a mesh holds, to be mixed in their space.
inline constexpr int kMeshInks = 4;

// The meshes, types 4 to 7 (shading_mesh.cpp); nullptr for a dictionary that is none.
std::unique_ptr<Shading> ReadMesh(const PdfFile& file, const PdfValue& dict, int type, PdfData data, const ColorSpace& space,
                                  std::shared_ptr<const PdfFunction> function);

} // namespace rgui::pdf
