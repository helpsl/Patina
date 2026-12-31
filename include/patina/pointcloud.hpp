#pragma once

// Points over surfaces (scene space), hashed by cell for radius queries: a
// texel's neighbourhood on its own part (how convex it is) and on the parts
// round it (how enclosed it is).

#include "mesh.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace patina {

// Which points each cell holds: a run of them, by the cell's hash key. An open table, filled once.
class CellRuns {
public:
    // From, to. (Not two of 32 bits: MSVC 19.52 returns those in one register and indexes with all of it.)
    using Run = std::pair<size_t, size_t>;
    // `sorted`: (key, point) in order. A run is into that order.
    void build(const std::vector<std::pair<int64_t, uint32_t>>& sorted) {
        m_runs.clear();
        for (size_t i = 0; i < sorted.size(); ++i)
            if (i == 0 || sorted[i].first != sorted[i - 1].first)
                m_runs.push_back({sorted[i].first, {i, i}});
        for (size_t r = 0; r < m_runs.size(); ++r)
            m_runs[r].second.second = r + 1 < m_runs.size() ? m_runs[r + 1].second.first : sorted.size();
        size_t size = 16;
        while (size < m_runs.size() * 2)
            size *= 2;
        m_table.assign(size, 0);
        for (uint32_t r = 0; r < m_runs.size(); ++r) {
            size_t s = slot(m_runs[r].first);
            while (m_table[s])
                s = (s + 1) & (size - 1);
            m_table[s] = r + 1;
        }
    }
    // The key's run (empty if it has none).
    Run find(int64_t key) const {
        if (m_table.empty())
            return {0, 0};
        for (size_t s = slot(key); m_table[s]; s = (s + 1) & (m_table.size() - 1))
            if (m_runs[m_table[s] - 1].first == key)
                return m_runs[m_table[s] - 1].second;
        return {0, 0};
    }
    const std::vector<std::pair<int64_t, Run>>& runs() const { return m_runs; }

private:
    size_t slot(int64_t key) const {
        const uint64_t h = static_cast<uint64_t>(key) * 0x9e3779b97f4a7c15ULL;
        return static_cast<size_t>(h ^ (h >> 32)) & (m_table.size() - 1);
    }
    std::vector<std::pair<int64_t, Run>> m_runs;
    std::vector<uint32_t> m_table;   // a run's number and 1; 0: free
};

class PointCloud {
public:
    PointCloud(float cell)
      : m_cell(cell) { }
    struct Box {
        Vec3 lo, hi;
    };
    // Points spaced about `spacing` apart over the mesh's triangles; with
    // `clip`, only those inside one of the boxes. A triangle's points depend
    // only on it and the seed, so a part's neighbourhood is the same whatever
    // else is in the cloud (what lets a bake be cached).
    void add(const Mesh& mesh, const Pose& pose, float spacing, uint64_t seed, const std::vector<Box>* clip = nullptr);
    void build(); // after the last add
    size_t size() const { return m_pos.size(); }
    // As added, whether built or not.
    const std::vector<std::array<float, 3>>& positions() const { return m_pos; }
    const std::vector<std::array<float, 3>>& normals() const { return m_nrm; }

    template <class F>
    void near(const Vec3& p, F&& visit) const;

    // A bucket of texels' neighbours at once: the points within `reach` of the box
    // [lo, hi], as structure-of-arrays in cell order, padded to a multiple of kBinLanes with
    // points far away (which every reach leaves out).
    static constexpr size_t kBinLanes = 8;
    struct Bin {
        std::vector<float> px, py, pz, nx, ny, nz;
        size_t size() const { return px.size(); }
    };
    void gather(const Vec3& lo, const Vec3& hi, float reach, Bin& out) const;

private:
    int64_t key(int64_t x, int64_t y, int64_t z) const { return (x * 73856093) ^ (y * 19349663) ^ (z * 83492791); }
    float m_cell;
    std::vector<std::array<float, 3>> m_pos, m_nrm;
    std::vector<uint32_t> m_order;
    std::vector<std::array<float, 3>> m_cellPos, m_cellNrm; // m_pos, m_nrm in m_order (gather reads them in order)
    CellRuns m_cells; // into m_order
};

// Calls visit(position, normal) for the points in the 27 cells round p (so
// every point within one cell of it, and some further).
template <class F>
void PointCloud::near(const Vec3& p, F&& visit) const {
    const int64_t cx = static_cast<int64_t>(std::floor(p.x / m_cell));
    const int64_t cy = static_cast<int64_t>(std::floor(p.y / m_cell));
    const int64_t cz = static_cast<int64_t>(std::floor(p.z / m_cell));
    for (int64_t z = cz - 1; z <= cz + 1; ++z)
        for (int64_t y = cy - 1; y <= cy + 1; ++y)
            for (int64_t x = cx - 1; x <= cx + 1; ++x) {
                const auto [from, to] = m_cells.find(key(x, y, z));
                for (size_t i = from; i < to; ++i) {
                    const uint32_t k = m_order[i];
                    const std::array<float, 3>& q = m_pos[k];
                    // (cells sharing a hash key share a run: each point in its own cell, once)
                    if (std::floor(q[0] / m_cell) == x && std::floor(q[1] / m_cell) == y && std::floor(q[2] / m_cell) == z)
                        visit(q, m_nrm[k]);
                }
            }
}

} // namespace patina
