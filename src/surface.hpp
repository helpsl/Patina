#pragma once

// A part's texels traced back onto the solid, and what the solid is like
// there: the maps every material is built from. All in scene space, metres.

#include <patina/atlas.hpp>
#include <patina/bake.hpp>
#include <patina/pointcloud.hpp>

#include "detail.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace patina::detail {

struct SurfaceMaps {
    uint32_t width = 0, height = 0;
    double texel = 0; // metres per texel, at the finest charts
    // Per texel: where it is on the solid and its normal (scene space), the
    // chart it belongs to (-1: none) and how far outside that chart's
    // triangles it lies, in texels (0 inside; the gutter beyond).
    std::vector<std::array<float, 3>> position, normal;
    // and the distance over its face (the mesh's own UVs, before the atlas),
    // in metres: sweeps run v along the whole path.
    std::vector<std::array<float, 2>> uv;
    std::vector<double> chartTexel; // metres per texel, chart by chart (coarser away from the focus)
    std::vector<float> dist;
    std::vector<int32_t> chart;
    // Named scalar maps: convex, crease, broadConvex (curvature), occlusion
    // (enclosure by everything round it), contact (hands), and those the
    // generators add.
    struct Map {
        std::string name;
        std::vector<float> values;
    };
    std::vector<Map> maps; // add() may move them: hold no reference over the next add()

    std::vector<float>& add(const std::string& name) {
        maps.push_back({name, std::vector<float>(size_t(width) * height, 0.0f)});
        return maps.back().values;
    }
    int find(const std::string& name) const {
        for (size_t i = 0; i < maps.size(); ++i)
            if (maps[i].name == name)
                return static_cast<int>(i);
        return -1;
    }
};

// The maps MeasureSurface makes, in order.
constexpr const char* kSurfaceMaps[] = {"convex", "crease", "broadConvex", "occlusion", "contact"};

// The mesh's UVs must be the atlas's. `seed` is the part's (already mixed).
SurfaceMaps MeasureSurface(const Mesh& mesh, const Atlas& atlas, const Pose& pose, const PointCloud& scene,
                           const std::vector<Contact>& contacts, const std::vector<PointCloud::Box>* clip,
                           uint64_t seed, const char* name = nullptr);

} // namespace patina::detail
