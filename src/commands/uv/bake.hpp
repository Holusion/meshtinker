#pragma once

#include "meshtinker/image/image.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace meshtinker::uv {

// A triangle of a chart: its corners in the source, in texels of the group's
// largest image ("fine" texels), and the chart's move, in whole fine texels
// that are a multiple of every image's divisor.
struct BakeTriangle {
    std::array<float, 3> x{};
    std::array<float, 3> y{};
    std::int64_t dx = 0;
    std::int64_t dy = 0;
};

struct Baked {
    image::Image image;
    // Texels a triangle covers.
    std::uint64_t covered = 0;
};

// An image being baked: the texels of one or more sources, each copied to
// its triangles' new place, then the rest filled by push-pull from the copied
// texels (docs/uv.md#atlas-size). Every move being whole texels, nothing is
// resampled. Sources copied into one canvas must not cover the same texels:
// their charts are packed apart.
class Canvas {
public:
    explicit Canvas(image::Size size);

    // Copies the texels of `source` that `triangles` cover, and those within
    // 1.5 texels of them (bilinear filtering reads them). `divisor` is the
    // number of fine texels in one texel of `source`.
    void copy(const image::Image& source, std::uint32_t divisor, const std::vector<BakeTriangle>& triangles);

    // Fills the texels no source covered, and hands the image over.
    Baked finish();

private:
    Baked baked_;
    std::vector<std::uint8_t> mask_;
    // The most channels a source had, which the image is written with.
    int channels_ = 0;
};

// One source into an image of `size`.
Baked bake(const image::Image& source, std::uint32_t divisor, image::Size size, const std::vector<BakeTriangle>& triangles);

} // namespace meshtinker::uv
