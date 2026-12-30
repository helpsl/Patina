#include "part_desc.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>

namespace patina::detail {

namespace {

bool Finite(const double* v, int n) {
    return std::all_of(v, v + n, [](double x) { return std::isfinite(x); });
}

double Rounded(double v, double step) {
    const double r = std::nearbyint(v / step) * step;
    return r == 0 ? 0.0 : r;   // (+0, not -0)
}

} // namespace

void CheckPart(const PatinaPartDesc& part) {
    if (!part.smart)
        throw std::runtime_error("no smart block");
    if (part.mode < PATINA_POSED || part.mode > PATINA_SPLIT)
        throw std::runtime_error("unknown bake mode " + std::to_string(part.mode));
    const PatinaPose& pose = part.pose;
    if (!Finite(pose.rotation, 9) || !Finite(pose.translation, 3) || !std::isfinite(pose.scale) || !(pose.scale > 0))
        throw std::runtime_error("a pose needs numbers, its scale over 0");
    if (part.contactCount && !part.contacts)
        throw std::runtime_error("contacts counted but not given");
    for (uint32_t i = 0; i < part.contactCount; ++i) {
        const PatinaContact& contact = part.contacts[i];
        if (!Finite(contact.centre, 3) || !std::isfinite(contact.radius) || !std::isfinite(contact.strength))
            throw std::runtime_error("a contact that is not numbers");
    }
    if ((part.focus && !Finite(part.focus, 3)) || (part.weathering && !Finite(part.weathering, 9)))
        throw std::runtime_error("a focus or weathering that is not numbers");
}

Mesh ToMesh(const PatinaMeshDesc& given) {
    if (!given.positions || !given.indices || !given.indexCount || given.indexCount % 3 != 0)
        throw std::runtime_error("a mesh needs positions and a triangle list");
    if (!given.faces || !given.faceCount)
        throw std::runtime_error("a mesh needs its faces");
    if (!std::all_of(given.positions, given.positions + 3 * size_t(given.vertexCount), [](float x) { return std::isfinite(x); }))
        throw std::runtime_error("a mesh with a position that is not a number");
    Mesh mesh;
    mesh.vertices.resize(given.vertexCount);
    for (uint32_t i = 0; i < given.vertexCount; ++i) {
        Vertex& v = mesh.vertices[i];
        std::memcpy(v.position, given.positions + 3 * i, sizeof v.position);
        if (given.normals)
            std::memcpy(v.normal, given.normals + 3 * i, sizeof v.normal);
        if (given.uvs)
            std::memcpy(v.uv, given.uvs + 2 * i, sizeof v.uv);
    }
    mesh.indices.assign(given.indices, given.indices + given.indexCount);
    for (uint32_t index : mesh.indices)
        if (index >= given.vertexCount)
            throw std::runtime_error("an index past the vertices");
    for (uint32_t f = 0; f < given.faceCount; ++f) {
        const uint32_t first = given.faces[2 * f], count = given.faces[2 * f + 1];
        if (first > given.indexCount || count > given.indexCount - first)
            throw std::runtime_error("a face past the indices");
        mesh.faces.push_back({first, count});
    }
    return mesh;
}

Vec3 ToVec(const double* v) { return {float(v[0]), float(v[1]), float(v[2])}; }

Pose ToPose(const PatinaPose& given) {
    Pose pose;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            pose.r[r][c] = float(given.rotation[3 * r + c]);
    pose.scale = float(given.scale);
    pose.t = ToVec(given.translation);
    return pose;
}

const double* WeatherDirections(const PatinaPartDesc& part) {
    static const double kAllUp[9] = {0, 1, 0, 0, 1, 0, 0, 1, 0};
    return part.weathering ? part.weathering : kAllUp;
}

Box BoundsOf(const Mesh& mesh, const Pose& pose) {
    Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    for (const Vertex& v : mesh.vertices) {
        const Vec3 p = pose.point(v.position);
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    return {lo, hi};
}

Box Grow(const Box& box, float by) {
    return {{box.lo.x - by, box.lo.y - by, box.lo.z - by}, {box.hi.x + by, box.hi.y + by, box.hi.z + by}};
}

PartFrame::PartFrame(const PatinaPose& pose) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            m_turn[3 * r + c] = pose.rotation[3 * c + r];
    for (int k = 0; k < 3; ++k)
        m_origin[k] = pose.translation[k];
}

PartFrame::Three PartFrame::direction(const double* d) const {
    const double* rt = m_turn;
    const Three v = {rt[0] * d[0] + rt[1] * d[1] + rt[2] * d[2], rt[3] * d[0] + rt[4] * d[1] + rt[5] * d[2],
                     rt[6] * d[0] + rt[7] * d[1] + rt[8] * d[2]};
    const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    return l > 0 ? Three{Rounded(v[0] / l, 1e-9), Rounded(v[1] / l, 1e-9), Rounded(v[2] / l, 1e-9)} : Three{0, 0, 1};
}

PartFrame::Three PartFrame::point(const double* p) const {
    const double* rt = m_turn;
    const double d[3] = {p[0] - m_origin[0], p[1] - m_origin[1], p[2] - m_origin[2]};
    return {Rounded(rt[0] * d[0] + rt[1] * d[1] + rt[2] * d[2], 1e-7), Rounded(rt[3] * d[0] + rt[4] * d[1] + rt[5] * d[2], 1e-7),
            Rounded(rt[6] * d[0] + rt[7] * d[1] + rt[8] * d[2], 1e-7)};
}

std::array<double, 9> PartFrame::turn() const {
    std::array<double, 9> out;
    for (int i = 0; i < 9; ++i)
        out[i] = Rounded(m_turn[i], 1e-9);
    return out;
}

} // namespace patina::detail
