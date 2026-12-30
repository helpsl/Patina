#pragma once

// A texel's bands on the CPU (gpu/shaders/bands.glsl).

#include "expr.hpp"
#include "shared_shaders.hpp"
#include "surface.hpp"

namespace patina::detail {

namespace shared {
struct Bands {
    const ExprContext& c;
    int cBand = c.band;
    float MapAt(int i) const { return c.mapValues ? (*c.mapValues[i])[c.index] : c.maps->maps[i].values[c.index]; }
    float WideShare(int band) const { return c.maps->wide[band]; }
#include "gpu/shaders/bands.glsl"
};
} // namespace shared

// does(share) for each band of the texel, `c` in it.
void EachBand(ExprContext& c, const auto& does) {
    float done = 0;
    const int bands = shared::Bands{c}.BandCount();
    for (int band = 0; band < bands; ++band) {
        c.band = 0;
        const float end = shared::Bands{c}.BandEnd(band);
        if (end <= done)
            continue;
        c.band = band;
        does(end - done);
        done = end;
    }
    c.band = 0;
}
// An expression at the texel, over them.
inline float OverBands(const Expr& e, ExprContext& c) {
    float sum = 0;
    EachBand(c, [&](float share) { sum += share * e.eval(c).v[0]; });
    return sum;
}

} // namespace patina::detail
