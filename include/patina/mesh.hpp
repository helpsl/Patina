#pragma once

// What Patina works on and gives back: a triangle mesh split into faces (the
// solid's faces, each with UVs measuring distance over it), where it sits in
// the scene, and 8-bit RGBA images.

#include <cstdint>
#include <vector>

namespace patina {

struct Vec3 {
    double x = 0, y = 0, z = 0;
};

// A mesh's local frame (its own units) to the scene's (metres):
// p' = R (s p) + t, with a uniform scale s.
struct Pose {
    double r[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    double scale = 1;
    Vec3 t;

    Vec3 point(const float p[3]) const;
    Vec3 direction(const float n[3]) const; // normalised
    Pose operator*(const Pose& child) const;
};

struct Vertex {
    float position[3] = {0, 0, 0};
    float normal[3] = {0, 0, 1};
    float uv[2] = {0, 0}; // distance over its face, in the mesh's units (until an atlas lays them out)
};

// One face of the solid: its triangles are indices[firstIndex, firstIndex + indexCount).
struct Face {
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
};

struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices; // triangle list, counter-clockwise seen from outside
    std::vector<Face> faces;
};

// 8 bits a channel, RGBA, rows top to bottom.
struct Image {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;
};

} // namespace patina
