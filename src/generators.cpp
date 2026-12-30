#include "generators.hpp"
#include "texel_hooks.hpp"

namespace patina::detail {

namespace shared {
namespace {

struct Scratches : TexelHooks {
#include "gpu/shaders/strokes.glsl"
#include "gpu/shaders/scratches.glsl"
};

struct Branches : TexelHooks {
#include "gpu/shaders/strokes.glsl"
#include "gpu/shaders/branches.glsl"
};

struct FleckDraws : TexelHooks {
    Most& most;
    void Cover(uint i, float v) { most.cover(i, v); }
#include "gpu/shaders/flecks.glsl"
};

struct Open {
    const std::vector<Vec3>& ways;
    const Occluders* occluders;
    vec3 WayAt(uint k) const { return ways[k]; }
    bool Stopped(vec3 origin, vec3 way, float least, float most) const { return occluders && occluders->hit(origin, way, least, most); }
#include "gpu/shaders/exposure.glsl"
};

struct Blur : SurfaceHooks {
    const TexelGrid& grid;
    const std::vector<float>& values;
    std::pair<uint, uint> run{};
    uint Bucket(ivec3 cell, uint) { return run = grid.run(cell), 0; }
    uint BucketFrom(uint) const { return run.first; }
    uint BucketTo(uint) const { return run.second; }
    vec4 TexelAt(uint k) const { return {PositionOf(grid.texel(k)), values[grid.texel(k)]}; }
    float ValueBy(float value) const { return value; }
    vec3 PointNormalAt(uint k) const { return NormalOf(grid.texel(k)); }
#include "gpu/shaders/blur.glsl"
};

} // namespace
} // namespace shared

ScratchSet ScratchesOf(uint64_t seed, float amount, size_t texels, float texel) {
    const uint64_t stream = Mix64(seed ^ 0x5c7a);
    const float perTexel = amount * 0.0016f * (texel * 1000) * (texel * 1000);   // strokes per texel, flat
    return {stream, Rng{stream}.next() * 3.14159f, static_cast<uint32_t>(std::clamp(float(texels) * perTexel * 8, 0.0f, 4e9f))};
}

void DrawScratches(const SurfaceMaps& surface, const Atlas& atlas, float amount, const Expr& density,
                   ExprContext context, std::vector<float>& out) {
    const size_t N = size_t(surface.width) * surface.height;
    // an empty surface (the atlas found no layout: W = H = 0, texel infinite) has nothing to
    // scratch; its stroke count would be inf * 0
    if (N == 0 || surface.chart.size() < N || atlas.charts.empty() || !std::isfinite(surface.texel))
        return;
    context.maps = &surface;
    const ScratchSet set = ScratchesOf(context.seed, amount, N, surface.texel);
    shared::Most most(N);
    ParallelBlocks(set.candidates, 4096, [&](size_t from, size_t to) {
        shared::Scratches draw{{{surface}, atlas, density, context}};
        for (size_t s = from; s < to; ++s) {
            const auto k = draw.StrokeOf(static_cast<uint32_t>(s), set.stream, set.sweep);
            for (int i = 0; k.steps > 0 && i <= k.steps; ++i) {
                const int j = draw.StrokeAt(k, i);
                if (j < 0 || surface.chart[j] != k.face)
                    break;
                most.cover(static_cast<uint32_t>(j), draw.StrokeDepth(k, i));
            }
        }
    });
    most.into(out);
}

BranchSet BranchesOf(uint64_t seed, const BranchOptions& o, size_t texels, float texel) {
    const int strokes = 1 + o.splits + o.splits * o.twigs;
    const float area = float(texels) * (texel * 100) * (texel * 100);
    return {Mix64(seed ^ 0xb4a2c), static_cast<uint32_t>(std::clamp(area * o.amount, 0.0f, 4e9f / float(strokes))), strokes};
}

void DrawBranches(const SurfaceMaps& surface, const Atlas& atlas, const Expr& source, ExprContext context, const BranchOptions& o,
                  std::vector<float>& out) {
    const size_t N = size_t(surface.width) * surface.height;
    if (N == 0 || surface.chart.size() < N || atlas.charts.empty() || !std::isfinite(surface.texel))
        return;
    context.maps = &surface;
    const BranchSet set = BranchesOf(context.seed, o, N, surface.texel);
    shared::Most most(N);
    ParallelBlocks(set.trees, 256, [&](size_t from, size_t to) {
        shared::Branches draw{{{surface}, atlas, source, context}};
        const shared::Branches::BranchKind kind{o.way, o.least, o.most, o.angle * 0.017453293f, o.width, o.wander, o.spread, o.side, o.splits, o.twigs};
        for (size_t s = from; s < to; ++s)
            for (int j = 0; j < set.strokes; ++j) {
                const auto k = draw.BranchOf(static_cast<uint32_t>(s), j, set.stream, kind);
                if (k.line.face < 0)
                    break;   // (no such tree)
                const int drawn = draw.StrokeSteps(k.line), lanes = draw.BranchLanes(k, o.width);
                for (int i = 0; i < drawn; ++i)
                    for (int lane = -lanes; lane <= lanes; ++lane)
                        if (const auto r = draw.BranchAt(k, i, lane, o.width); r.at >= 0)
                            most.cover(static_cast<uint32_t>(r.at), r.early);
            }
    });
    most.into(out);
}

std::vector<Vec3> RaysOf(const Vec3& direction, bool aroundNormal, float cone, int rays) {
    // A spiral of directions, evenly spread: (x, y, z) about the cone's axis z.
    const float cosCone = shared::CosTurns(cone / 360);
    const Vec3 t = shared::Aside(direction), b = Cross(direction, t);
    std::vector<Vec3> out;
    float turns = 0;
    for (int k = 0; k < rays; ++k) {
        const float f = (k + 0.5f) / rays;
        const float z = aroundNormal ? std::sqrt(1 - f) : 1 - f * (1 - cosCone);   // cosine weighted, or even in solid angle
        const float r = std::sqrt(std::max(0.0f, 1 - z * z));
        const Vec3 l{r * shared::CosTurns(turns), r * shared::SinTurns(turns), z};
        out.push_back(aroundNormal ? l : t * l.x + b * l.y + direction * l.z);
        turns += 0.381966011f;   // (the golden angle)
        turns -= std::floor(turns);
    }
    return out;
}

void DrawExposure(const SurfaceMaps& surface, const Occluders* occluders, const Vec3& direction, bool aroundNormal,
                  float cone, float reach, int rays, std::vector<float>& out) {
    const uint32_t W = surface.width, H = surface.height;
    const std::vector<Vec3> ways = RaysOf(direction, aroundNormal, cone, rays);
    // off the surface by half a texel (at least 0.3 mm), past the facets round it
    const float lift = std::max(0.0003f, surface.texel * 0.5f);
    ParallelRows(H, [&](uint32_t y) {
        shared::Open open{ways, occluders};
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            if (surface.chart[idx] < 0)
                continue;
            out[idx] = open.Openness(FromFloat(surface.position[idx]), FromFloat(surface.normal[idx]), static_cast<uint32_t>(rays), aroundNormal, lift, reach);
        }
    });
}

void DrawFacing(const SurfaceMaps& surface, const Vec3& direction, bool side, std::vector<float>& out) {
    ParallelBlocks(out.size(), 65536, [&](size_t from, size_t to) {
        for (size_t idx = from; idx < to; ++idx)
            if (surface.chart[idx] >= 0) {
                out[idx] = shared::Facing(FromFloat(surface.normal[idx]), direction, side);
            }
    });
}

void DrawFlecks(const SurfaceMaps& surface, const Atlas& atlas, float amount, const Expr& density,
                ExprContext context, float sizeMin, float sizeMax, float smear, const Vec3& direction,
                std::vector<float>& out) {
    const uint32_t W = surface.width, H = surface.height;
    context.maps = &surface;
    shared::Most most(size_t(W) * H);
    ParallelRows(H, [&](uint32_t y) {
        shared::FleckDraws draw{{{surface}, atlas, density, context}, most};
        for (uint32_t x = 0; x < W; ++x)
            draw.Flecks(y * W + x, context.seed, {amount, sizeMin, sizeMax, smear, direction});
    });
    most.into(out);
}

void DrawBlur(const SurfaceMaps& surface, const Expr& source, ExprContext context, float radius,
              std::vector<float>& out) {
    const uint32_t W = surface.width, H = surface.height;
    const size_t N = size_t(W) * H;
    context.maps = &surface;
    std::vector<float> in(N, 0.0f);
    ParallelRows(H, [&](uint32_t y) {
        ExprContext c = context;
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            if (surface.chart[idx] < 0 || surface.dist[idx] >= kInside)
                continue;
            c.index = idx;
            c.position = FromFloat(surface.position[idx]);
            c.normal = FromFloat(surface.normal[idx]);
            in[idx] = source.eval(c).v[0];
        }
    });
    const float r = std::max(radius, surface.texel * 0.75f);
    const TexelGrid grid(surface, r);
    ParallelRows(H, [&](uint32_t y) {
        shared::Blur blur{{surface}, grid, in};
        for (uint32_t x = 0; x < W; ++x)
            if (const uint32_t idx = y * W + x; blur.InsideFace(idx))
                out[idx] = blur.Blurred(blur.PositionOf(idx), blur.NormalOf(idx), in[idx], grid.perCell(), r, 0);
    });
    FillGutter(surface, out);
}

} // namespace patina::detail
