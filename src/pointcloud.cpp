#include <patina/pointcloud.hpp>

#include "detail.hpp"

namespace patina {

using namespace detail;

void PointCloud::add(const Mesh& mesh, const Pose& pose, float spacing, uint64_t seed,
                     const std::vector<Box>* clip) {
    auto inside = [](const Box& b, const Vec3& p) {
        return p.x >= b.lo.x && p.x <= b.hi.x && p.y >= b.lo.y && p.y <= b.hi.y && p.z >= b.lo.z && p.z <= b.hi.z;
    };
    // the boxes a triangle's bounds meet (all it needs testing against)
    auto meets = [&](const Vec3& a, const Vec3& b, const Vec3& c, std::vector<const Box*>& boxes) {
        boxes.clear();
        for (const Box& box : *clip)
            if (!(std::max({a.x, b.x, c.x}) < box.lo.x || std::min({a.x, b.x, c.x}) > box.hi.x ||
                  std::max({a.y, b.y, c.y}) < box.lo.y || std::min({a.y, b.y, c.y}) > box.hi.y ||
                  std::max({a.z, b.z, c.z}) < box.lo.z || std::min({a.z, b.z, c.z}) > box.hi.z))
                boxes.push_back(&box);
        return !boxes.empty();
    };
    // How many points each triangle has. Each its own stream, whichever others are clipped away: a point's
    // draws are known by its number, so any thread can make it.
    struct Sampled {
        uint32_t triangle;
        uint64_t seed;
        size_t first;      // its first point, of all
    };
    std::vector<Sampled> sampled;
    size_t total = 0;
    const float perArea = 1 / (spacing * spacing);
    std::vector<const Box*> touched;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Vec3 a = pose.point(mesh.vertices[mesh.indices[i]].position);
        const Vec3 b = pose.point(mesh.vertices[mesh.indices[i + 1]].position);
        const Vec3 c = pose.point(mesh.vertices[mesh.indices[i + 2]].position);
        if (clip && !meets(a, b, c, touched))
            continue;
        const uint64_t own = shared::PointsSeed(seed, static_cast<uint32_t>(i));
        const uint32_t count = shared::PointsOver(shared::AreaOf(a, b, c), perArea, own);
        if (count)
            sampled.push_back({static_cast<uint32_t>(i), own, total});
        total += count;
    }
    // Each block of points made in its place, those outside the boxes left out, then the blocks closed up:
    // the order one thread would give.
    const size_t base = m_pos.size(), block = 8192;
    m_pos.resize(base + total);
    m_nrm.resize(base + total);
    std::vector<size_t> kept(total / block + 1, 0);
    ParallelBlocks(total, block, [&](size_t from, size_t to) {
        std::vector<const Box*> boxes;
        size_t t = std::upper_bound(sampled.begin(), sampled.end(), from, [](size_t p, const Sampled& s) { return p < s.first; }) -
                   sampled.begin() - 1;
        size_t out = base + from;
        for (size_t p = from; p < to; ++t) {
            const Sampled& s = sampled[t];
            const size_t end = std::min(to, t + 1 < sampled.size() ? sampled[t + 1].first : total);
            const Vertex& va = mesh.vertices[mesh.indices[s.triangle]];
            const Vertex& vb = mesh.vertices[mesh.indices[s.triangle + 1]];
            const Vertex& vc = mesh.vertices[mesh.indices[s.triangle + 2]];
            const Vec3 a = pose.point(va.position), b = pose.point(vb.position), c = pose.point(vc.position);
            const Vec3 na = pose.direction(va.normal), nb = pose.direction(vb.normal), nc = pose.direction(vc.normal);
            if (clip)
                meets(a, b, c, boxes);
            for (; p < end; ++p) {
                if (p != from && p % block == 0)   // (all of them on this thread: a new block's place)
                    kept[p / block - 1] = out - (base + p - block), out = base + p;
                const Vec3 weights = shared::PointOver(s.seed, static_cast<uint32_t>(p - s.first));
                const Vec3 q = shared::Between(a, b, c, weights);
                if (clip && std::none_of(boxes.begin(), boxes.end(), [&](const Box* box) { return inside(*box, q); }))
                    continue;
                const Vec3 n = Normalised(shared::Between(na, nb, nc, weights));
                m_pos[out] = {q.x, q.y, q.z};
                m_nrm[out] = {n.x, n.y, n.z};
                ++out;
            }
        }
        const size_t last = (to - 1) / block;
        kept[last] = out - (base + last * block);
    });
    size_t end = base;
    for (size_t b = 0; b * block < total; ++b) {
        const size_t from = base + b * block;
        if (from != end) {
            std::copy(m_pos.begin() + from, m_pos.begin() + from + kept[b], m_pos.begin() + end);
            std::copy(m_nrm.begin() + from, m_nrm.begin() + from + kept[b], m_nrm.begin() + end);
        }
        end += kept[b];
    }
    m_pos.resize(end);
    m_nrm.resize(end);
}

void PointCloud::build() {
    // (by key, then as added: a cell's points in the order they were added, whatever else is in the cloud)
    std::vector<std::pair<int64_t, uint32_t>> keyed(m_pos.size());
    ParallelBlocks(keyed.size(), 32768, [&](size_t from, size_t to) {
        for (size_t i = from; i < to; ++i)
            keyed[i] = {key(static_cast<int64_t>(std::floor(m_pos[i][0] / m_cell)),
                            static_cast<int64_t>(std::floor(m_pos[i][1] / m_cell)),
                            static_cast<int64_t>(std::floor(m_pos[i][2] / m_cell))),
                        static_cast<uint32_t>(i)};
    });
    ParallelSort(keyed);
    m_cells.build(keyed);
    m_order.resize(keyed.size());
    m_cellPos.resize(keyed.size());
    m_cellNrm.resize(keyed.size());
    ParallelBlocks(keyed.size(), 32768, [&](size_t from, size_t to) {
        for (size_t i = from; i < to; ++i) {
            m_order[i] = keyed[i].second;
            m_cellPos[i] = m_pos[keyed[i].second], m_cellNrm[i] = m_nrm[keyed[i].second];
        }
    });
}

void PointCloud::gather(const Vec3& lo, const Vec3& hi, float reach, Bin& out) const {
    for (std::vector<float>* v : {&out.px, &out.py, &out.pz, &out.nx, &out.ny, &out.nz})
        v->clear();
    const float r2 = reach * reach;
    auto cell = [&](float v) { return static_cast<int64_t>(std::floor(v / m_cell)); };
    auto outside = [](float v, float a, float b) { return v < a ? a - v : v > b ? v - b : 0.0f; };
    const int64_t x0 = cell(lo.x - reach), x1 = cell(hi.x + reach);
    const int64_t y0 = cell(lo.y - reach), y1 = cell(hi.y + reach);
    const int64_t z0 = cell(lo.z - reach), z1 = cell(hi.z + reach);
    for (int64_t z = z0; z <= z1; ++z)
        for (int64_t y = y0; y <= y1; ++y)
            for (int64_t x = x0; x <= x1; ++x) {
                const auto [from, to] = m_cells.find(key(x, y, z));
                for (uint32_t i = from; i < to; ++i) {
                    const std::array<float, 3>& q = m_cellPos[i];
                    // (cells sharing a hash key share a run, an empty one another's too: each point is taken in its own cell, once)
                    if (cell(q[0]) != x || cell(q[1]) != y || cell(q[2]) != z)
                        continue;
                    const float dx = outside(q[0], lo.x, hi.x), dy = outside(q[1], lo.y, hi.y), dz = outside(q[2], lo.z, hi.z);
                    if (dx * dx + dy * dy + dz * dz > r2 * 1.0001f)
                        continue;
                    out.px.push_back(q[0]);
                    out.py.push_back(q[1]);
                    out.pz.push_back(q[2]);
                    out.nx.push_back(m_cellNrm[i][0]);
                    out.ny.push_back(m_cellNrm[i][1]);
                    out.nz.push_back(m_cellNrm[i][2]);
                }
            }
    while (out.px.size() % kBinLanes) {
        out.px.push_back(1e15f), out.py.push_back(1e15f), out.pz.push_back(1e15f);
        out.nx.push_back(0), out.ny.push_back(0), out.nz.push_back(1);
    }
}

} // namespace patina
