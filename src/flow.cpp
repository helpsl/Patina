#include "flow.hpp"
#include "texelgrid.hpp"

namespace patina::detail {

namespace {

// Water as fixed point, added from any thread in any order to the same total.
constexpr double kFixed = 1 << 20;
void Add(std::atomic<uint64_t>& to, double water) {
    to.fetch_add(static_cast<uint64_t>(water * kFixed + 0.5), std::memory_order_relaxed);
}

} // namespace

void DrawFlow(const SurfaceMaps& surface, const Atlas& atlas, const Occluders* occluders, const Expr& source,
              ExprContext context, const FlowOptions& o, std::vector<float>& wet, std::vector<float>& deposit) {
    const uint32_t W = surface.width, H = surface.height;
    const size_t N = size_t(W) * H;
    const double h = surface.texel;                          // a drop's step
    const double trail = std::max(o.width / 2, h * 0.75);    // and how far its trail reaches
    const double pool = std::max(o.spread, trail);
    const TexelGrid grid(surface, std::max({h * 1.5, trail, pool})); // nearest within a cell
    const int maxSteps = static_cast<int>(3 * o.length / h) + 1;
    const double keep = 1 - h / o.length;                    // per step: the rest has dried or been left behind
    const Vec3 down = o.up * -1;
    const double lift = std::max(0.0003, h * 0.5);
    context.maps = &surface;

    std::vector<std::atomic<uint64_t>> wetSum(N), depositSum(N);
    // Spreads `water` over the texels within `radius` of p facing as n does
    // (not those across a corner), more at the middle: as much in all as one
    // texel would hold.
    auto splat = [&](std::vector<std::atomic<uint64_t>>& to, const Vec3& p, const Vec3& n, double water, double radius) {
        if (radius <= h * 0.75) {
            const int64_t q = grid.nearest(p, h * 1.5, n, 0.5);
            if (q >= 0)
                Add(to[q], water);
            return;
        }
        // a cone's share per texel: its volume is pi r^2 / 3 texel areas
        const double share = water * 3 * h * h / (3.141592653589793 * radius * radius);
        grid.visit(p, [&](uint32_t i) {
            const double d = Length(FromFloat(surface.position[i]) - p);
            if (d < radius && Dot(FromFloat(surface.normal[i]), n) > 0.5)
                Add(to[i], share * (1 - d / radius));
        });
    };

    ParallelRows(H, [&](uint32_t y) {
        ExprContext c = context;
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            if (surface.chart[idx] < 0 || surface.dist[idx] >= kInside)
                continue;
            c.index = idx;
            c.position = FromFloat(surface.position[idx]);
            c.normal = FromFloat(surface.normal[idx]);
            const double s = source.eval(c).v[0];
            if (!(s > 0))
                continue;
            // drops starting on this texel: its area (metres) times the seeds
            const double side = h / atlas.charts[surface.chart[idx]].scale;
            const uint64_t texelSeed = Mix64(context.seed ^ 0xf10d ^ (uint64_t(idx) * 0x9e3779b97f4a7c15ULL));
            Rng rng{texelSeed};
            const double expected = o.seeds * 1e4 * side * side * s;
            int drops = static_cast<int>(expected);
            if (rng.next() < expected - drops)
                ++drops;
            for (int d = 0; d < drops; ++d) {
                // each drop its own stream (however far the others ran), each draw in its own statement
                Rng dr{Mix64(texelSeed ^ (uint64_t(d + 1) * 0xbf58476d1ce4e5b9ULL))};
                Vec3 n = c.normal, t, b;
                t = Normalised(std::abs(n.x) < 0.9 ? Cross(n, Vec3{1, 0, 0}) : Cross(n, Vec3{0, 1, 0}));
                b = Cross(n, t);
                const double ot = dr.next(), ob = dr.next(), ow = dr.next();
                Vec3 p = c.position + t * ((ot - 0.5) * side) + b * ((ob - 0.5) * side);
                double water = 0.6 + 0.8 * ow, wander = 0;
                for (int k = 0; k < maxSteps && water > 0.02; ++k) {
                    int64_t q = grid.nearest(p, h * 1.5, n);
                    if (q >= 0 && Dot(FromFloat(surface.normal[q]), o.up) < -0.3) {
                        // an underside: it hangs, then drips; a stain at the lip
                        Add(depositSum[q], water * 0.5);
                        q = -1;
                    }
                    if (q < 0) {
                        // off the surface: fall, and run on where it lands on this part
                        if (!occluders)
                            break;
                        const Vec3 from = p + n * lift;
                        const double fall = occluders->nearest(from, down, lift * 0.5, o.length);
                        if (fall < 0)
                            break;
                        q = grid.nearest(from + down * fall, h * 1.5, o.up);
                        if (q < 0)
                            break;
                        water *= 0.7; // some splashes off
                    }
                    n = FromFloat(surface.normal[q]);
                    const Vec3 at = FromFloat(surface.position[q]);
                    p = p - n * Dot(p - at, n); // onto the surface's plane there
                    const Vec3 slope = down - n * Dot(down, n);
                    const double steep = Length(slope); // 0 level, 1 vertical
                    if (steep < 0.05) {
                        // level: it pools and dries where it stops
                        splat(depositSum, p, n, water, pool);
                        break;
                    }
                    splat(wetSum, p, n, water, trail);
                    // slow water leaves more behind
                    splat(depositSum, p, n, water * (1 - steep) * h / o.length * 4, trail);
                    wander = wander * 0.9 + dr.gauss() * o.meander * 0.15;
                    const Vec3 dir = slope * (1 / steep), side2 = Cross(n, dir);
                    p = p + (dir * std::cos(wander) + side2 * std::sin(wander)) * h;
                    water *= keep;
                }
            }
        }
    });
    for (size_t i = 0; i < N; ++i) {
        wet[i] = static_cast<float>(1 - std::exp(-(wetSum[i].load() / kFixed)));
        deposit[i] = static_cast<float>(1 - std::exp(-(depositSum[i].load() / kFixed)));
    }
    FillGutter(surface, {&wet, &deposit});
}

} // namespace patina::detail
