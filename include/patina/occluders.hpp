#pragma once

// The triangles round the parts being baked (scene space), in a bounding
// volume hierarchy, for the rays the exposure generators cast: is anything in
// the way, within a reach, in this direction?

#include "mesh.hpp"
#include "pointcloud.hpp"

#include <cstdint>
#include <vector>

namespace patina {

class Occluders {
public:
    // The mesh's triangles; with `clip`, only those whose bounds meet one of the boxes.
    void add(const Mesh& mesh, const Pose& pose, const std::vector<PointCloud::Box>* clip = nullptr);
    void build(); // after the last add
    size_t size() const { return m_tris.size(); }

    // Whether a triangle lies along origin + t * direction (normalised) for
    // `near` < t < `far`, from either side.
    bool hit(const Vec3& origin, const Vec3& direction, double near, double far) const;
    // The distance to the nearest such triangle; negative if none.
    double nearest(const Vec3& origin, const Vec3& direction, double near, double far) const;

    struct Tri {
        float a[3], e1[3], e2[3]; // a corner and the edges from it
    };
    struct Node {
        float lo[3], hi[3];
        uint32_t first; // leaf: its first triangle; inner: its second child (the first is just before it)
        uint32_t count; // leaf: its triangles; 0: inner
    };
    // As built: for the shaders, where the device has no rays of its own.
    const std::vector<Tri>& triangles() const { return m_tris; }
    const std::vector<Node>& nodes() const { return m_nodes; }

private:
    template <bool kAny>
    float trace(const Vec3& origin, const Vec3& direction, double near, double far) const;
    std::vector<Tri> m_tris;
    std::vector<Node> m_nodes;
};

} // namespace patina
