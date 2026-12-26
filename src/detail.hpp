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

// The part of a row of texels a triangle can be within `reach` of: what is farther than that outside one of
// its edges' lines is no nearer to the triangle. A little wide, so what it leaves out is out for certain.
struct RowSpan {
    double a[3] = {0, 0, 0}, b[3] = {0, 0, 0}, c[3] = {0, 0, 0};   // each line's inside: a x + b y + c >= 0
    RowSpan(const double p[2], const double q[2], const double r[2], double reach) {
        const double* v[3] = {p, q, r};
        const double turn = (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0]) < 0 ? -1 : 1;
        for (int k = 0; k < 3; ++k) {
            const double *s = v[k], *e = v[(k + 1) % 3];
            const double dx = e[0] - s[0], dy = e[1] - s[1], l = std::sqrt(dx * dx + dy * dy);
            if (!(l > 1e-5))
                continue;   // (no line: nothing left out by it)
            a[k] = -dy * turn / l, b[k] = dx * turn / l;
            c[k] = -(a[k] * s[0] + b[k] * s[1]) + reach + 1e-3;
        }
    }
    // Texels x0 to x1 (centres at x + 0.5) of the row whose centres are at y, cut to what is in reach.
    void clip(double y, int& x0, int& x1) const {
        for (int k = 0; k < 3; ++k) {
            const double rest = b[k] * y + c[k];
            if (std::abs(a[k]) < 1e-9) {
                if (rest < -1e-3)
                    x1 = x0 - 1;
                continue;
            }
            const double x = -rest / a[k] - 0.5;
            if (a[k] > 0)
                x0 = x > x0 ? static_cast<int>(std::min(std::floor(x), x1 + 1.0)) : x0;
            else
                x1 = x < x1 ? static_cast<int>(std::max(std::ceil(x), x0 - 1.0)) : x1;
        }
    }
};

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
    const uint32_t threads = std::min(rows, std::max(1u, std::thread::hardware_concurrency()));
    if (threads <= 1) {
        for (uint32_t y = 0; y < rows; ++y)
            row(y);
        return;
    }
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

// n things in blocks of about `block`, over the threads: f(from, to). (A few blocks: here, no thread is worth starting.)
template <class F>
void ParallelBlocks(size_t n, size_t block, F&& f) {
    const uint32_t blocks = static_cast<uint32_t>((n + block - 1) / block);
    if (blocks <= 2) {
        if (n)
            f(size_t(0), n);
        return;
    }
    ParallelRows(blocks, [&](uint32_t b) { f(b * block, std::min(n, (b + 1) * block)); });
}

// Sorts values that are all different (so there is one answer, whatever the threads do): shared
// out between splitters, then each share sorted.
template <class T>
void ParallelSort(std::vector<T>& v) {
    const size_t n = v.size();
    if (n < 100000) {
        std::sort(v.begin(), v.end());
        return;
    }
    constexpr size_t kShares = 64, kSample = 32;
    std::vector<T> split;
    for (size_t i = 0; i < kShares * kSample; ++i)
        split.push_back(v[i * n / (kShares * kSample)]);
    std::sort(split.begin(), split.end());
    for (size_t i = 1; i < kShares; ++i)
        split[i - 1] = split[i * kSample];
    split.resize(kShares - 1);
    const size_t block = (n + kShares - 1) / kShares;
    std::vector<uint8_t> share(n);
    std::vector<std::array<size_t, kShares>> at(kShares);   // block by block: how many go to each share, then where
    ParallelRows(kShares, [&](uint32_t b) {
        std::array<size_t, kShares> count{};
        for (size_t i = b * block; i < std::min(n, (b + 1) * block); ++i)
            ++count[share[i] = static_cast<uint8_t>(std::upper_bound(split.begin(), split.end(), v[i]) - split.begin())];
        at[b] = count;
    });
    std::array<size_t, kShares + 1> starts{};
    size_t next = 0;
    for (size_t s = 0; s < kShares; ++s) {
        starts[s] = next;
        for (size_t b = 0; b < kShares; ++b) {
            const size_t count = at[b][s];
            at[b][s] = next;
            next += count;
        }
    }
    starts[kShares] = n;
    std::vector<T> out(n);
    ParallelRows(kShares, [&](uint32_t b) {
        std::array<size_t, kShares> to = at[b];
        for (size_t i = b * block; i < std::min(n, (b + 1) * block); ++i)
            out[to[share[i]]++] = v[i];
    });
    ParallelRows(kShares, [&](uint32_t s) { std::sort(out.begin() + starts[s], out.begin() + starts[s + 1]); });
    v.swap(out);
}

} // namespace patina::detail
