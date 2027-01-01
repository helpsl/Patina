#include "surface.hpp"
#include "simd4.hpp"

#include <limits>

namespace patina::detail {

SurfaceMaps SurfaceOf(const Atlas& atlas, const Pose& pose) {
    SurfaceMaps out;
    const uint32_t W = atlas.width, H = atlas.height;
    const float texel = 1 / atlas.texelsPerUnit * pose.scale; // metres per texel
    out.width = W;
    out.height = H;
    out.texel = texel;
    out.wide[0] = EdgeReach(texel).share, out.wide[1] = BroadReach(texel).share, out.wide[2] = EnclosureReach(texel).share;
    for (const Atlas::Chart& ch : atlas.charts)
        out.chartTexel.push_back(texel / ch.scale);
    return out;
}

void TraceTexels(SurfaceMaps& out, const Mesh& mesh, const Atlas& atlas, const Pose& pose) {
    const uint32_t W = out.width, H = out.height;
    const size_t N = size_t(W) * H;
    // Where each texel is on the solid: position and normal (scene space),
    // the face it belongs to, and how far outside that face it lies (gutter).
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
        shared::vec2 t[3];       // its corners, texels
        int x0, y0, x1, y1;      // what it may reach, gutter included
    };
    std::vector<Flat> flats;
    const uint32_t kBand = 32, bands = (H + kBand - 1) / kBand;
    std::vector<std::vector<uint32_t>> bandFlats(bands);
    for (uint32_t f = 0; f < atlas.charts.size(); ++f)
        for (uint32_t i : atlas.charts[f].triangles) {
            const auto corner = [&](int k) {
                const Vertex& v = mesh.vertices[mesh.indices[i + k]];
                return shared::vec2(v.uv[0] * float(W), v.uv[1] * float(H));
            };
            Flat q{i, f, {corner(0), corner(1), corner(2)}, 0, 0, 0, 0};
            const auto& t = q.t;
            q.x0 = std::max(0, static_cast<int>(std::floor(std::min({t[0].x, t[1].x, t[2].x}))) - kGutter);
            q.x1 = std::min(static_cast<int>(W) - 1, static_cast<int>(std::ceil(std::max({t[0].x, t[1].x, t[2].x}))) + kGutter);
            q.y0 = std::max(0, static_cast<int>(std::floor(std::min({t[0].y, t[1].y, t[2].y}))) - kGutter);
            q.y1 = std::min(static_cast<int>(H) - 1, static_cast<int>(std::ceil(std::max({t[0].y, t[1].y, t[2].y}))) + kGutter);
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
            const auto faceUV = [&](int k) {
                const auto& f = atlas.faceUV[mesh.indices[i + k]];
                return Vec3(f[0], f[1], 0);
            };
            const Vec3 F[3] = {faceUV(0), faceUV(1), faceUV(2)};
            const RowSpan span(t[0], t[1], t[2], kGutter);
            for (int y = std::max(q.y0, int(band * kBand)); y <= std::min(q.y1, int(band * kBand + kBand) - 1); ++y) {
                int x0 = q.x0, x1 = q.x1;
                span.clip(y + 0.5f, x0, x1);
                for (int x = x0; x <= x1; ++x) {
                    const shared::vec2 c(x + 0.5f, y + 0.5f);
                    const shared::Near near = shared::NearTriangle(t[0] - c, t[1] - c, t[2] - c);
                    const size_t idx = size_t(y) * W + x;
                    if (near.apart > float(kGutter) || near.apart >= dist[idx])
                        continue;
                    dist[idx] = near.apart;
                    chart[idx] = static_cast<int32_t>(q.chart);
                    const Vec3 p = shared::Between(P[0], P[1], P[2], near.weights);
                    const Vec3 n = Normalised(shared::Between(Nn[0], Nn[1], Nn[2], near.weights));
                    pos[idx] = {p.x, p.y, p.z};
                    nrm[idx] = {n.x, n.y, n.z};
                    // its UV on the face (metres), from the face UVs the layout kept
                    const Vec3 uv = shared::Between(F[0], F[1], F[2], near.weights) * pose.scale;
                    out.uv[idx] = {uv.x, uv.y};
                }
            }
        }
    });

    for (const char* map : kSurfaceMaps)
        out.add(map);
}

namespace {
Reach Over(float radius, float spacing, float texel) {
    const float more = std::max(1.0f, texel / (4 * spacing));   // (no more than 16 points a texel)
    return {radius * more, spacing * more, 1 / more};
}
} // namespace
Reach EdgeReach(float texel) {
    const float radius = 0.0045f, wide = std::max(radius, 1.5f * texel);
    return {wide, wide > radius ? wide / 4 : std::max(0.0006f, texel * 0.7f), radius / wide};
}
Reach BroadReach(float texel) { return Over(0.015f, 0.0025f, texel); }

OwnPoints PointsOf(const Mesh& mesh, const Pose& pose, float texel, const std::vector<PointCloud::Box>* clip, uint64_t seed) {
    OwnPoints out{EdgeReach(texel), BroadReach(texel)};
    out.fine.add(mesh, pose, out.edge.spacing, seed ^ 0x51, clip);
    out.broad.add(mesh, pose, out.wide.spacing, seed ^ 0x52, clip);
    return out;
}

namespace {

// The sums over the points near a texel are whole numbers of 2^-20 (shared::kShare), so that they are the same in any order:
// whatever else is in the cloud, and as neighbours.comp has them. Four points are summed at a time (simd4.hpp).
constexpr size_t Lanes = PointCloud::kBinLanes;
static_assert(Lanes == 8);
constexpr size_t kMostPoints = 1000 * Lanes;   // before a lane's 32 bits could be full

int64_t SumOf(const I4 (&v)[2]) {
    int32_t n[Lanes];
    v[0].store(n), v[1].store(n + 4);
    int64_t s = 0;
    for (const int32_t k : n)
        s += k;
    return s;
}

// How the surface bends round a texel at p, by how the normals spread: a neighbour whose normal leans away along the way
// to it is over a convex bend, toward it a concave one. (The normals are smooth across the facets of a curved face, and
// differ sharply across real edges; the positions would show the facets.)
struct BendSums {
    int64_t weight = 0, convex = 0, concave = 0;
};
BendSums BendRound(const PointCloud::Bin& bin, float radius, const float p[3], const float n[3]) {
    const F4 x = F4::all(p[0]), y = F4::all(p[1]), z = F4::all(p[2]);
    const F4 nx = F4::all(n[0]), ny = F4::all(n[1]), nz = F4::all(n[2]);
    const F4 share = F4::all(shared::kShare);
    const F4 r2 = F4::all(radius * radius), inv = F4::all(1 / radius), one = F4::all(1), zero = F4::all(0);
    const F4 tiny = F4::all(1e-30f), least = F4::all(1e-14f), wall = F4::all(-0.3f);
    BendSums sums;
    for (size_t from = 0; from < bin.size(); from += kMostPoints) {
        I4 sw[2], cv[2], cc[2];
        for (size_t i = from; i < std::min(bin.size(), from + kMostPoints); i += Lanes)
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
                sw[h].add(Keep(in, w * share));
                cv[h].add(Keep(in & (ws > zero), ws * share));
                cc[h].add(Keep(in & (ws < zero), (zero - ws) * share));
            }
        sums.weight += SumOf(sw), sums.convex += SumOf(cv), sums.concave += SumOf(cc);
    }
    return sums;
}

// How much of what is round a texel is over it.
struct CoverSums {
    int64_t weight = 0, over = 0;
};
CoverSums CoverRound(const PointCloud::Bin& bin, float radius, const float p[3], const float n[3]) {
    const F4 x = F4::all(p[0]), y = F4::all(p[1]), z = F4::all(p[2]);
    const F4 nx = F4::all(n[0]), ny = F4::all(n[1]), nz = F4::all(n[2]);
    const F4 share = F4::all(shared::kShare);
    const F4 r2 = F4::all(radius * radius), inv = F4::all(1 / radius), one = F4::all(1), zero = F4::all(0);
    const F4 tiny = F4::all(1e-30f), least = F4::all(1e-12f), behind = F4::all(-0.15f);
    CoverSums sums;
    for (size_t from = 0; from < bin.size(); from += kMostPoints) {
        I4 sw[2], oc[2];
        for (size_t i = from; i < std::min(bin.size(), from + kMostPoints); i += Lanes)
            for (size_t h = 0; h < 2; ++h) {
                const size_t j = i + 4 * h;
                const F4 dx = F4::load(&bin.px[j]) - x, dy = F4::load(&bin.py[j]) - y, dz = F4::load(&bin.pz[j]) - z;
                const F4 len2 = dx * dx + dy * dy + dz * dz;
                const F4 len = Sqrt(Max(len2, tiny));
                const F4 up = nx * dx + ny * dy + nz * dz;
                // (behind the surface: not over it)
                const M4 in = (len2 >= least) & (len2 <= r2) & (up >= behind * len);
                const F4 w = one - len * inv;
                sw[h].add(Keep(in, w * share));
                oc[h].add(Keep(in, w * (Max(up, zero) / len) * share));
            }
        sums.weight += SumOf(sw), sums.over += SumOf(oc);
    }
    return sums;
}

// The charted texels by cells of space a radius across (an atlas tile can straddle charts far apart), so that each cell's
// neighbours are gathered once. In (cell, texel) order: the same cells, gathers and sums every time.
class TexelCells {
public:
    explicit TexelCells(const SurfaceMaps& surface)
      : surface(surface) {
        for (size_t idx = 0; idx < surface.chart.size(); ++idx)
            if (surface.chart[idx] >= 0)
                m_charted.push_back(idx);
        m_keyed.resize(m_charted.size());
    }

    // Calls visit(texel, position, normal, the cloud's points within `radius` of its cell) for each.
    template <class Visit>
    void eachWithPoints(const PointCloud& cloud, float radius, Visit&& visit) {
        auto at = [&](float v) { return static_cast<uint64_t>(static_cast<int64_t>(std::floor(v / radius)) + (1 << 20)) & 0x1FFFFF; };
        ParallelBlocks(m_charted.size(), 32768, [&](size_t from, size_t to) {
            for (size_t i = from; i < to; ++i) {
                const auto& p = surface.position[m_charted[i]];
                m_keyed[i] = {at(p[0]) << 42 | at(p[1]) << 21 | at(p[2]), m_charted[i]};
            }
        });
        ParallelSort(m_keyed);
        m_starts.clear();
        for (uint32_t i = 0; i < m_keyed.size(); ++i)
            if (i == 0 || m_keyed[i].first != m_keyed[i - 1].first)
                m_starts.push_back(i);
        m_starts.push_back(static_cast<uint32_t>(m_keyed.size()));
        ParallelRows(static_cast<uint32_t>(m_starts.size() - 1), [&](uint32_t b) {
            thread_local PointCloud::Bin bin;
            Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
            for (uint32_t i = m_starts[b]; i < m_starts[b + 1]; ++i) {
                const Vec3 p = FromFloat(surface.position[m_keyed[i].second]);
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            }
            cloud.gather(lo, hi, radius, bin);
            for (uint32_t i = m_starts[b]; i < m_starts[b + 1]; ++i) {
                const size_t idx = m_keyed[i].second;
                visit(idx, surface.position[idx].data(), surface.normal[idx].data(), bin);
            }
        });
    }

private:
    const SurfaceMaps& surface;
    std::vector<size_t> m_charted;
    std::vector<std::pair<uint64_t, size_t>> m_keyed;   // cell, texel
    std::vector<uint32_t> m_starts;                     // of each cell in m_keyed, and the end
};

} // namespace

void MeasureEdges(SurfaceMaps& out, OwnPoints& points) {
    points.fine.build();
    std::vector<float>& convex = out.maps[0].values;
    std::vector<float>& crease = out.maps[1].values;
    TexelCells(out).eachWithPoints(points.fine, points.edge.radius, [&](size_t idx, const float* p, const float* n, const PointCloud::Bin& bin) {
        const BendSums s = BendRound(bin, points.edge.radius, p, n);
        convex[idx] = shared::Ratio(s.convex, s.weight);
        crease[idx] = shared::Ratio(s.concave, s.weight);
    });
}

void MeasureBroadEdges(SurfaceMaps& out, OwnPoints& points) {
    points.broad.build();
    std::vector<float>& broadConvex = out.maps[2].values;
    TexelCells(out).eachWithPoints(points.broad, points.wide.radius, [&](size_t idx, const float* p, const float* n, const PointCloud::Bin& bin) {
        const BendSums s = BendRound(bin, points.wide.radius, p, n);
        broadConvex[idx] = shared::Ratio(s.convex, s.weight);
    });
}

void MeasureEnclosure(SurfaceMaps& out, const PointCloud& scene) {
    const float radius = EnclosureReach(out.texel).radius;
    std::vector<float>& occlusion = out.maps[3].values;
    TexelCells(out).eachWithPoints(scene, radius, [&](size_t idx, const float* p, const float* n, const PointCloud::Bin& bin) {
        const CoverSums s = CoverRound(bin, radius, p, n);
        occlusion[idx] = shared::Ratio(s.over, s.weight);
    });
}

void MeasureContacts(SurfaceMaps& out, const std::vector<Contact>& contacts) {
    std::vector<float>& contact = out.maps[4].values;
    ParallelRows(out.height, [&](uint32_t y) {
        for (uint32_t x = 0; x < out.width; ++x) {
            const size_t idx = size_t(y) * out.width + x;
            if (out.chart[idx] < 0)
                continue;
            const Vec3 p = FromFloat(out.position[idx]);
            float c = 0;
            for (const Contact& k : contacts)
                c += shared::Touch(p - k.centre, k.radius, k.strength);
            contact[idx] = std::min(1.0f, c);
        }
    });
}

} // namespace patina::detail

namespace patina {
Reach EnclosureReach(float texel) { return detail::Over(0.03f, 0.004f, texel); }
} // namespace patina
