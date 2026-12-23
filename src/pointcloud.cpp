#include <patina/pointcloud.hpp>

#include "detail.hpp"

#include <numeric>

namespace patina {

using namespace detail;

void PointCloud::add(const Mesh& mesh, const Pose& pose, double spacing, uint64_t seed,
                     const std::vector<Box>* clip) {
    auto inside = [](const Box& b, const Vec3& p) {
        return p.x >= b.lo.x && p.x <= b.hi.x && p.y >= b.lo.y && p.y <= b.hi.y && p.z >= b.lo.z && p.z <= b.hi.z;
    };
    std::vector<const Box*> boxes;
    const double perArea = 1 / (spacing * spacing);
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Vertex& va = mesh.vertices[mesh.indices[i]];
        const Vertex& vb = mesh.vertices[mesh.indices[i + 1]];
        const Vertex& vc = mesh.vertices[mesh.indices[i + 2]];
        const Vec3 a = pose.point(va.position), b = pose.point(vb.position), c = pose.point(vc.position);
        if (clip) {
            // the boxes this triangle's bounds meet
            boxes.clear();
            for (const Box& box : *clip)
                if (!(std::max({a.x, b.x, c.x}) < box.lo.x || std::min({a.x, b.x, c.x}) > box.hi.x ||
                      std::max({a.y, b.y, c.y}) < box.lo.y || std::min({a.y, b.y, c.y}) > box.hi.y ||
                      std::max({a.z, b.z, c.z}) < box.lo.z || std::min({a.z, b.z, c.z}) > box.hi.z))
                    boxes.push_back(&box);
            if (boxes.empty())
                continue;
        }
        // each triangle's own points, whichever others are clipped away
        Rng rng{Mix64(seed ^ (uint64_t(i) * 0x9e3779b97f4a7c15ULL))};
        const double area = 0.5 * Length(Cross(b - a, c - a));
        const double expected = area * perArea;
        size_t count = static_cast<size_t>(expected);
        if (rng.next() < expected - count)
            ++count;
        const Vec3 na = pose.direction(va.normal), nb = pose.direction(vb.normal), nc = pose.direction(vc.normal);
        for (size_t k = 0; k < count; ++k) {
            double u = rng.next(), v = rng.next();
            if (u + v > 1) {
                u = 1 - u;
                v = 1 - v;
            }
            const Vec3 p = a + (b - a) * u + (c - a) * v;
            if (clip && std::none_of(boxes.begin(), boxes.end(), [&](const Box* box) { return inside(*box, p); }))
                continue;
            const Vec3 n = Normalised(na * (1 - u - v) + nb * u + nc * v);
            m_pos.push_back({static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)});
            m_nrm.push_back({static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z)});
        }
    }
}

void PointCloud::build() {
    std::vector<int64_t> keys(m_pos.size());
    for (size_t i = 0; i < m_pos.size(); ++i)
        keys[i] = key(static_cast<int64_t>(std::floor(m_pos[i][0] / m_cell)),
                      static_cast<int64_t>(std::floor(m_pos[i][1] / m_cell)),
                      static_cast<int64_t>(std::floor(m_pos[i][2] / m_cell)));
    m_order.resize(m_pos.size());
    std::iota(m_order.begin(), m_order.end(), 0u);
    // stable: a cell's points in the order they were added, whatever else is in the cloud
    std::stable_sort(m_order.begin(), m_order.end(), [&](uint32_t a, uint32_t b) { return keys[a] < keys[b]; });
    m_cells.clear();
    for (uint32_t i = 0; i < m_order.size();) {
        uint32_t j = i;
        while (j < m_order.size() && keys[m_order[j]] == keys[m_order[i]])
            ++j;
        m_cells[keys[m_order[i]]] = {i, j};
        i = j;
    }
    m_cellPos.resize(m_order.size());
    m_cellNrm.resize(m_order.size());
    for (size_t i = 0; i < m_order.size(); ++i)
        m_cellPos[i] = m_pos[m_order[i]], m_cellNrm[i] = m_nrm[m_order[i]];
    m_shared = false;
    for (const auto& [k, run] : m_cells) {
        const std::array<float, 3>& a = m_pos[m_order[run.first]];
        for (uint32_t i = run.first + 1; i < run.second && !m_shared; ++i) {
            const std::array<float, 3>& b = m_pos[m_order[i]];
            for (int c = 0; c < 3; ++c)
                if (std::floor(a[c] / m_cell) != std::floor(b[c] / m_cell))
                    m_shared = true;
        }
    }
}

void PointCloud::gather(const Vec3& lo, const Vec3& hi, double reach, const Vec3& origin, Bin& out) const {
    for (std::vector<float>* v : {&out.px, &out.py, &out.pz, &out.nx, &out.ny, &out.nz})
        v->clear();
    const double r2 = reach * reach;
    auto cell = [&](double v) { return static_cast<int64_t>(std::floor(v / m_cell)); };
    auto outside = [](double v, double a, double b) { return v < a ? a - v : v > b ? v - b : 0.0; };
    const int64_t x0 = cell(lo.x - reach), x1 = cell(hi.x + reach);
    const int64_t y0 = cell(lo.y - reach), y1 = cell(hi.y + reach);
    const int64_t z0 = cell(lo.z - reach), z1 = cell(hi.z + reach);
    for (int64_t z = z0; z <= z1; ++z)
        for (int64_t y = y0; y <= y1; ++y)
            for (int64_t x = x0; x <= x1; ++x) {
                const auto it = m_cells.find(key(x, y, z));
                if (it == m_cells.end())
                    continue;
                for (uint32_t i = it->second.first; i < it->second.second; ++i) {
                    const std::array<float, 3>& q = m_cellPos[i];
                    // (cells sharing a hash key share a run: each point is taken in its own cell, once)
                    if (m_shared && (cell(q[0]) != x || cell(q[1]) != y || cell(q[2]) != z))
                        continue;
                    const double dx = outside(q[0], lo.x, hi.x), dy = outside(q[1], lo.y, hi.y), dz = outside(q[2], lo.z, hi.z);
                    if (dx * dx + dy * dy + dz * dz > r2)
                        continue;
                    out.px.push_back(static_cast<float>(q[0] - origin.x));
                    out.py.push_back(static_cast<float>(q[1] - origin.y));
                    out.pz.push_back(static_cast<float>(q[2] - origin.z));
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
