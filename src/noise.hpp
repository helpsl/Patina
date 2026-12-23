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

inline double ToSrgb(double c) {
    c = Clamp01(c);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1 / 2.4) - 0.055;
}

} // namespace patina::detail
