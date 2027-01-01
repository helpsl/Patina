#pragma once

// A part's texels hashed by where they lie on the solid (scene space): the
// one nearest a point, or all those round it.

#include "surface.hpp"

#include <algorithm>
#include <utility>
#include <vector>

namespace patina::detail {

using shared::kInside;
static_assert(shared::kGutter == kGutter);

namespace shared {

// What the shared texts ask of a surface's texels.
struct SurfaceHooks {
    const SurfaceMaps& surface;

    uint AtlasWidth() const { return surface.width; }
    uint AtlasHeight() const { return surface.height; }
    float TexelSize() const { return surface.texel; }
    uint TilePixels() const { return surface.tile.pixels; }
    uint TileMargin() const { return surface.tile.margin; }
    uint TileImages() const { return surface.tile.images; }
    int ChartOf(uint i) const { return surface.chart[i]; }
    bool InsideFace(uint i) const { return surface.chart[i] >= 0 && surface.dist[i] < kInside; }
    vec3 PositionOf(uint i) const { return FromFloat(surface.position[i]); }
    vec3 NormalOf(uint i) const { return FromFloat(surface.normal[i]); }
};

struct Gutter : SurfaceHooks {
    const std::vector<uint8_t>& set;
    const std::vector<float>& first;
    const std::vector<float>* second;

    uint SetAt(uint i) const { return set[i]; }
    vec2 ValuesAt(uint i) const { return {first[i], second ? (*second)[i] : 0.0f}; }
#include "gpu/shaders/gutter.glsl"
};

} // namespace shared

class TexelGrid {
public:
    // Only texels inside their faces: those in the gutter lie on the faces'
    // edges, where two faces' would be equally near.
    TexelGrid(const SurfaceMaps& s, float radius)
      : TexelGrid(s.position, s.normal, radius, [&](size_t i) { return s.chart[i] >= 0 && s.dist[i] < kInside; }) { }
    // Points of any kind by the same cells: those that `counts` takes.
    template <class F>
    TexelGrid(const std::vector<std::array<float, 3>>& position, const std::vector<std::array<float, 3>>& normal, float radius, F&& counts)
      : m_position(position), m_normal(normal), m_radius(radius), m_perCell(shared::PerCell(radius)) {
        std::vector<std::pair<int64_t, uint32_t>> keyed;
        for (size_t i = 0; i < position.size(); ++i)
            if (counts(i))
                keyed.push_back({key(shared::CellOf(FromFloat(position[i]), m_perCell)), static_cast<uint32_t>(i)});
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
            const Vec3 d = FromFloat(m_position[i]) - p;
            const float dd = Dot(d, d);
            if ((dd < bestD || (dd == bestD && best >= 0 && int(i) < best)) && Dot(FromFloat(m_normal[i]), n) > minCos) {
                bestD = dd;
                best = static_cast<int>(i);
            }
        });
        return best;
    }

    template <class F>
    void visit(const Vec3& p, F&& f) const {
        const shared::ivec3 cell = shared::CellOf(p, m_perCell);
        for (int z = -1; z <= 1; ++z)
            for (int y = -1; y <= 1; ++y)
                for (int x = -1; x <= 1; ++x) {
                    const shared::ivec3 here = cell + shared::ivec3(x, y, z);
                    const auto [from, to] = run(here);
                    // (cells sharing a hash key share a run: each texel in its own cell, once)
                    for (size_t k = from; k < to; ++k)
                        if (shared::CellOf(FromFloat(m_position[m_order[k]]), m_perCell) == here)
                            f(m_order[k]);
                }
    }

    // The texels that may lie in a cell: texel(from) up to texel(to).
    CellRuns::Run run(shared::ivec3 cell) const { return m_cells.find(key(cell)); }
    uint32_t texel(size_t k) const { return m_order[k]; }
    Vec3 position(uint32_t i) const { return FromFloat(m_position[i]); }
    Vec3 normal(uint32_t i) const { return FromFloat(m_normal[i]); }
    float radius() const { return m_radius; }
    float perCell() const { return m_perCell; }

private:
    static int64_t key(shared::ivec3 c) { return (int64_t(c.x) * 73856093) ^ (int64_t(c.y) * 19349663) ^ (int64_t(c.z) * 83492791); }
    const std::vector<std::array<float, 3>>&m_position, &m_normal;
    float m_radius, m_perCell;
    std::vector<uint32_t> m_order;
    CellRuns m_cells;
};

// The gutter (the texels round each chart, outside its faces) takes the
// maps' values (one's, or two's) from the chart's texels next to it, a ring at a time.
inline void FillGutter(const SurfaceMaps& surface, std::vector<float>& first, std::vector<float>* second = nullptr) {
    const uint32_t W = surface.width, H = surface.height;
    const size_t N = size_t(W) * H;
    std::vector<uint8_t> set(N);   // (the ring that set each and 1; 0: none yet)
    shared::Gutter gutter{{surface}, set, first, second};
    for (size_t i = 0; i < N; ++i)
        set[i] = gutter.InsideFace(static_cast<uint32_t>(i));
    for (uint32_t ring = 1; ring <= kGutter + 1; ++ring) {
        // (a row at a time: a texel reads only those set before this ring)
        std::vector<std::vector<size_t>> now(H);
        ParallelRows(H, [&](uint32_t y) {
            for (uint32_t x = 0; x < W; ++x) {
                const uint32_t i = y * W + x;
                if (set[i] || surface.chart[i] < 0)
                    continue;
                const Vec3 v = gutter.FromBeside(i, {x, y}, ring);
                if (v.z > 0) {
                    first[i] = v.x;
                    if (second)
                        (*second)[i] = v.y;
                    now[y].push_back(i);
                }
            }
        });
        for (const std::vector<size_t>& row : now)
            for (size_t i : row)
                set[i] = static_cast<uint8_t>(ring + 1);
    }
}

} // namespace patina::detail
