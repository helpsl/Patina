#pragma once

// A part's texels hashed by where they lie on the solid (scene space): the
// one nearest a point, or all those round it.

#include "surface.hpp"

#include <algorithm>
#include <initializer_list>
#include <unordered_map>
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
    TexelGrid(const SurfaceMaps& s, double cell)
      : m_s(s), m_cell(cell) {
        std::vector<std::pair<int64_t, uint32_t>> keyed;
        for (size_t i = 0; i < s.chart.size(); ++i)
            if (s.chart[i] >= 0 && s.dist[i] < kInside) {
                const auto& p = s.position[i];
                keyed.push_back({key(cellOf(p[0]), cellOf(p[1]), cellOf(p[2])), static_cast<uint32_t>(i)});
            }
        std::sort(keyed.begin(), keyed.end());
        m_order.reserve(keyed.size());
        for (size_t i = 0; i < keyed.size();) {
            size_t j = i;
            while (j < keyed.size() && keyed[j].first == keyed[i].first)
                m_order.push_back(keyed[j++].second);
            m_cells[keyed[i].first] = {static_cast<uint32_t>(i), static_cast<uint32_t>(j)};
            i = j;
        }
    }

    // The nearest texel within `radius` (<= the cell) whose normal's cosine to
    // n is over `minCos` (by default not the far side of a thin wall); -1 if none.
    int64_t nearest(const Vec3& p, double radius, const Vec3& n, double minCos = -0.3) const {
        int64_t best = -1;
        double bestD = radius * radius;
        visit(p, [&](uint32_t i) {
            const Vec3 d = FromFloat(m_s.position[i]) - p;
            const double dd = Dot(d, d);
            if (dd < bestD && Dot(FromFloat(m_s.normal[i]), n) > minCos) {
                bestD = dd;
                best = i;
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
                    const auto it = m_cells.find(key(x, y, z));
                    if (it != m_cells.end())
                        for (uint32_t k = it->second.first; k < it->second.second; ++k)
                            f(m_order[k]);
                }
    }

private:
    int64_t cellOf(double v) const { return static_cast<int64_t>(std::floor(v / m_cell)); }
    static int64_t key(int64_t x, int64_t y, int64_t z) { return (x * 73856093) ^ (y * 19349663) ^ (z * 83492791); }
    const SurfaceMaps& m_s;
    double m_cell;
    std::vector<uint32_t> m_order;
    std::unordered_map<int64_t, std::pair<uint32_t, uint32_t>> m_cells;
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
        std::vector<size_t> now;
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) {
                const size_t i = size_t(y) * W + x;
                if (set[i] || surface.chart[i] < 0)
                    continue;
                double sum[4] = {0, 0, 0, 0};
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
                        (*maps[k])[i] = static_cast<float>(sum[k] / n);
                    now.push_back(i);
                }
            }
        for (size_t i : now)
            set[i] = 1;
    }
}

} // namespace patina::detail
