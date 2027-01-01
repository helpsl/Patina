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
    float texel = 0; // metres per texel, at the finest charts
    BakeOptions::Tile tile;
    std::vector<uint32_t> images;   // the host's (images.hpp)
    // Per texel: where it is on the solid and its normal (scene space), the
    // chart it belongs to (-1: none) and how far outside that chart's
    // triangles it lies, in texels (0 inside; the gutter beyond).
    std::vector<std::array<float, 3>> position, normal;
    // and the distance over its face (the mesh's own UVs, before the atlas),
    // in metres.
    std::vector<std::array<float, 2>> uv;
    float wide[3] = {1, 1, 1}; // the Reach::share of convex and crease, of broadConvex and of occlusion (bands.glsl)
    std::vector<float> chartTexel; // metres per texel, chart by chart (coarser away from the focus)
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
};

// The maps the functions below measure, in order.
constexpr const char* kSurfaceMaps[] = {"convex", "crease", "broadConvex", "occlusion", "contact"};

// Where each texel is on the solid, and those maps, 0 yet. The mesh's UVs must be the atlas's.
// Its sizes alone; then its texels, and the maps every surface has.
SurfaceMaps SurfaceOf(const Atlas& atlas, const Pose& pose);
void TraceTexels(SurfaceMaps& surface, const Mesh& mesh, const Atlas& atlas, const Pose& pose);

// The part's own surface as points, finely: how convex (edges) or concave (creases) it is within a few millimetres of each
// texel. The same again at a broader scale finds the rounded edges, the bar's and the boxes' corners, that read as flat at
// the fine one. (Not built: what measures by them does that.)
Reach EdgeReach(float texel);
Reach BroadReach(float texel);
struct OwnPoints {
    Reach edge, wide;
    PointCloud fine{edge.radius}, broad{wide.radius};
};
// `seed` is the part's (already mixed).
OwnPoints PointsOf(const Mesh& mesh, const Pose& pose, float texel, const std::vector<PointCloud::Box>* clip, uint64_t seed);

// convex and crease, and broadConvex, from those points; occlusion, from the scene's.
void MeasureEdges(SurfaceMaps& surface, OwnPoints& points);
void MeasureBroadEdges(SurfaceMaps& surface, OwnPoints& points);
void MeasureEnclosure(SurfaceMaps& surface, const PointCloud& scene);
// contact.
void MeasureContacts(SurfaceMaps& surface, const std::vector<Contact>& contacts);

} // namespace patina::detail
