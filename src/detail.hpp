#pragma once

// Helpers shared by Patina's sources: vector arithmetic, smoothing, the hash
// under the noise and the samplers, and rows spread over threads.

#include <patina/mesh.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

namespace patina::detail {

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline double Length(Vec3 a) { return std::sqrt(Dot(a, a)); }
inline Vec3 Normalised(Vec3 a) {
    const double l = Length(a);
    return l > 0 ? a * (1 / l) : Vec3{0, 0, 1};
}
inline Vec3 FromFloat(const std::array<float, 3>& a) { return {a[0], a[1], a[2]}; }

inline double Clamp01(double x) { return std::min(1.0, std::max(0.0, x)); }
inline double Smooth(double e0, double e1, double x) {
    const double t = Clamp01((x - e0) / (e1 - e0));
    return t * t * (3 - 2 * t);
}
inline double Mix(double a, double b, double t) { return a + (b - a) * t; }

// splitmix64: the hash under the noise and the samplers.
inline uint64_t Mix64(uint64_t z) {
    z += 0x9e3779b97f4a7c15ULL;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}
struct Rng {
    uint64_t state;
    double next() { return (Mix64(state++) >> 11) * (1.0 / 9007199254740992.0); }
    double gauss() {
        const double u = std::max(1e-12, next()), v = next();
        return std::sqrt(-2 * std::log(u)) * std::cos(6.283185307179586 * v);
    }
};

// Closest point to c on the triangle (a, b, c2) in 2D, as barycentric weights.
inline void ClosestBarycentric(const double p[2], const double a[2], const double b[2], const double c[2], double w[3]) {
    // Real-Time Collision Detection, 5.1.5, in 2D.
    const double ab[2] = {b[0] - a[0], b[1] - a[1]}, ac[2] = {c[0] - a[0], c[1] - a[1]};
    const double ap[2] = {p[0] - a[0], p[1] - a[1]};
    const double d1 = ab[0] * ap[0] + ab[1] * ap[1], d2 = ac[0] * ap[0] + ac[1] * ap[1];
    if (d1 <= 0 && d2 <= 0) { w[0] = 1; w[1] = 0; w[2] = 0; return; }
    const double bp[2] = {p[0] - b[0], p[1] - b[1]};
    const double d3 = ab[0] * bp[0] + ab[1] * bp[1], d4 = ac[0] * bp[0] + ac[1] * bp[1];
    if (d3 >= 0 && d4 <= d3) { w[0] = 0; w[1] = 1; w[2] = 0; return; }
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        const double v = d1 / (d1 - d3);
        w[0] = 1 - v; w[1] = v; w[2] = 0;
        return;
    }
    const double cp[2] = {p[0] - c[0], p[1] - c[1]};
    const double d5 = ab[0] * cp[0] + ab[1] * cp[1], d6 = ac[0] * cp[0] + ac[1] * cp[1];
    if (d6 >= 0 && d5 <= d6) { w[0] = 0; w[1] = 0; w[2] = 1; return; }
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        const double t = d2 / (d2 - d6);
        w[0] = 1 - t; w[1] = 0; w[2] = t;
        return;
    }
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        const double t = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        w[0] = 0; w[1] = 1 - t; w[2] = t;
        return;
    }
    const double denom = 1 / (va + vb + vc);
    w[1] = vb * denom;
    w[2] = vc * denom;
    w[0] = 1 - w[1] - w[2];
}


// PATINA_STAGE_TIMES=1: each bake's stages on stderr ("patina stage <part>
// <stage> <ms>"), for finding where a bake's time goes.
struct StageTimer {
    std::string part;
    bool on = [] { const char* v = std::getenv("PATINA_STAGE_TIMES"); return v && *v && *v != '0'; }();
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
    void lap(const std::string& stage) {
        if (!on)
            return;
        const auto now = std::chrono::steady_clock::now();
        std::fprintf(stderr, "patina stage %s %s %.1f\n", part.c_str(), stage.c_str(),
                     std::chrono::duration<double, std::milli>(now - last).count());
        last = now;
    }
};

template <class F>
void ParallelRows(uint32_t rows, F&& row) {
    const uint32_t threads = std::max(1u, std::thread::hardware_concurrency());
    std::atomic<uint32_t> next{0};
    std::vector<std::thread> pool;
    for (uint32_t t = 0; t < threads; ++t)
        pool.emplace_back([&] {
            for (uint32_t y = next++; y < rows; y = next++)
                row(y);
        });
    for (auto& th : pool)
        th.join();
}

} // namespace patina::detail
