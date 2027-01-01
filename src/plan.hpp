#pragma once

// A bake as stages: what draws each map, what each reads, what the wear split makes of it, and where each can run. Worked
// out once, before the first texel, for the CPU's bake (bake.cpp), Vulkan's (gpu/gpu_bake.cpp) and WebGL2's (gl/gl_bake.cpp).

#include <patina/bake.hpp>

#include "material_impl.hpp"

#include <functional>
#include <string>
#include <vector>

namespace patina::detail {

struct PlannedStage {
    enum Kind { Edges, BroadEdges, Enclosure, Contact, Drawn };   // what is measured of the solid round a texel; of the hands; a generator's
    // What its maps are with the placement neutral (the wear split): as they are, 0 everywhere, or drawn again over neutral maps.
    enum Neutral { Same, Zero, Again };
    Kind kind = Drawn;
    const Material::Impl::Generator* generator = nullptr;
    std::string name = {};       // for PATINA_STAGE_TIMES
    int map = 0, maps = 1;       // the first it draws, and how many
    bool placed = false;         // it reads the part's placement itself
    bool left = false;           // not drawn: its maps stay 0 (a placed one in the intrinsic bake)
    Neutral neutral = Same;
    std::vector<int> reads = {}; // maps
};

struct BakePlan {
    std::vector<PlannedStage> stages;     // in order: each reads only maps before its own
    std::vector<std::string> maps;        // in SurfaceMaps order
    std::vector<PlannedStage::Neutral> neutral;   // each map's
    bool banded = false;                  // the texels are judged in bands (bands.glsl), which read all that is measured round them

    // The stages that must run where every map can be had at once (the CPU), given those that can run on the other side:
    // the ones that can't, and all that they read. So a map only ever goes one way.
    std::vector<char> here(const std::function<bool(const PlannedStage&)>& there) const;
    // The stages whose maps are read, by the material (its lets and layers read `maps`) or by a stage that is. The others
    // needn't be drawn: what has their maps as 0 comes out the same.
    std::vector<char> read(const std::vector<int>& maps) const;
};
BakePlan PlanOf(const Material::Impl& m, const BakeOptions& options, bool contacts, float texel);

} // namespace patina::detail
