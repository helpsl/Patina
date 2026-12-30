#pragma once

// A part as patina.h describes it, checked and in the library's own types, for its key and its bake.

#include <patina/bake.hpp>
#include <patina/patina.h>

#include <array>

namespace patina::detail {

using Box = PointCloud::Box;

// Throws for what neither a key nor a bake can be made of. (The mesh: ToMesh.)
void CheckPart(const PatinaPartDesc& part);

Mesh ToMesh(const PatinaMeshDesc& given);
Vec3 ToVec(const double* v);
Pose ToPose(const PatinaPose& given);

// The directions of up, rain and sun, one after another; all straight up if the part has none.
const double* WeatherDirections(const PatinaPartDesc& part);

Box BoundsOf(const Mesh& mesh, const Pose& pose);
Box Grow(const Box& box, float by);

// Turns places and directions into the part's own frame (p = R (s q) + t: a point's R^T (p - t), a direction's R^T d).
// Rounded (1e-7 m, 1e-9), so copies placed alike key and bake alike. In double, as the host gives them, so it is as exact
// far from the origin as near it.
class PartFrame {
public:
    using Three = std::array<double, 3>;

    explicit PartFrame(const PatinaPose& pose);
    Three direction(const double* d) const;   // normalised
    Three point(const double* p) const;
    std::array<double, 9> turn() const;       // R^T, row-major

private:
    double m_turn[9];
    double m_origin[3];
};

} // namespace patina::detail
