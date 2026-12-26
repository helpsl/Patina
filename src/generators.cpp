#include <cmath>
#include "generators.hpp"
#include "texelgrid.hpp"

namespace patina::detail {

void DrawScratches(SurfaceMaps& surface, const Atlas& atlas, double amount, const Expr& density,
                   ExprContext context, std::vector<float>& out) {
    const uint32_t W = surface.width, H = surface.height;
    const size_t N = size_t(W) * H;
    const double texel = surface.texel;
    const std::vector<int32_t>& chart = surface.chart;
    // an empty surface (the atlas found no layout: W = H = 0, texel infinite) has nothing to
    // scratch; its stroke count would be inf * 0 (a crash in the host's plugin, 2026-11-27)
    if (N == 0 || chart.size() < N || atlas.charts.empty() || !std::isfinite(texel))
        return;
    context.maps = &surface;
    const uint64_t stream = Mix64(context.seed ^ 0x5c7a);
    const double sweep = Rng{stream}.next() * 3.14159;
    const double perTexel = amount * 0.0016 * texel * texel / (0.001 * 0.001); // strokes per texel, flat
    const size_t candidates = static_cast<size_t>(N * perTexel * 8);
    for (size_t s = 0; s < candidates; ++s) {
        // each candidate its own stream, every draw before any test: a stroke kept or
        // dropped (a contact moved) leaves every other stroke as it was
        Rng rng{Mix64(stream ^ (uint64_t(s + 1) * 0x9e3779b97f4a7c15ULL))};
        const double rx = rng.next(), ry = rng.next();
        const uint32_t x = static_cast<uint32_t>(rx * W), y = static_cast<uint32_t>(ry * H);
        const size_t idx = size_t(y) * W + x;
        const double r0 = rng.next(), r1 = rng.next(), r2 = rng.next(), r3 = rng.next(), r4 = rng.next();
        const double g = rng.gauss();
        if (chart[idx] < 0 || surface.dist[idx] >= kInside)
            continue;
        context.index = idx;
        context.position = FromFloat(surface.position[idx]);
        context.normal = FromFloat(surface.normal[idx]);
        if (r0 > density.eval(context).v[0])
            continue;
        const int32_t face = chart[idx];
        // (the sweep is along the face's UVs: turned as its chart is in the atlas)
        const double angle = (r1 < 0.7 ? sweep + g * 0.35 : r1 * 6.2832) + atlas.charts[face].angle;
        const double length = (0.004 + 0.035 * r2 * r2) / texel * atlas.charts[face].scale; // texels
        const double depth = 0.25 + 0.75 * r3;
        const double bend = (r4 - 0.5) * 0.4;
        const int steps = static_cast<int>(length * 2) + 1;
        for (int k = 0; k <= steps; ++k) {
            const double t = double(k) / steps;
            const double a = angle + bend * t;
            const double px = x + std::cos(a) * length * t, py = y + std::sin(a) * length * t;
            const int ix = static_cast<int>(px), iy = static_cast<int>(py);
            if (ix < 0 || iy < 0 || ix >= int(W) || iy >= int(H))
                break;
            const size_t j = size_t(iy) * W + ix;
            if (chart[j] != face)
                break;
            const float v = static_cast<float>(depth * std::sin(3.14159 * t));
            out[j] = std::max(out[j], v);
        }
    }
}

namespace {

// Two unit vectors at right angles to n (and each other).
void Basis(const Vec3& n, Vec3& t, Vec3& b) {
    t = Normalised(std::abs(n.x) < 0.9 ? Cross(n, Vec3{1, 0, 0}) : Cross(n, Vec3{0, 1, 0}));
    b = Cross(n, t);
}

} // namespace

void DrawExposure(const SurfaceMaps& surface, const Occluders* occluders, const Vec3& direction, bool aroundNormal,
                  double cone, double reach, int rays, std::vector<float>& out) {
    const uint32_t W = surface.width, H = surface.height;
    // A spiral of directions, evenly spread: (x, y, z) about the cone's axis z.
    const double golden = 2.399963229728653, cosCone = std::cos(cone * 3.141592653589793 / 180);
    std::vector<Vec3> local(rays);
    for (int k = 0; k < rays; ++k) {
        const double f = (k + 0.5) / rays, phi = k * golden;
        const double z = aroundNormal ? std::sqrt(1 - f) : 1 - f * (1 - cosCone); // cosine weighted, or even in solid angle
        const double r = std::sqrt(std::max(0.0, 1 - z * z));
        local[k] = {r * std::cos(phi), r * std::sin(phi), z};
    }
    Vec3 axisT, axisB;
    Basis(direction, axisT, axisB);
    // off the surface by half a texel (at least 0.3 mm), past the facets round it
    const double lift = std::max(0.0003, surface.texel * 0.5);
    ParallelRows(H, [&](uint32_t y) {
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            if (surface.chart[idx] < 0)
                continue;
            const Vec3 p = FromFloat(surface.position[idx]), n = FromFloat(surface.normal[idx]);
            Vec3 axis = direction, t = axisT, b = axisB;
            if (aroundNormal) {
                axis = n;
                Basis(n, t, b);
            }
            const Vec3 origin = p + n * lift;
            int open = 0;
            for (const Vec3& l : local) {
                const Vec3 d = t * l.x + b * l.y + axis * l.z;
                if (Dot(d, n) <= 0)
                    continue; // into the surface
                if (!occluders || !occluders->hit(origin, d, lift * 0.5, reach))
                    ++open;
            }
            out[idx] = static_cast<float>(double(open) / rays);
        }
    });
}

void DrawFacing(const SurfaceMaps& surface, const Vec3& direction, bool side, std::vector<float>& out) {
    ParallelBlocks(out.size(), 65536, [&](size_t from, size_t to) {
        for (size_t idx = from; idx < to; ++idx)
            if (surface.chart[idx] >= 0) {
                const double d = Dot(FromFloat(surface.normal[idx]), direction);
                out[idx] = static_cast<float>(side ? 1 - std::abs(d) : d);
            }
    });
}

void DrawFlecks(const SurfaceMaps& surface, const Atlas& atlas, double amount, const Expr& density,
                ExprContext context, double sizeMin, double sizeMax, double smear, const Vec3& direction,
                std::vector<float>& out) {
    const uint32_t W = surface.width, H = surface.height;
    const double texel = surface.texel;
    context.maps = &surface;
    struct Fleck {
        size_t idx;
        double radius;           // texels
        double ux, uy;           // the smear's way in the texture (unit), or 0
        double satellites[3][3]; // offset along, across (in radii) and radius (in radii); radius 0: none
    };
    // Each row's flecks, found in parallel, then drawn in row order: the same
    // result whatever the threads do.
    std::vector<std::vector<Fleck>> rows(H);
    ParallelRows(H, [&](uint32_t y) {
        ExprContext c = context;
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            if (surface.chart[idx] < 0 || surface.dist[idx] >= kInside)
                continue;
            const int32_t chart = surface.chart[idx];
            const double side = texel / atlas.charts[chart].scale; // metres
            const uint64_t texelSeed = Mix64(context.seed ^ 0xf1ec ^ (uint64_t(idx) * 0x9e3779b97f4a7c15ULL));
            Rng rng{texelSeed};
            const double expected = amount * 1e4 * side * side;
            int count = static_cast<int>(expected);
            if (rng.next() < expected - count)
                ++count;
            if (count == 0)
                continue;
            c.index = idx;
            c.position = FromFloat(surface.position[idx]);
            c.normal = FromFloat(surface.normal[idx]);
            const double keep = density.eval(c).v[0];
            for (int k = 0; k < count; ++k) {
                // each fleck its own stream, every draw before the test: one kept or
                // dropped leaves the others as they were
                Rng fr{Mix64(texelSeed ^ (uint64_t(k + 1) * 0xbf58476d1ce4e5b9ULL))};
                const double pick = fr.next(), u = fr.next(), satPick = fr.next(), satN = fr.next();
                double sd[3][3];
                for (auto& s : sd)
                    s[0] = fr.next(), s[1] = fr.next(), s[2] = fr.next();
                if (pick >= keep)
                    continue;
                Fleck f{idx, 0, 0, 0, {}};
                f.radius = sizeMin * std::pow(sizeMax / sizeMin, u * u) / 2 / side;
                if (smear > 0) {
                    // the smear's way across the surface, then into the texture:
                    // solve a * du + b * dv = it, du and dv the texel's neighbours'
                    // steps in the scene
                    auto step = [&](size_t j, size_t back, bool hasJ, bool hasBack) {
                        if (hasJ && surface.chart[j] == chart)
                            return FromFloat(surface.position[j]) - c.position;
                        if (hasBack && surface.chart[back] == chart)
                            return c.position - FromFloat(surface.position[back]);
                        return Vec3{};
                    };
                    const Vec3 du = step(idx + 1, idx - 1, x + 1 < W, x > 0);
                    const Vec3 dv = step(idx + W, idx - W, y + 1 < H, y > 0);
                    const Vec3 along = direction - c.normal * Dot(direction, c.normal);
                    const double a11 = Dot(du, du), a12 = Dot(du, dv), a22 = Dot(dv, dv);
                    const double det = a11 * a22 - a12 * a12;
                    if (Length(along) > 0.1 && det > 1e-30) {
                        const double b1 = Dot(du, along), b2 = Dot(dv, along);
                        const double a = (a22 * b1 - a12 * b2) / det, b = (a11 * b2 - a12 * b1) / det;
                        const double l = std::hypot(a, b);
                        f.ux = a / l;
                        f.uy = b / l;
                    }
                }
                if (satPick < 0.4) {
                    const int n = 1 + static_cast<int>(satN * 3);
                    for (int s = 0; s < n; ++s) {
                        const bool ahead = f.ux != 0 || f.uy != 0;
                        f.satellites[s][0] = ahead ? (1 + smear * 3) * (1.3 + sd[s][0]) : (sd[s][0] - 0.5) * 5;
                        f.satellites[s][1] = (sd[s][1] - 0.5) * (ahead ? 1.5 : 5);
                        f.satellites[s][2] = 0.15 + 0.25 * sd[s][2];
                    }
                }
                rows[y].push_back(f);
            }
        }
    });
    // A disc, or an ellipse drawn out along (ux, uy) from its start; clipped to its chart.
    auto draw = [&](int32_t chart, double cx, double cy, double r, double ux, double uy, double stretch) {
        const double ra = r * stretch, reach = ra + 1;
        const double mx = cx + ux * (ra - r), my = cy + uy * (ra - r); // the start at (cx, cy)
        const int x0 = std::max(0, static_cast<int>(std::floor(mx - reach))), x1 = std::min<int>(W - 1, static_cast<int>(std::ceil(mx + reach)));
        const int y0 = std::max(0, static_cast<int>(std::floor(my - reach))), y1 = std::min<int>(H - 1, static_cast<int>(std::ceil(my + reach)));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const size_t j = size_t(y) * W + x;
                if (surface.chart[j] != chart)
                    continue;
                const double dx = x + 0.5 - mx, dy = y + 0.5 - my;
                double q;
                if (ux != 0 || uy != 0) {
                    const double along = dx * ux + dy * uy, across = -dx * uy + dy * ux;
                    q = std::sqrt(along * along / (ra * ra) + across * across / (r * r));
                } else {
                    q = std::hypot(dx, dy) / r;
                }
                const float v = static_cast<float>(Clamp01((1 - q) * r + 0.5));
                out[j] = std::max(out[j], v);
            }
    };
    for (const auto& row : rows)
        for (const Fleck& f : row) {
            const int32_t chart = surface.chart[f.idx];
            const double cx = f.idx % W + 0.5, cy = double(f.idx / W) + 0.5;
            const bool smeared = f.ux != 0 || f.uy != 0;
            draw(chart, cx, cy, f.radius, f.ux, f.uy, smeared ? 1 + smear * 3 : 1);
            for (const auto& s : f.satellites) {
                if (s[2] == 0)
                    continue;
                // along the smear (or anywhere round it), in the fleck's radii
                const double ax = smeared ? f.ux : 1, ay = smeared ? f.uy : 0;
                const double sx = cx + (ax * s[0] - ay * s[1]) * f.radius, sy = cy + (ay * s[0] + ax * s[1]) * f.radius;
                draw(chart, sx, sy, std::max(0.5, f.radius * s[2]), 0, 0, 1);
            }
        }
}

void DrawBlur(const SurfaceMaps& surface, const Expr& source, ExprContext context, double radius,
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
            in[idx] = static_cast<float>(source.eval(c).v[0]);
        }
    });
    const double r = std::max(radius, surface.texel * 0.75);
    const TexelGrid grid(surface, r);
    ParallelRows(H, [&](uint32_t y) {
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            if (surface.chart[idx] < 0 || surface.dist[idx] >= kInside)
                continue;
            const Vec3 p = FromFloat(surface.position[idx]), n = FromFloat(surface.normal[idx]);
            double sum = 0, weight = 0;
            grid.visit(p, [&](uint32_t j) {
                const double d = Length(FromFloat(surface.position[j]) - p);
                if (d >= r || Dot(FromFloat(surface.normal[j]), n) <= 0)
                    return;
                const double w = 1 - d / r;
                sum += w * in[j];
                weight += w;
            });
            out[idx] = static_cast<float>(weight > 0 ? sum / weight : in[idx]);
        }
    });
    FillGutter(surface, {&out});
}

} // namespace patina::detail
