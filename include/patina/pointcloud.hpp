#pragma once

// Points over surfaces (scene space), hashed by cell for radius queries: a
// texel's neighbourhood on its own part (how convex it is) and on the parts
// round it (how enclosed it is).

#include "mesh.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace patina {

class PointCloud {
public:
    PointCloud(double cell)
      : m_cell(cell) { }
    struct Box {
        Vec3 lo, hi;
    };
    // Points spaced about `spacing` apart over the mesh's triangles; with
    // `clip`, only those inside one of the boxes. A triangle's points depend
    // only on it and the seed, so a part's neighbourhood is the same whatever
    // else is in the cloud (what lets a bake be cached).
    void add(const Mesh& mesh, const Pose& pose, double spacing, uint64_t seed, const std::vector<Box>* clip = nullptr);
    void build(); // after the last add
    size_t size() const { return m_pos.size(); }

    template <class F>
    void near(const Vec3& p, F&& visit) const;

    // A bucket of texels' neighbours at once: the points within `reach` of the box
    // [lo, hi], relative to `origin` (floats near it keep their precision), as
    // structure-of-arrays in cell order, padded to a multiple of kBinLanes with
    // points far away (which every reach leaves out).
    static constexpr size_t kBinLanes = 8;
    struct Bin {
        std::vector<float> px, py, pz, nx, ny, nz;
        size_t size() const { return px.size(); }
    };
    void gather(const Vec3& lo, const Vec3& hi, double reach, const Vec3& origin, Bin& out) const;

private:
    int64_t key(int64_t x, int64_t y, int64_t z) const { return (x * 73856093) ^ (y * 19349663) ^ (z * 83492791); }
    double m_cell;
    std::vector<std::array<float, 3>> m_pos, m_nrm;
    std::vector<uint32_t> m_order;
    std::vector<std::array<float, 3>> m_cellPos, m_cellNrm; // m_pos, m_nrm in m_order (gather reads them in order)
    std::unordered_map<int64_t, std::pair<uint32_t, uint32_t>> m_cells; // into m_order
    bool m_shared = false; // two cells share a hash key (their points then checked for their own cell)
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
                const auto it = m_cells.find(key(x, y, z));
                if (it == m_cells.end())
                    continue;
                for (uint32_t i = it->second.first; i < it->second.second; ++i) {
                    const uint32_t k = m_order[i];
                    visit(m_pos[k], m_nrm[k]);
                }
            }
}

} // namespace patina
