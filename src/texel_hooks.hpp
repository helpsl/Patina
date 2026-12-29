#pragma once

// What the generators' shared texts (gpu/shaders/scratches.glsl, flecks.glsl, flow.glsl) ask of the texels, from the
// surface's maps: each is compiled into a struct made of this. common.glsl has the same for the shaders.

#include "expr.hpp"
#include "surface.hpp"
#include "texelgrid.hpp"

#include <atomic>
#include <bit>

namespace patina::detail::shared {

struct TexelHooks {
    const SurfaceMaps& surface;
    const Atlas& atlas;
    const Expr& density;
    ExprContext context;

    uint AtlasWidth() const { return surface.width; }
    uint AtlasHeight() const { return surface.height; }
    float TexelSize() const { return surface.texel; }
    int ChartOf(uint i) const { return surface.chart[i]; }
    bool InsideFace(uint i) const { return surface.chart[i] >= 0 && surface.dist[i] < kInside; }
    float ChartScale(int chart) const { return atlas.charts[chart].scale; }
    float ChartAngle(int chart) const { return atlas.charts[chart].angle; }
    vec3 PositionOf(uint i) const { return FromFloat(surface.position[i]); }
    vec3 NormalOf(uint i) const { return FromFloat(surface.normal[i]); }
    float Density(uint i) {
        context.index = i;
        context.position = PositionOf(i);
        context.normal = NormalOf(i);
        return density.eval(context).v[0];
    }
};

// The most over each texel, from any thread. (Numbers of 0 and over: their bits are in the same order.)
struct Most {
    std::vector<std::atomic<uint>> bits;
    explicit Most(size_t n) : bits(n) { }
    void cover(uint i, float v) {
        const uint b = std::bit_cast<uint>(v);
        for (uint was = bits[i].load(std::memory_order_relaxed); was < b && !bits[i].compare_exchange_weak(was, b, std::memory_order_relaxed);) { }
    }
    void into(std::vector<float>& out) const {
        for (size_t i = 0; i < bits.size(); ++i)
            out[i] = std::max(out[i], std::bit_cast<float>(bits[i].load(std::memory_order_relaxed)));
    }
};

} // namespace patina::detail::shared
