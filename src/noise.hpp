#pragma once

// Noise in 3D (scene space, metres), and the scattered chips: the patterns
// run on across faces and parts because they are looked up where the texel is
// on the solid, not where it is in the texture.

#include "detail.hpp"

#include <algorithm>

namespace patina::detail {

inline double Lattice(int64_t x, int64_t y, int64_t z, uint64_t seed) {
    const uint64_t h = Mix64(seed ^ Mix64(static_cast<uint64_t>(x) ^ Mix64(static_cast<uint64_t>(y) ^
                                                                           Mix64(static_cast<uint64_t>(z)))));
    return (h >> 11) * (1.0 / 9007199254740992.0);
}

// Value noise in 3D, 0..1, smooth between the integer lattice.
inline double Noise(Vec3 p, uint64_t seed) {
    const double fx = std::floor(p.x), fy = std::floor(p.y), fz = std::floor(p.z);
    const int64_t ix = static_cast<int64_t>(fx), iy = static_cast<int64_t>(fy), iz = static_cast<int64_t>(fz);
    auto s = [](double t) { return t * t * t * (t * (t * 6 - 15) + 10); };
    const double tx = s(p.x - fx), ty = s(p.y - fy), tz = s(p.z - fz);
    double c[2][2][2];
    for (int k = 0; k < 2; ++k)
        for (int j = 0; j < 2; ++j)
            for (int i = 0; i < 2; ++i)
                c[k][j][i] = Lattice(ix + i, iy + j, iz + k, seed);
    auto lerp = [](double a, double b, double t) { return a + (b - a) * t; };
    const double y0 = lerp(lerp(c[0][0][0], c[0][0][1], tx), lerp(c[0][1][0], c[0][1][1], tx), ty);
    const double y1 = lerp(lerp(c[1][0][0], c[1][0][1], tx), lerp(c[1][1][0], c[1][1][1], tx), ty);
    return lerp(y0, y1, tz);
}

// Octaves of it, the first at `frequency` cycles per metre. 0..1, mean 0.5.
// Octaves finer than the texels can hold (a wavelength under 2 texels: each
// texel would get an unrelated value, and a mask thresholded from them comes
// out in blocks) are faded to their mean, fully from 4 texels down. `texel`:
// metres per texel, divided by the axes' largest scale; 0 keeps every octave.
inline double Fbm(Vec3 p, double frequency, int octaves, uint64_t seed, double texel = 0) {
    double sum = 0, amp = 1, norm = 0;
    for (int o = 0; o < octaves; ++o) {
        // a turn between octaves keeps the lattice from lining up
        const Vec3 q = {p.x * 0.8 + p.z * 0.6, p.y, -p.x * 0.6 + p.z * 0.8};
        p = q;
        const double keep = texel > 0 ? std::clamp((1 / (frequency * texel) - 2) / 2, 0.0, 1.0) : 1.0;
        sum += amp * (keep > 0 ? keep * Noise(p * frequency, seed + o * 7919) + (1 - keep) * 0.5 : 0.5);
        norm += amp;
        amp *= 0.5;
        frequency *= 2.03;
    }
    return sum / norm;
}

// Scattered chips: in each cell of a 3D grid, with chance `density`, a chip
// of random size at a random point. How deep into the nearest chip p is, 0..1
// (and whether it is a big one, through to the metal, in `big`).
inline double Specks(Vec3 p, double cell, double density, uint64_t seed, double& big) {
    const int64_t cx = static_cast<int64_t>(std::floor(p.x / cell));
    const int64_t cy = static_cast<int64_t>(std::floor(p.y / cell));
    const int64_t cz = static_cast<int64_t>(std::floor(p.z / cell));
    double best = 0;
    big = 0;
    for (int64_t z = cz - 1; z <= cz + 1; ++z)
        for (int64_t y = cy - 1; y <= cy + 1; ++y)
            for (int64_t x = cx - 1; x <= cx + 1; ++x) {
                Rng r{Mix64(seed ^ Mix64(static_cast<uint64_t>(x) ^ Mix64(static_cast<uint64_t>(y) ^
                                                                           Mix64(static_cast<uint64_t>(z)))))};
                if (r.next() > density)
                    continue;
                const Vec3 c = {(x + r.next()) * cell, (y + r.next()) * cell, (z + r.next()) * cell};
                const double size = r.next();
                const double radius = cell * (0.06 + 0.3 * size * size * size);
                const double d = Length(p - c) / radius;
                const double v = 1 - Smooth(0.75, 1.0, d);
                if (v > best) {
                    best = v;
                    big = size > 0.7 ? 1 - Smooth(0.2, 0.6, d) : 0;
                }
            }
    return best;
}

// Layers laid one on another along z, about `thickness` each; `vary` 0 all the
// same, 1 from nearly nothing to twice that.
struct Layer {
    double index = 0;     // whole numbers up along z
    double up = 0;        // how far up it, 0 at its foot to 1 at its top
    double thickness = 0;
};
inline Layer LayerAt(double z, double thickness, double vary, uint64_t seed) {
    auto foot = [&](double i) {
        return (i + 0.98 * vary * (Lattice(static_cast<int64_t>(i), 0, 0, seed) - 0.5)) * thickness;
    };
    double i = std::floor(z / thickness);
    double a = foot(i), b = foot(i + 1);
    if (z < a)
        i -= 1, b = a, a = foot(i);
    else if (z >= b)
        i += 1, a = b, b = foot(i + 1);
    return {i, (z - a) / (b - a), b - a};
}

// Crystals grown until they meet (a Johnson-Mehl tessellation). One nucleus
// in each cell of a cubic grid `size` across, anywhere in it; each starts
// growing at a time of its own, 0 to `start` (in sizes), and grows outward at
// speed 1 (time is a distance, in metres). A point belongs to the crystal that
// reaches it first. With a shape, each crystal lies its own way round and
// grows at speeds `speed` (up to 1) along its three axes, as an ellipsoid
// (facet 0) or a box with flat faces (1). Stopped at a time T (time < T), the
// early crystals stand apart, each with its own faces, the first the largest;
// let go on, they fill the space. Bubbles, pores and pebbles are the same.
struct GrainShape {
    double start = 0;
    Vec3 speed{1, 1, 1};
    double facet = 0;
    bool turned = false;
};
struct Grain {
    double edge = 0;   // about how far the next grain is (half the time by which it was later), metres
    double time = 0;   // when it reached p
    double id = 0;     // the grain's own random number, 0..1
    Vec3 local;        // p from the nucleus, along the grain's own axes
};
inline Grain Grains(Vec3 p, double size, uint64_t seed, const GrainShape& shape) {
    const int64_t cx = static_cast<int64_t>(std::floor(p.x / size));
    const int64_t cy = static_cast<int64_t>(std::floor(p.y / size));
    const int64_t cz = static_cast<int64_t>(std::floor(p.z / size));
    Grain best;
    best.time = 1e30;
    double second = 1e30;
    // No axis grows faster than 1, so a grain can't be here before the straight way at 1 (a box's corners run ahead).
    const double soonest = 1 - 0.4227 * shape.facet;
    // how far p is from the cells beside its own, along an axis
    auto gap = [&](double x, int64_t c, int d) { return d < 0 ? x - c * size : d > 0 ? (c + 1) * size - x : 0.0; };
    // the point's own cell first, then outward: most of the far ones are passed over
    for (int ring = 0; ring <= 3; ++ring)
        for (int k = 0; k < 27; ++k) {
            const int dx = k % 3 - 1, dy = k / 3 % 3 - 1, dz = k / 9 - 1;
            if ((dx != 0) + (dy != 0) + (dz != 0) != ring)
                continue;
            const double gx = gap(p.x, cx, dx), gy = gap(p.y, cy, dy), gz = gap(p.z, cz, dz);
            if (second < 1e30 && (gx * gx + gy * gy + gz * gz) * soonest * soonest >= second * second)
                continue;
            const int64_t x = cx + dx, y = cy + dy, z = cz + dz;
            Rng r{Mix64(seed ^ Mix64(static_cast<uint64_t>(x) ^ Mix64(static_cast<uint64_t>(y) ^
                                                                       Mix64(static_cast<uint64_t>(z)))))};
            // (each draw its own statement: the same order on every compiler)
            const double nx = (x + r.next()) * size;
            const double ny = (y + r.next()) * size;
            const double nz = (z + r.next()) * size;
            const double begun = r.next() * shape.start * size;
            Vec3 l = {p.x - nx, p.y - ny, p.z - nz};
            const double straight = Length(l);
            if (begun + straight * soonest >= second)
                continue;
            const double id = r.next();
            double reach = straight;
            if (shape.turned) {
                // a random turn (Shoemake's quaternion)
                const double u = r.next();
                const double a = 6.283185307179586 * r.next();
                const double b = 6.283185307179586 * r.next();
                const double s = std::sqrt(1 - u), t = std::sqrt(u);
                const double qx = s * std::sin(a), qy = s * std::cos(a), qz = t * std::sin(b), qw = t * std::cos(b);
                const Vec3 v = l;
                l = {(1 - 2 * (qy * qy + qz * qz)) * v.x + 2 * (qx * qy - qz * qw) * v.y + 2 * (qx * qz + qy * qw) * v.z,
                     2 * (qx * qy + qz * qw) * v.x + (1 - 2 * (qx * qx + qz * qz)) * v.y + 2 * (qy * qz - qx * qw) * v.z,
                     2 * (qx * qz - qy * qw) * v.x + 2 * (qy * qz + qx * qw) * v.y + (1 - 2 * (qx * qx + qy * qy)) * v.z};
                const Vec3 e = {l.x / shape.speed.x, l.y / shape.speed.y, l.z / shape.speed.z};
                reach = Mix(Length(e), std::max({std::abs(e.x), std::abs(e.y), std::abs(e.z)}), shape.facet);
            }
            const double time = begun + reach;
            if (time < best.time) {
                second = best.time;
                best.time = time, best.id = id, best.local = l;
            } else if (time < second)
                second = time;
            }
    best.edge = 0.5 * (second - best.time);
    return best;
}

inline double ToSrgb(double c) {
    c = Clamp01(c);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1 / 2.4) - 0.055;
}

} // namespace patina::detail
