#include "generators.hpp"
#include "texel_hooks.hpp"

namespace patina::detail {

namespace shared {
namespace {

struct Scratches : TexelHooks {
#include "gpu/shaders/scratches.glsl"
};

struct FleckDraws : TexelHooks {
    Most& most;
    void Cover(uint i, float v) { most.cover(i, v); }
#include "gpu/shaders/flecks.glsl"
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
    // scratch; its stroke count would be inf * 0 (a crash in the host's plugin, 2026-11-27)
    if (N == 0 || surface.chart.size() < N || atlas.charts.empty() || !std::isfinite(surface.texel))
        return;
    context.maps = &surface;
    const ScratchSet set = ScratchesOf(context.seed, amount, N, surface.texel);
    shared::Most most(N);
    ParallelBlocks(set.candidates, 4096, [&](size_t from, size_t to) {
        shared::Scratches draw{{surface, atlas, density, context}};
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
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            if (surface.chart[idx] < 0)
                continue;
            const Vec3 n = FromFloat(surface.normal[idx]), t = shared::Aside(n), b = Cross(n, t);
            const Vec3 origin = FromFloat(surface.position[idx]) + n * lift;
            int open = 0;
            for (const Vec3& l : ways) {
                const Vec3 d = aroundNormal ? t * l.x + b * l.y + n * l.z : l;
                if (Dot(d, n) <= 0)
                    continue; // into the surface
                if (!occluders || !occluders->hit(origin, d, lift * 0.5f, reach))
                    ++open;
            }
            out[idx] = float(open) / float(rays);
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
        shared::FleckDraws draw{{surface, atlas, density, context}, most};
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
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            if (surface.chart[idx] < 0 || surface.dist[idx] >= kInside)
                continue;
            const Vec3 p = FromFloat(surface.position[idx]), n = FromFloat(surface.normal[idx]);
            // (whole numbers of 2^-20: the same in any order)
            int64_t sum = 0, weight = 0;
            grid.visit(p, [&](uint32_t j) {
                const float d = Length(FromFloat(surface.position[j]) - p);
                if (d >= r || Dot(FromFloat(surface.normal[j]), n) <= 0)
                    return;
                const float w = 1 - d / r;
                sum += static_cast<int64_t>(w * in[j] * shared::kShare);
                weight += static_cast<int64_t>(w * shared::kShare);
            });
            out[idx] = weight > 0 ? shared::Ratio(sum, weight) : in[idx];
        }
    });
    FillGutter(surface, {&out});
}

} // namespace patina::detail
