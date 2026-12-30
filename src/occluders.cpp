#include <patina/occluders.hpp>

#include "detail.hpp"

#include <numeric>

namespace patina {

using namespace detail;

void Occluders::add(const Mesh& mesh, const Pose& pose, const std::vector<PointCloud::Box>* clip) {
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Vec3 a = pose.point(mesh.vertices[mesh.indices[i]].position);
        const Vec3 b = pose.point(mesh.vertices[mesh.indices[i + 1]].position);
        const Vec3 c = pose.point(mesh.vertices[mesh.indices[i + 2]].position);
        if (clip) {
            bool meets = false;
            for (const PointCloud::Box& box : *clip)
                meets = meets || !(std::max({a.x, b.x, c.x}) < box.lo.x || std::min({a.x, b.x, c.x}) > box.hi.x ||
                                   std::max({a.y, b.y, c.y}) < box.lo.y || std::min({a.y, b.y, c.y}) > box.hi.y ||
                                   std::max({a.z, b.z, c.z}) < box.lo.z || std::min({a.z, b.z, c.z}) > box.hi.z);
            if (!meets)
                continue;
        }
        const Vec3 e1 = b - a, e2 = c - a;
        if (Length(Cross(e1, e2)) < 1e-14f)
            continue;
        m_tris.push_back({{a.x, a.y, a.z}, {e1.x, e1.y, e1.z}, {e2.x, e2.y, e2.z}});
    }
}

void Occluders::build() {
    m_nodes.clear();
    if (m_tris.empty())
        return;
    const size_t n = m_tris.size();
    std::vector<std::array<float, 3>> centre(n);
    std::vector<std::array<float, 6>> bounds(n); // lo, hi
    for (size_t i = 0; i < n; ++i) {
        const Tri& t = m_tris[i];
        for (int k = 0; k < 3; ++k) {
            const float p0 = t.a[k], p1 = t.a[k] + t.e1[k], p2 = t.a[k] + t.e2[k];
            bounds[i][k] = std::min({p0, p1, p2});
            bounds[i][k + 3] = std::max({p0, p1, p2});
            centre[i][k] = (bounds[i][k] + bounds[i][k + 3]) / 2;
        }
    }
    std::vector<uint32_t> order(n);
    std::iota(order.begin(), order.end(), 0u);

    // Top down, splitting each node's triangles at the median of their centres
    // along its longest side; a node's two children are side by side.
    struct Task {
        uint32_t node, begin, end;
    };
    std::vector<Task> stack;
    m_nodes.push_back({});
    stack.push_back({0, 0, static_cast<uint32_t>(n)});
    while (!stack.empty()) {
        const Task task = stack.back();
        stack.pop_back();
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        float clo[3] = {1e30f, 1e30f, 1e30f}, chi[3] = {-1e30f, -1e30f, -1e30f};
        for (uint32_t i = task.begin; i < task.end; ++i)
            for (int k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], bounds[order[i]][k]);
                hi[k] = std::max(hi[k], bounds[order[i]][k + 3]);
                clo[k] = std::min(clo[k], centre[order[i]][k]);
                chi[k] = std::max(chi[k], centre[order[i]][k]);
            }
        Node& node = m_nodes[task.node];
        for (int k = 0; k < 3; ++k) {
            node.lo[k] = lo[k];
            node.hi[k] = hi[k];
        }
        const uint32_t count = task.end - task.begin;
        const int axis = (chi[0] - clo[0] >= chi[1] - clo[1] && chi[0] - clo[0] >= chi[2] - clo[2]) ? 0
                         : chi[1] - clo[1] >= chi[2] - clo[2]                                     ? 1
                                                                                                  : 2;
        if (count <= 4 || chi[axis] - clo[axis] <= 0) {
            node.first = task.begin;
            node.count = count;
            continue;
        }
        const uint32_t mid = task.begin + count / 2;
        std::nth_element(order.begin() + task.begin, order.begin() + mid, order.begin() + task.end,
                         [&](uint32_t a, uint32_t b) {
                             return centre[a][axis] < centre[b][axis] || (centre[a][axis] == centre[b][axis] && a < b);
                         });
        const uint32_t left = static_cast<uint32_t>(m_nodes.size());
        m_nodes.push_back({});
        m_nodes.push_back({});
        m_nodes[task.node].first = left + 1;
        m_nodes[task.node].count = 0;
        stack.push_back({left + 1, mid, task.end});
        stack.push_back({left, task.begin, mid});
    }
    // the triangles in leaf order
    std::vector<Tri> sorted(n);
    for (size_t i = 0; i < n; ++i)
        sorted[i] = m_tris[order[i]];
    m_tris = std::move(sorted);
}

namespace detail::shared {
namespace {

struct Tree {
    const std::vector<Occluders::Node>& nodes;
    const std::vector<Occluders::Tri>& tris;
#include "gpu/shaders/tree.glsl"
};
inline Tree::BvhNode Tree::NodeAt(uint i) {
    const Occluders::Node& n = nodes[i];
    return {{n.lo[0], n.lo[1], n.lo[2]}, {n.hi[0], n.hi[1], n.hi[2]}, n.first, n.count};
}
inline Tree::BvhTri Tree::TriAt(uint i) {
    const Occluders::Tri& t = tris[i];
    return {{t.a[0], t.a[1], t.a[2]}, {t.e1[0], t.e1[1], t.e1[2]}, {t.e2[0], t.e2[1], t.e2[2]}};
}

} // namespace
} // namespace detail::shared

bool Occluders::hit(const Vec3& origin, const Vec3& direction, float near, float far) const {
    return !m_nodes.empty() && detail::shared::Tree{m_nodes, m_tris}.TraceTree(origin, direction, near, far, true) >= 0;
}

float Occluders::nearest(const Vec3& origin, const Vec3& direction, float near, float far) const {
    return m_nodes.empty() ? -1 : detail::shared::Tree{m_nodes, m_tris}.TraceTree(origin, direction, near, far, false);
}

} // namespace patina
