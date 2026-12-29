#include <patina/mesh.hpp>

#include "detail.hpp"

namespace patina {

using namespace detail;

namespace {

Vec3 Row(const Pose& p, int i) { return {p.r[i][0], p.r[i][1], p.r[i][2]}; }

} // namespace

Vec3 Pose::point(const float p[3]) const {
    return shared::PosePoint(Row(*this, 0), Row(*this, 1), Row(*this, 2), scale, t, {p[0], p[1], p[2]});
}

Vec3 Pose::direction(const float n[3]) const {
    return Normalised(shared::Turn(Row(*this, 0), Row(*this, 1), Row(*this, 2), {n[0], n[1], n[2]}));
}

Pose Pose::operator*(const Pose& c) const {
    Pose out;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            out.r[i][j] = r[i][0] * c.r[0][j] + r[i][1] * c.r[1][j] + r[i][2] * c.r[2][j];
    out.scale = scale * c.scale;
    const float at[3] = {c.t.x, c.t.y, c.t.z};
    out.t = point(at);
    return out;
}

} // namespace patina
