#include "surface.hpp"
#include "simd4.hpp"

#include <format>
#include <limits>

namespace patina::detail {

SurfaceMaps MeasureSurface(const Mesh& mesh, const Atlas& atlas, const Pose& pose, const PointCloud& scene,
                           const std::vector<Contact>& contacts, const std::vector<PointCloud::Box>* clip,
                           uint64_t seed, const char* name) {
    StageTimer timer{name ? name : ""};
    SurfaceMaps out;
    const uint32_t W = atlas.width, H = atlas.height;
    const size_t N = size_t(W) * H;
    const double texel = 1 / atlas.texelsPerUnit * pose.scale; // metres per texel
    out.width = W;
    out.height = H;
    out.texel = texel;
    for (const Atlas::Chart& ch : atlas.charts)
        out.chartTexel.push_back(texel / ch.scale);

    // 1. Where each texel is on the solid: position and normal (scene space),
    //    the face it belongs to, and how far outside that face it lies (gutter).
    auto& pos = out.position;
    auto& nrm = out.normal;
    auto& dist = out.dist;
    auto& chart = out.chart;
    pos.resize(N);
    nrm.resize(N);
    out.uv.resize(N);
    dist.assign(N, std::numeric_limits<float>::max());
    chart.assign(N, -1);
    // (charts nest in each other's boxes: a texel is the nearest chart's, the first of them as near.)
    // Bands of rows, each over its triangles in the charts' order: any thread's band comes out the same.
    struct Flat {
        uint32_t index, chart;   // into mesh.indices
        double t[3][2];          // its corners, texels
        int x0, y0, x1, y1;      // what it may reach, gutter included
    };
    std::vector<Flat> flats;
    const uint32_t kBand = 32, bands = (H + kBand - 1) / kBand;
    std::vector<std::vector<uint32_t>> bandFlats(bands);
    for (uint32_t f = 0; f < atlas.charts.size(); ++f)
        for (uint32_t i : atlas.charts[f].triangles) {
            Flat q{i, f, {}, 0, 0, 0, 0};
            auto& t = q.t;
            for (int k = 0; k < 3; ++k) {
                const Vertex& v = mesh.vertices[mesh.indices[i + k]];
                t[k][0] = v.uv[0] * W;
                t[k][1] = v.uv[1] * H;
            }
            const double area2 = (t[1][0] - t[0][0]) * (t[2][1] - t[0][1]) - (t[2][0] - t[0][0]) * (t[1][1] - t[0][1]);
            if (std::abs(area2) < 1e-9)
                continue;
            q.x0 = std::max(0, static_cast<int>(std::floor(std::min({t[0][0], t[1][0], t[2][0]}))) - kGutter);
            q.x1 = std::min(static_cast<int>(W) - 1, static_cast<int>(std::ceil(std::max({t[0][0], t[1][0], t[2][0]}))) + kGutter);
            q.y0 = std::max(0, static_cast<int>(std::floor(std::min({t[0][1], t[1][1], t[2][1]}))) - kGutter);
            q.y1 = std::min(static_cast<int>(H) - 1, static_cast<int>(std::ceil(std::max({t[0][1], t[1][1], t[2][1]}))) + kGutter);
            for (int b = q.y0 / int(kBand); b <= q.y1 / int(kBand) && q.x0 <= q.x1 && q.y0 <= q.y1; ++b)
                bandFlats[b].push_back(static_cast<uint32_t>(flats.size()));
            flats.push_back(q);
        }
    ParallelRows(bands, [&](uint32_t band) {
        for (uint32_t at : bandFlats[band]) {
            const Flat& q = flats[at];
            const auto& t = q.t;
            const uint32_t i = q.index;
            const Vertex* v[3] = {&mesh.vertices[mesh.indices[i]], &mesh.vertices[mesh.indices[i + 1]],
                                  &mesh.vertices[mesh.indices[i + 2]]};
            const Vec3 P[3] = {pose.point(v[0]->position), pose.point(v[1]->position), pose.point(v[2]->position)};
            const Vec3 Nn[3] = {pose.direction(v[0]->normal), pose.direction(v[1]->normal), pose.direction(v[2]->normal)};
            const RowSpan span(t[0], t[1], t[2], kGutter);
            for (int y = std::max(q.y0, int(band * kBand)); y <= std::min(q.y1, int(band * kBand + kBand) - 1); ++y) {
                int x0 = q.x0, x1 = q.x1;
                span.clip(y + 0.5, x0, x1);
                for (int x = x0; x <= x1; ++x) {
                    const double c[2] = {x + 0.5, y + 0.5};
                    double w[3];
                    ClosestBarycentric(c, t[0], t[1], t[2], w);
                    const double px = w[0] * t[0][0] + w[1] * t[1][0] + w[2] * t[2][0];
                    const double py = w[0] * t[0][1] + w[1] * t[1][1] + w[2] * t[2][1];
                    const float d = static_cast<float>(std::hypot(px - c[0], py - c[1]));
                    const size_t idx = size_t(y) * W + x;
                    if (d > kGutter || d >= dist[idx])
                        continue;
                    dist[idx] = d;
                    chart[idx] = static_cast<int32_t>(q.chart);
                    const Vec3 p = P[0] * w[0] + P[1] * w[1] + P[2] * w[2];
                    const Vec3 n = Normalised(Nn[0] * w[0] + Nn[1] * w[1] + Nn[2] * w[2]);
                    pos[idx] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
                    nrm[idx] = {static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z)};
                    // its UV on the face (metres), from the face UVs the layout kept
                    double fu = 0, fv = 0;
                    for (int k = 0; k < 3; ++k) {
                        const auto& f = atlas.faceUV[mesh.indices[i + k]];
                        fu += w[k] * f[0], fv += w[k] * f[1];
                    }
                    out.uv[idx] = {static_cast<float>(fu * pose.scale), static_cast<float>(fv * pose.scale)};
                }
            }
        }
    });

    timer.lap("  surface.raster");
    // 2. The part's own surface, finely: how convex (edges) or concave
    //    (creases) it is within a few millimetres of each texel.
    //    The same again at a broader scale finds the rounded edges, the
    //    bar's and the boxes' corners, that read as flat at the fine one.
    const double edgeRadius = 0.0045, broadRadius = 0.015;
    PointCloud own(edgeRadius), ownBroad(broadRadius);
    own.add(mesh, pose, std::max(0.0006, texel * 0.7), seed ^ 0x51, clip);
    own.build();
    ownBroad.add(mesh, pose, 0.0025, seed ^ 0x52, clip);
    ownBroad.build();
    timer.lap(std::format("  surface.clouds {}+{} pts", own.size(), ownBroad.size()));
    const double occlusionRadius = kEnclosureRadius;

    // Convexity and concavity of the surface round (p, n) within `radius`,
    // from how the normals spread: a neighbour whose normal leans away along
    // the way to it is over a convex bend, toward it a concave one. The
    // normals are smooth across the tessellation's facets (positions are not:
    // they would draw the facets' edges), and differ sharply across real edges.
    // Enclosure: how much of what is round the texel within a few centimetres
    // is over it.
    //
    // A bucket of texels at a time (bake 4, 2026-12-09: per texel through 27
    // hashed cells this took two thirds of a bake): the texels a radius-sized
    // cell of space holds share one gather of their neighbours as float arrays,
    // and each texel sums them four at a time (simd4.hpp) in kBinLanes lanes,
    // each lane in order, the lanes added in order: the same bits on x86 and
    // arm64, vectorised or not. A point out of reach adds an exact +0, so the
    // sums don't depend on what else is in a cloud. (Each point counts once:
    // the old walk counted a cell twice when two of its 27 shared a hash key.)
    constexpr size_t Lanes = PointCloud::kBinLanes;
    struct Sums {
        double sumW, a, b;
    };
    // (lanes 0-3 and 4-7 two F4s; out-of-reach points kept as +0)
    auto lanes = [](const F4 (&v)[2]) {
        float f[Lanes];
        v[0].store(f), v[1].store(f + 4);
        double s = 0;
        for (size_t l = 0; l < Lanes; ++l)
            s += f[l];
        return s;
    };
    auto curvature = [&](const PointCloud::Bin& bin, float radius, const float p[3], const float n[3]) {
        const F4 x = F4::all(p[0]), y = F4::all(p[1]), z = F4::all(p[2]);
        const F4 nx = F4::all(n[0]), ny = F4::all(n[1]), nz = F4::all(n[2]);
        const F4 r2 = F4::all(radius * radius), inv = F4::all(1 / radius), one = F4::all(1), zero = F4::all(0);
        const F4 tiny = F4::all(1e-30f), least = F4::all(1e-14f), wall = F4::all(-0.3f);
        F4 sw[2] = {zero, zero}, cv[2] = {zero, zero}, cc[2] = {zero, zero};
        for (size_t i = 0; i < bin.size(); i += Lanes)
            for (size_t h = 0; h < 2; ++h) {
                const size_t j = i + 4 * h;
                const F4 dx = F4::load(&bin.px[j]) - x, dy = F4::load(&bin.py[j]) - y, dz = F4::load(&bin.pz[j]) - z;
                const F4 qx = F4::load(&bin.nx[j]), qy = F4::load(&bin.ny[j]), qz = F4::load(&bin.nz[j]);
                const F4 len2 = dx * dx + dy * dy + dz * dz;
                const F4 len = Sqrt(Max(len2, tiny));
                const F4 mn = qx * nx + qy * ny + qz * nz;
                const F4 nd = nx * dx + ny * dy + nz * dz;
                // (the far side of a thin wall is not this surface's edge)
                const M4 in = AndNot((len2 >= least) & (len2 <= r2), (mn < wall) & (nd < zero));
                const F4 w = one - len * inv;
                const F4 ws = w * (((qx - nx) * dx + (qy - ny) * dy + (qz - nz) * dz) / len);
                sw[h] = sw[h] + Keep(in, w);
                cv[h] = cv[h] + Keep(in & (ws > zero), ws);
                cc[h] = cc[h] + Keep(in & (ws < zero), zero - ws);
            }
        return Sums{lanes(sw), lanes(cv), lanes(cc)};
    };
    auto enclosure = [&](const PointCloud::Bin& bin, float radius, const float p[3], const float n[3]) {
        const F4 x = F4::all(p[0]), y = F4::all(p[1]), z = F4::all(p[2]);
        const F4 nx = F4::all(n[0]), ny = F4::all(n[1]), nz = F4::all(n[2]);
        const F4 r2 = F4::all(radius * radius), inv = F4::all(1 / radius), one = F4::all(1), zero = F4::all(0);
        const F4 tiny = F4::all(1e-30f), least = F4::all(1e-12f), behind = F4::all(-0.15f);
        F4 sw[2] = {zero, zero}, oc[2] = {zero, zero};
        for (size_t i = 0; i < bin.size(); i += Lanes)
            for (size_t h = 0; h < 2; ++h) {
                const size_t j = i + 4 * h;
                const F4 dx = F4::load(&bin.px[j]) - x, dy = F4::load(&bin.py[j]) - y, dz = F4::load(&bin.pz[j]) - z;
                const F4 len2 = dx * dx + dy * dy + dz * dz;
                const F4 len = Sqrt(Max(len2, tiny));
                const F4 up = nx * dx + ny * dy + nz * dz;
                // (behind the surface: not over it)
                const M4 in = (len2 >= least) & (len2 <= r2) & (up >= behind * len);
                const F4 w = one - len * inv;
                sw[h] = sw[h] + Keep(in, w);
                oc[h] = oc[h] + Keep(in, w * (Max(up, zero) / len));
            }
        return Sums{lanes(sw), lanes(oc), 0};
    };

    for (const char* name : kSurfaceMaps)
        out.add(name);
    std::vector<float>& convex = out.maps[0].values;
    std::vector<float>& crease = out.maps[1].values;
    std::vector<float>& broadConvex = out.maps[2].values;
    std::vector<float>& occlusion = out.maps[3].values;
    std::vector<float>& contact = out.maps[4].values;
    // The charted texels in buckets a radius across (in space: an atlas tile
    // can straddle charts far apart), each bucket's neighbours gathered once.
    // In (cell, texel) order: the same buckets, gathers and sums every time.
    std::vector<size_t> charted;
    for (size_t idx = 0; idx < N; ++idx)
        if (chart[idx] >= 0)
            charted.push_back(idx);
    std::vector<std::pair<uint64_t, size_t>> keyed(charted.size());
    std::vector<uint32_t> starts;
    auto byBucket = [&](const PointCloud& cloud, double radius, auto&& visit) {
        auto at = [&](float v) { return static_cast<uint64_t>(static_cast<int64_t>(std::floor(v / radius)) + (1 << 20)) & 0x1FFFFF; };
        ParallelBlocks(charted.size(), 32768, [&](size_t from, size_t to) {
            for (size_t i = from; i < to; ++i) {
                const auto& p = pos[charted[i]];
                keyed[i] = {at(p[0]) << 42 | at(p[1]) << 21 | at(p[2]), charted[i]};
            }
        });
        ParallelSort(keyed);
        starts.clear();
        for (uint32_t i = 0; i < keyed.size(); ++i)
            if (i == 0 || keyed[i].first != keyed[i - 1].first)
                starts.push_back(i);
        starts.push_back(static_cast<uint32_t>(keyed.size()));
        ParallelRows(static_cast<uint32_t>(starts.size() - 1), [&](uint32_t b) {
            thread_local PointCloud::Bin bin;
            Vec3 lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
            for (uint32_t i = starts[b]; i < starts[b + 1]; ++i) {
                const Vec3 p = FromFloat(pos[keyed[i].second]);
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            }
            const Vec3 origin = (lo + hi) * 0.5;
            cloud.gather(lo, hi, radius, origin, bin);
            for (uint32_t i = starts[b]; i < starts[b + 1]; ++i) {
                const size_t idx = keyed[i].second;
                const float p[3] = {static_cast<float>(pos[idx][0] - origin.x), static_cast<float>(pos[idx][1] - origin.y),
                                    static_cast<float>(pos[idx][2] - origin.z)};
                visit(idx, p, nrm[idx].data(), bin);
            }
        });
    };
    byBucket(own, edgeRadius, [&](size_t idx, const float* p, const float* n, const PointCloud::Bin& bin) {
        const Sums s = curvature(bin, float(edgeRadius), p, n);
        convex[idx] = static_cast<float>(s.sumW > 0 ? s.a / s.sumW : 0);
        crease[idx] = static_cast<float>(s.sumW > 0 ? s.b / s.sumW : 0);
    });
    byBucket(ownBroad, broadRadius, [&](size_t idx, const float* p, const float* n, const PointCloud::Bin& bin) {
        const Sums s = curvature(bin, float(broadRadius), p, n);
        broadConvex[idx] = static_cast<float>(s.sumW > 0 ? s.a / s.sumW : 0);
    });
    byBucket(scene, occlusionRadius, [&](size_t idx, const float* p, const float* n, const PointCloud::Bin& bin) {
        const Sums s = enclosure(bin, float(occlusionRadius), p, n);
        if (s.sumW > 0)
            occlusion[idx] = static_cast<float>(s.a / s.sumW);
    });
    // 4. Hands.
    if (!contacts.empty())
        ParallelRows(H, [&](uint32_t y) {
            for (uint32_t x = 0; x < W; ++x) {
                const size_t idx = size_t(y) * W + x;
                if (chart[idx] < 0)
                    continue;
                const Vec3 p = FromFloat(pos[idx]);
                double c = 0;
                for (const Contact& k : contacts) {
                    const double r = Length(p - k.centre) / k.radius;
                    if (r < 1)
                        c += k.strength * (1 - r * r) * (1 - r * r);
                }
                contact[idx] = static_cast<float>(std::min(1.0, c));
            }
        });
    timer.lap("  surface.neighbours");
    return out;
}

} // namespace patina::detail
