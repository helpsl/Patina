#pragma once

// Patterns drawn over a part's texels before the layers, each into a map of
// its own the material's expressions then read.

#include "expr.hpp"
#include "shared_shaders.hpp"
#include "surface.hpp"

#include <patina/occluders.hpp>

#include <algorithm>

namespace patina::detail {

// How far off the surface a ray starts, metres, so that it doesn't meet the texel's own triangle.
inline float RayLift(float texel) { return std::max(0.0003f, texel * 0.5f); }
// A blur no narrower than the texels can show.
inline float BlurRadius(float radius, float texel) { return std::max(radius, texel * 0.75f); }
// The squares of texels a blur takes as a point each (gpu/shaders/blur_points.glsl): so many across that the radius is still
// 6 of them or more; 1 where it is under 12 texels.
struct BlurSquares {
    int side = 1;
    int shift = 0;     // how many texels before the atlas they start
    float reach = 0;   // metres between two texels of one, along an axis, at most
};
BlurSquares SquaresOf(float radius, float texel, const BakeOptions::Tile& tile);
// The points: the texel each is the first of, where it is and its normal (as long as it has texels); and for every texel the
// side of the square it is the first of (0: of none).
struct BlurPoints {
    std::vector<uint8_t> side;
    std::vector<uint32_t> first;
    std::vector<std::array<float, 3>> position, normal;
    std::vector<float> value;   // (of `source`, if it is given)
};
BlurPoints PointsOf(const SurfaceMaps& surface, const BlurSquares& squares, const std::vector<float>* source);

// Which way most scratches go, and how many there are to draw, for a part of so many texels of so many metres (or a tile).
struct ScratchSet {
    uint64_t stream;
    float sweep;
    uint32_t candidates;
};
ScratchSet ScratchesOf(uint64_t seed, float amount, size_t texels, float texel, const BakeOptions::Tile& tile);

// How a stage's branches grow (branch_kind.glsl), and how many trees there are to draw, each of so many strokes.
struct BranchSet {
    uint64_t stream;
    uint32_t trees;
    int strokes;
};
struct BranchOptions {
    float amount = 1;                      // stems a square centimetre where the source is 1
    shared::BranchKind kind;
    const Expr *imperfections = nullptr, *growth = nullptr;   // per texel (none: sound; as fast everywhere)
};
BranchSet BranchSetOf(uint64_t seed, const BranchOptions& o, size_t texels, float texel);
// For who draws them by the point (WebGL2): the strokes there may be, those of about a length together, their tree's number,
// their own in it and where in the list what they leave is.
struct BranchRun {
    int level;                // 0 the stems, 1 the branches, 2 the twigs
    uint32_t first, count;
    int steps;                // none has more
};
std::vector<BranchRun> BranchList(const SurfaceMaps& surface, const Atlas& atlas, const BranchOptions& o, const BranchSet& set, std::vector<std::array<uint32_t, 3>>& list);
// Stems that start where `source` (0..1, per texel) says and branch, each on its own face: how early each texel is reached,
// 1 at a start to 0 at an end, 0 where none goes; and how often it is covered, 0 to 2: lines finer than a texel by their share.
void DrawBranches(const SurfaceMaps& surface, const Atlas& atlas, const Expr& source, ExprContext context, const BranchOptions& o,
                  std::vector<float>& out, std::vector<float>& cover);

// The rays an exposure looks along: evenly over a cone round `direction` (scene space), or, aroundNormal, over a
// hemisphere round z, to be turned to each texel's normal.
std::vector<Vec3> RaysOf(const Vec3& direction, bool aroundNormal, float cone, int rays);

// Fine scratches, drawn over each face's patch: straight-ish strokes a few
// centimetres long, mostly one way (a hand's sweep). `amount` scales how many
// there are; `density` (0..1, over the maps, at the stroke's start) how many
// of those are kept. `context` carries the parameters and the seed.
// `width`: a deep one's in the middle, metres, each covering texels by the area.
void DrawScratches(const SurfaceMaps& surface, const Atlas& atlas, float amount, const Expr& density,
                   float width, ExprContext context, std::vector<float>& out);

// How open each texel is toward a direction (scene space, normalised): the
// share of `rays` spread evenly over a cone of half angle `cone` (degrees)
// round it that leave the surface and meet nothing in `occluders` within
// `reach` metres (1 open, 0 shut in). aroundNormal: over the hemisphere round
// the texel's normal instead, cosine weighted (ambient occlusion, open = 1).
// The rays are the same at every texel, so the map is smooth, not noisy.
void DrawExposure(const SurfaceMaps& surface, const Occluders* occluders, const Vec3& direction, bool aroundNormal,
                  float cone, float reach, int rays, std::vector<float>& out);

// How much each texel faces a direction: the cosine between them, -1 to 1; with `side`, how much it is side on to it,
// 1 - |cosine|.
void DrawFacing(const SurfaceMaps& surface, const Vec3& direction, bool side, std::vector<float>& out);

// Flecks: dots `amount` per square centimetre where `density` (per texel)
// is 1, from sizeMin to sizeMax metres across (mostly small). With smear > 0
// each is drawn out `smear` times longer along `direction` (scene space,
// across the surface), and some throw satellite droplets ahead of them.
// Coverage 0..1, the edges a texel soft.
void DrawFlecks(const SurfaceMaps& surface, const Atlas& atlas, float amount, const Expr& density,
                ExprContext context, float sizeMin, float sizeMax, float smear, const Vec3& direction,
                std::vector<float>& out);

// `source` (per texel) averaged over the surface within `radius` metres,
// more at the middle: across the charts' seams and round edges, not into
// faces turned away.
void DrawBlur(const SurfaceMaps& surface, const Expr& source, ExprContext context, float radius,
              std::vector<float>& out);

} // namespace patina::detail
