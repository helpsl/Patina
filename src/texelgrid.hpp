#pragma once

// A part's texels hashed by where they lie on the solid (scene space): the
// one nearest a point, or all those round it.

#include "surface.hpp"

#include <algorithm>
#include <initializer_list>
#include <utility>
#include <vector>

namespace patina::detail {

// A texel within this (texels) of its face is on it: inside a triangle the
// distance is a rounding error, not 0.
constexpr float kInside = 1e-3f;

class TexelGrid {
public:
    // Only texels inside their faces: those in the gutter lie on the faces'
    // edges, where two faces' would be equally near.
    TexelGrid(const SurfaceMaps& s, float radius)
      : m_s(s), m_perCell(shared::PerCell(radius)) {
        std::vector<std::pair<int64_t, uint32_t>> keyed;
        for (size_t i = 0; i < s.chart.size(); ++i)
            if (s.chart[i] >= 0 && s.dist[i] < kInside) {
                const auto& p = s.position[i];
                keyed.push_back({key(cellOf(p[0]), cellOf(p[1]), cellOf(p[2])), static_cast<uint32_t>(i)});
            }
        ParallelSort(keyed);
        m_order.reserve(keyed.size());
        for (const auto& [k, i] : keyed)
            m_order.push_back(i);
        m_cells.build(keyed);
    }

    // The nearest texel within `radius` (<= the grid's) whose normal's cosine to
    // n is over `minCos`, the lowest number of those as near; -1 if none.
    int nearest(const Vec3& p, float radius, const Vec3& n, float minCos) const {
        int best = -1;
        float bestD = radius * radius;
        visit(p, [&](uint32_t i) {
            const Vec3 d = FromFloat(m_s.position[i]) - p;
            const float dd = Dot(d, d);
            if ((dd < bestD || (dd == bestD && best >= 0 && int(i) < best)) && Dot(FromFloat(m_s.normal[i]), n) > minCos) {
                bestD = dd;
                best = static_cast<int>(i);
            }
        });
        return best;
    }

    template <class F>
    void visit(const Vec3& p, F&& f) const {
        const int64_t cx = cellOf(p.x), cy = cellOf(p.y), cz = cellOf(p.z);
        for (int64_t z = cz - 1; z <= cz + 1; ++z)
            for (int64_t y = cy - 1; y <= cy + 1; ++y)
                for (int64_t x = cx - 1; x <= cx + 1; ++x) {
                    const auto [from, to] = m_cells.find(key(x, y, z));
                    for (uint32_t k = from; k < to; ++k) {
                        // (cells sharing a hash key share a run: each texel in its own cell, once)
                        const auto& q = m_s.position[m_order[k]];
                        if (cellOf(q[0]) == x && cellOf(q[1]) == y && cellOf(q[2]) == z)
                            f(m_order[k]);
                    }
                }
    }

private:
    int64_t cellOf(float v) const { return static_cast<int64_t>(std::floor(v * m_perCell)); }
    static int64_t key(int64_t x, int64_t y, int64_t z) { return (x * 73856093) ^ (y * 19349663) ^ (z * 83492791); }
    const SurfaceMaps& m_s;
    float m_perCell;
    std::vector<uint32_t> m_order;
    CellRuns m_cells;
};

// The gutter (the texels round each chart, outside its faces) takes the
// maps' values (up to 4) from the chart's texels next to it, a ring at a time.
inline void FillGutter(const SurfaceMaps& surface, std::initializer_list<std::vector<float>*> list) {
    const std::vector<std::vector<float>*> maps(list);
    const uint32_t W = surface.width, H = surface.height;
    const size_t N = size_t(W) * H;
    std::vector<uint8_t> set(N);
    for (size_t i = 0; i < N; ++i)
        set[i] = surface.chart[i] >= 0 && surface.dist[i] < kInside;
    for (int ring = 0; ring < kGutter + 1; ++ring) {
        // (a row at a time: a texel reads only those set before this ring)
        std::vector<std::vector<size_t>> now(H);
        ParallelRows(H, [&](uint32_t y) {
            for (uint32_t x = 0; x < W; ++x) {
                const size_t i = size_t(y) * W + x;
                if (set[i] || surface.chart[i] < 0)
                    continue;
                float sum[4] = {0, 0, 0, 0};
                int n = 0;
                auto take = [&](size_t j) {
                    if (set[j] == 1 && surface.chart[j] == surface.chart[i]) {
                        for (size_t k = 0; k < maps.size(); ++k)
                            sum[k] += (*maps[k])[j];
                        ++n;
                    }
                };
                if (x > 0) take(i - 1);
                if (x + 1 < W) take(i + 1);
                if (y > 0) take(i - W);
                if (y + 1 < H) take(i + W);
                if (n) {
                    for (size_t k = 0; k < maps.size(); ++k)
                        (*maps[k])[i] = sum[k] / float(n);
                    now[y].push_back(i);
                }
            }
        });
        for (const std::vector<size_t>& row : now)
            for (size_t i : row)
                set[i] = 1;
    }
}

} // namespace patina::detail
