#pragma once

// Every face's UV patch packed into one texture, the way a texturing tool
// unwraps a part: each face (or tile of a big one) is a chart of its own,
// turned to its smallest box and packed by the texels it covers (nested into
// the others' empty corners and holes), as lightmappers and xatlas pack.

#include "mesh.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace patina {

constexpr int kGutter = 4;  // texels round each chart's triangles the bake fills (nearest chart's)
constexpr int kPadding = 2; // texels each chart keeps clear round its triangles when packed (kPadding * 2 apart)

struct Atlas {
    uint32_t width = 0, height = 0;
    double texelsPerUnit = 0; // the finest charts', texels per mesh unit
    // A patch of the texture: some of one face's triangles.
    struct Chart {
        std::vector<uint32_t> triangles; // the first index of each, into mesh.indices
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0; // the box of its texels, padding included: [x0, x1) x [y0, y1)
        double scale = 1;                  // its density, of texelsPerUnit
        double angle = 0;                  // the face UVs' turn into the atlas (radians, anticlockwise)
    };
    std::vector<Chart> charts;
    // Vertices the layout added (on the boundary between charts), in order
    // after the mesh's own: the vertex each is a copy of, for a caller keeping
    // more per vertex than Patina does.
    std::vector<uint32_t> copiedFrom;
    // Every vertex's UV on its face (mesh units) as it was before the layout,
    // copies included: what the bake interpolates for a texel's face UV.
    std::vector<std::array<float, 2>> faceUV;
};

struct LayOutOptions {
    uint32_t maxSize = 2048; // the density falls if the atlas would be bigger
    // Where the part is seen from (scene space): triangles farther than
    // focusRadius from it get charts of their own at coarser densities,
    // halving as the distance doubles.
    const Vec3* focus = nullptr;
    double focusRadius = 1.5;
    bool logCharts = false; // print each chart (face, band, extent) to stdout
};

// Packs the faces' UV patches and rewrites the mesh's UVs into the atlas
// (0..1). Vertices shared by two charts are duplicated (Atlas::copiedFrom).
Atlas LayOut(Mesh& mesh, const Pose& pose, double texelsPerUnit, const LayOutOptions& options = {});

} // namespace patina
