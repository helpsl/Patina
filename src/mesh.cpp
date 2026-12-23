#include <patina/mesh.hpp>

#include "detail.hpp"

namespace patina {

using namespace detail;

Vec3 Pose::point(const float p[3]) const {
    const double x = p[0] * scale, y = p[1] * scale, z = p[2] * scale;
    return {r[0][0] * x + r[0][1] * y + r[0][2] * z + t.x, r[1][0] * x + r[1][1] * y + r[1][2] * z + t.y,
            r[2][0] * x + r[2][1] * y + r[2][2] * z + t.z};
}

Vec3 Pose::direction(const float n[3]) const {
    return Normalised({r[0][0] * n[0] + r[0][1] * n[1] + r[0][2] * n[2], r[1][0] * n[0] + r[1][1] * n[1] + r[1][2] * n[2],
                       r[2][0] * n[0] + r[2][1] * n[1] + r[2][2] * n[2]});
}

Pose Pose::operator*(const Pose& c) const {
    Pose out;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            out.r[i][j] = r[i][0] * c.r[0][j] + r[i][1] * c.r[1][j] + r[i][2] * c.r[2][j];
    out.scale = scale * c.scale;
    const double x = c.t.x * scale, y = c.t.y * scale, z = c.t.z * scale;
    out.t = {r[0][0] * x + r[0][1] * y + r[0][2] * z + t.x, r[1][0] * x + r[1][1] * y + r[1][2] * z + t.y,
             r[2][0] * x + r[2][1] * y + r[2][2] * z + t.z};
    return out;
}

} // namespace patina
