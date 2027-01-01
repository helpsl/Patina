#include "flow.hpp"
#include "texel_hooks.hpp"

#include <optional>

namespace patina::detail {

namespace shared {
namespace {

struct FlowDraws : TexelHooks {
    const Occluders* occluders;
    const TexelGrid &near, &far;
    std::vector<std::atomic<uint64_t>>* water;   // (kWet's and kDeposit's)

    void AddWater(int what, uint i, float amount) { water[what][i].fetch_add(WaterUnits(amount), std::memory_order_relaxed); }
    int NearestTexel(vec3 p, float radius, vec3 n, float minCos) const { return near.nearest(p, radius, n, minCos); }
    void Spread(int what, vec3 p, vec3 n, float share, float radius) {
        (radius > near.radius() ? far : near).visit(p, [&](uint i) {
            const float d = Length(PositionOf(i) - p);
            if (d < radius && Dot(NormalOf(i), n) > 0.5f)
                AddWater(what, i, share * (1 - Div(d, radius)));
        });
    }
    float Falls(vec3 from, vec3 down, float least, float most) const { return occluders ? occluders->nearest(from, down, least, most) : -1; }
#include "gpu/shaders/flow_starts.glsl"
#include "gpu/shaders/flow.glsl"
};

} // namespace
} // namespace shared

FlowReach ReachOf(const FlowOptions& o, float texel) {
    const float trail = std::max(o.width / 2, texel * 0.75f), pool = std::max(o.spread, trail);
    return {trail, pool, std::max(texel * 1.5f, trail)};
}

void DrawFlow(const SurfaceMaps& surface, const Atlas& atlas, const Occluders* occluders, const Expr& source,
              ExprContext context, const FlowOptions& o, std::vector<float>& wet, std::vector<float>& deposit) {
    const uint32_t W = surface.width, H = surface.height;
    const size_t N = size_t(W) * H;
    const FlowReach reach = ReachOf(o, surface.texel);
    const TexelGrid near(surface, reach.near);
    std::optional<TexelGrid> far;
    if (reach.pool > reach.near)
        far.emplace(surface, reach.pool);
    const shared::FlowKind kind{o.up, o.seeds, o.length, reach.trail, reach.pool, o.meander};
    context.maps = &surface;
    std::vector<std::atomic<uint64_t>> water[2] = {std::vector<std::atomic<uint64_t>>(N), std::vector<std::atomic<uint64_t>>(N)};
    ParallelRows(H, [&](uint32_t y) {
        shared::FlowDraws draw{{{surface}, atlas, source, context}, occluders, near, far ? *far : near, water};
        const int most = draw.MostSteps(kind);
        for (uint32_t x = 0; x < W; ++x) {
            const uint32_t idx = y * W + x;
            const int drops = draw.InsideFace(idx) ? draw.DropsOn(idx, draw.Density(idx), context.seed, kind) : 0;
            for (int d = 0; d < drops; ++d) {
                shared::Drop drop = draw.Started(idx, d, context.seed);
                for (int k = 0; k < most && drop.water > shared::kDry; ++k)
                    drop = draw.Stepped(drop, kind);
            }
        }
    });
    for (size_t i = 0; i < N; ++i) {
        wet[i] = shared::Dried(water[0][i].load());
        deposit[i] = shared::Dried(water[1][i].load());
    }
    FillGutter(surface, wet, &deposit);
}

} // namespace patina::detail
