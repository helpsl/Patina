#pragma once

// Images on their way from a texel's floats to the bytes a bake returns.

#include "surface.hpp"

#include <patina/bake.hpp>

#include <array>
#include <vector>

namespace patina::detail {

using FloatImage = std::vector<std::array<float, 4>>;

// Fills the texels no face covers from their neighbours, coarser and coarser (push-pull), so that mip levels and filtering
// never pull in black. `halves`: reads the image as 16-bit floats, as the graphics card keeps it.
void FillUncovered(FloatImage& image, const std::vector<uint8_t>& covered, uint32_t width, uint32_t height, bool halves = true);

Image ToBytes(const FloatImage& image, uint32_t width, uint32_t height);
// Its colour encoded as sRGB, its alpha as it is.
Image ToSrgbBytes(const FloatImage& image, uint32_t width, uint32_t height);

// The placement mask's placement at half the texels, chart by chart: a half texel is its 2 x 2 texels' chart (most of them),
// the mean over those inside it; one with none takes its same-chart neighbours' (so filtering inside a chart reads only that
// chart), the rest filled. Empty if it is 0 everywhere.
Image HalfMask(uint32_t W, uint32_t H, const std::vector<int32_t>& chart, const std::vector<float>& dist, const std::vector<float>& placement);

} // namespace patina::detail
