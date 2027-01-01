#pragma once

// Water running down a part: drops start over its surface, as many as the
// material's `source` says, and walk downhill (gravity across the surface)
// until they run dry, pool on a level face or drip off an underside. Where
// they pass the surface is wet (streaks); where they slow, stop or drip off,
// what they carry is left behind (deposits).

#include "expr.hpp"
#include "surface.hpp"

#include <patina/occluders.hpp>

namespace patina::detail {

struct FlowOptions {
    Vec3 up{0, 1, 0};    // against gravity, normalised
    float seeds = 4;    // drops per square centimetre where the source is 1
    float length = 0.1f; // metres a drop runs before it is dry
    float width = 0;    // metres across a drop's trail (0: a texel)
    float meander = 0.3f; // how much a drop wanders off straight downhill
    float spread = 0.004f; // metres a pool spreads round where a drop stops
};

// How far a drop's trail and its last pool reach (metres), on texels of so many.
struct FlowReach {
    float trail, pool;
    float near;   // the trail's, or what a search for the nearest texel needs: every step looks so far, only the last as far as the pool
};
FlowReach ReachOf(const FlowOptions& o, float texel);

// Draws the water that passed each texel into `wet` and what it left there
// into `deposit`, each 0..1 (1 - exp(-amount)). `source` is per texel, over
// the maps before it (how much water starts there). The occluders let a drop
// that drips off land lower down on the part.
void DrawFlow(const SurfaceMaps& surface, const Atlas& atlas, const Occluders* occluders, const Expr& source,
              ExprContext context, const FlowOptions& o, std::vector<float>& wet, std::vector<float>& deposit);

} // namespace patina::detail
