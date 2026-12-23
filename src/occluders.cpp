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
        if (Length(Cross(e1, e2)) < 1e-14)
            continue;
        m_tris.push_back({{float(a.x), float(a.y), float(a.z)},
                          {float(e1.x), float(e1.y), float(e1.z)},
                          {float(e2.x), float(e2.y), float(e2.z)}});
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

bool Occluders::hit(const Vec3& origin, const Vec3& direction, double near, double far) const {
    return trace<true>(origin, direction, near, far) >= 0;
}

double Occluders::nearest(const Vec3& origin, const Vec3& direction, double near, double far) const {
    return trace<false>(origin, direction, near, far);
}

// kAny: the first triangle found; else the nearest. Its distance, or -1.
template <bool kAny>
float Occluders::trace(const Vec3& origin, const Vec3& direction, double near, double far) const {
    if (m_nodes.empty())
        return -1;
    const float o[3] = {float(origin.x), float(origin.y), float(origin.z)};
    const float d[3] = {float(direction.x), float(direction.y), float(direction.z)};
    float inv[3];
    for (int k = 0; k < 3; ++k)
        inv[k] = d[k] != 0 ? 1 / d[k] : (std::signbit(d[k]) ? -1e30f : 1e30f);
    const float tNear = float(near);
    float tFar = float(far), found = -1;
    auto box = [&](const Node& nd) {
        float t0 = tNear, t1 = tFar;
        for (int k = 0; k < 3; ++k) {
            float a = (nd.lo[k] - o[k]) * inv[k], b = (nd.hi[k] - o[k]) * inv[k];
            if (a > b)
                std::swap(a, b);
            t0 = std::max(t0, a);
            t1 = std::min(t1, b);
        }
        return t0 <= t1;
    };
    uint32_t stack[64];
    int top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const Node& nd = m_nodes[stack[--top]];
        if (!box(nd))
            continue;
        if (nd.count == 0) {
            if (top + 2 > 64)
                return kAny ? tNear : found; // deeper than any balanced tree of these
            stack[top++] = nd.first;     // the second child
            stack[top++] = nd.first - 1; // the first
            continue;
        }
        for (uint32_t i = nd.first; i < nd.first + nd.count; ++i) {
            // Moller-Trumbore
            const Tri& t = m_tris[i];
            const float p[3] = {d[1] * t.e2[2] - d[2] * t.e2[1], d[2] * t.e2[0] - d[0] * t.e2[2],
                                d[0] * t.e2[1] - d[1] * t.e2[0]};
            const float det = t.e1[0] * p[0] + t.e1[1] * p[1] + t.e1[2] * p[2];
            if (std::abs(det) < 1e-20f)
                continue;
            const float invDet = 1 / det;
            const float s[3] = {o[0] - t.a[0], o[1] - t.a[1], o[2] - t.a[2]};
            const float u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) * invDet;
            if (u < 0 || u > 1)
                continue;
            const float q[3] = {s[1] * t.e1[2] - s[2] * t.e1[1], s[2] * t.e1[0] - s[0] * t.e1[2],
                                s[0] * t.e1[1] - s[1] * t.e1[0]};
            const float v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) * invDet;
            if (v < 0 || u + v > 1)
                continue;
            const float tt = (t.e2[0] * q[0] + t.e2[1] * q[1] + t.e2[2] * q[2]) * invDet;
            if (tt > tNear && tt < tFar) {
                if (kAny)
                    return tt;
                found = tFar = tt;
            }
        }
    }
    return found;
}

} // namespace patina
