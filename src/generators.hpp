#pragma once

// Patterns drawn over a part's texels before the layers, each into a map of
// its own the material's expressions then read.

#include "expr.hpp"
#include "surface.hpp"

#include <patina/occluders.hpp>

namespace patina::detail {

// Which way most scratches go, and how many there are to draw, for a part of so many texels of so many metres.
struct ScratchSet {
    uint64_t stream;
    float sweep;
    uint32_t candidates;
};
ScratchSet ScratchesOf(uint64_t seed, float amount, size_t texels, float texel);

// How a stage's branches grow (branches.glsl's BranchKind), and how many trees there are to draw, each of so many strokes.
struct BranchSet {
    uint64_t stream;
    uint32_t trees;
    int strokes;
};
struct BranchOptions {
    float amount = 1;                      // stems a square centimetre where the source is 1
    Vec3 way;                              // none: away from the source
    float least = 0.01f, most = 0.03f;     // metres
    float angle = 60;                      // degrees
    float width = 0, wander = 0.5f, spread = 0.1f, side = 0.5f;
    int splits = 6, twigs = 3;
};
BranchSet BranchesOf(uint64_t seed, const BranchOptions& o, size_t texels, float texel);
// Stems that start where `source` (0..1, per texel) says and branch, each on its own face: how early each texel is reached,
// 1 at a start to 0 at an end, 0 where none goes.
void DrawBranches(const SurfaceMaps& surface, const Atlas& atlas, const Expr& source, ExprContext context, const BranchOptions& o,
                  std::vector<float>& out);

// The rays an exposure looks along: evenly over a cone round `direction` (scene space), or, aroundNormal, over a
// hemisphere round z, to be turned to each texel's normal.
std::vector<Vec3> RaysOf(const Vec3& direction, bool aroundNormal, float cone, int rays);

// Fine scratches, drawn over each face's patch: straight-ish strokes a few
// centimetres long, mostly one way (a hand's sweep). `amount` scales how many
// there are; `density` (0..1, over the maps, at the stroke's start) how many
// of those are kept. `context` carries the parameters and the seed.
void DrawScratches(const SurfaceMaps& surface, const Atlas& atlas, float amount, const Expr& density,
                   ExprContext context, std::vector<float>& out);

// How open each texel is toward a direction (scene space, normalised): the
// share of `rays` spread evenly over a cone of half angle `cone` (degrees)
// round it that leave the surface and meet nothing in `occluders` within
// `reach` metres (1 open, 0 shut in). aroundNormal: over the hemisphere round
// the texel's normal instead, cosine weighted (ambient occlusion, open = 1).
// The rays are the same at every texel, so the map is smooth, not noisy.
void DrawExposure(const SurfaceMaps& surface, const Occluders* occluders, const Vec3& direction, bool aroundNormal,
                  float cone, float reach, int rays, std::vector<float>& out);

// How much each texel faces a direction: the cosine between them, -1 to 1.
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
