#pragma once

// A bake's stages in WebGL2 (GLSL ES 3.00), on a context of the host's: the shaders are Vulkan's (src/gpu/shaders), turned
// into its language when the library is configured. The maps stay on the graphics card from one stage to the next, and what
// comes back is the finished 8-bit images, once.

#include "../plan.hpp"
#include "../surface.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace patina::gl {

using GetProc = void* (*)(const char* name);

// The context current on this thread is the one to use from now on, by this thread's bakes (nullptr: none any more).
// Why not, if it can't be.
std::string Use(GetProc get);
// Whether there is one for this thread.
bool Ready();
// Whether a stage can be drawn here. (Not flow or flecks yet: they write to texels anywhere.)
bool Can(const detail::PlannedStage& stage);

struct Input {
    const Material::Impl& m;
    const std::vector<detail::Val>& params;
    const detail::SurfaceMaps& surface;     // its sizes; with its texels and its maps where there are stages drawn `here`, on the CPU
    std::function<const detail::SurfaceMaps&()> traced;   // with its texels, for what the CPU works out of them
    const Mesh& mesh;
    const Atlas& atlas;
    const Pose& pose;
    const detail::BakePlan& plan;
    const std::vector<char>& here;
    const std::vector<std::vector<float>>& neutralValues;   // of those maps that have some of their own
    const detail::OwnPoints& points;
    const PointCloud& scene;
    const std::vector<Contact>& contacts;
    const BakeOptions& options;
    const detail::StockFrame* stock;
    uint64_t seed;
    bool detailed, fine, masked, height, light;
};
struct Baked {
    Image albedo, pbr, masks, normal, filmOrGrowth, variantAlbedo, variantPbr, variantNormal, variantFilmOrGrowth;   // (the variant's: with a split)
    std::vector<float> placement;                                                 // the mask's, texel by texel
    std::vector<int32_t> charts;                                                  // with it: which each texel is of, or -1, and how far outside its face it is (0: inside)
    std::vector<float> dist;
    std::vector<float> height, variantHeight;                                     // likewise, if they are wanted
};
// Nothing if there is no context for this thread, or it can't (said on stderr): the CPU is to do it.
std::optional<Baked> Bake(const Input& in, std::string& why);
// Gives back what is kept for the next bake, on the context's own thread.
void ReleaseMemory();
// For the tests: how many bakes it has done so far, and how many times anything was read back for them.
uint64_t Bakes();
uint64_t Reads();

} // namespace patina::gl
