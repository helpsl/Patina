#pragma once

// Helpers shared by Patina's sources: vector arithmetic, smoothing, the hash
// under the noise and the samplers, and rows spread over threads.

#include "shared_shaders.hpp"

#include "threads.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <cmath>
#include <cstdint>
#include <vector>

namespace patina::detail {

using shared::Clamp01, shared::Cross, shared::Dot, shared::Length, shared::Mix, shared::Mix64, shared::Normalised, shared::Smooth;
inline Vec3 FromFloat(const std::array<float, 3>& a) { return {a[0], a[1], a[2]}; }

// Whether the bounds of the triangle a, b, c meet a box (lo, hi).
template <class Box>
bool BoundsMeet(const Vec3& a, const Vec3& b, const Vec3& c, const Box& box) {
    return !(std::max({a.x, b.x, c.x}) < box.lo.x || std::min({a.x, b.x, c.x}) > box.hi.x ||
             std::max({a.y, b.y, c.y}) < box.lo.y || std::min({a.y, b.y, c.y}) > box.hi.y ||
             std::max({a.z, b.z, c.z}) < box.lo.z || std::min({a.z, b.z, c.z}) > box.hi.z);
}

// A stream of draws, 0..1.
struct Rng {
    uint64_t state;
    float next() { return shared::Unit(Mix64(state++)); }
};

// The part of a row of texels a triangle can be within `reach` of: what is farther than that outside one of
// its edges' lines is no nearer to the triangle. A little wide, so what it leaves out is out for certain.
struct RowSpan {
    static constexpr float kWide = 0.03f;   // texels: more than thousands of them in a float are out by
    float a[3] = {0, 0, 0}, b[3] = {0, 0, 0}, c[3] = {0, 0, 0};   // each line's inside: a x + b y + c >= 0
    RowSpan(shared::vec2 p, shared::vec2 q, shared::vec2 r, float reach) {
        const shared::vec2 v[3] = {p, q, r};
        const float turn = shared::Cross2(q - p, r - p) < 0 ? -1.0f : 1.0f;
        for (int k = 0; k < 3; ++k) {
            const shared::vec2 s = v[k], d = v[(k + 1) % 3] - s;
            const float l = std::sqrt(d.x * d.x + d.y * d.y);
            if (!(l > 0.01f))
                continue;   // (no line: nothing left out by it)
            a[k] = -d.y * turn / l, b[k] = d.x * turn / l;
            c[k] = -(a[k] * s.x + b[k] * s.y) + reach + kWide;
        }
    }
    // Texels x0 to x1 (centres at x + 0.5) of the row whose centres are at y, cut to what is in reach.
    void clip(float y, int& x0, int& x1) const {
        for (int k = 0; k < 3; ++k) {
            const float rest = b[k] * y + c[k];
            if (std::abs(a[k]) < 1e-6f) {
                if (rest < -kWide)
                    x1 = x0 - 1;
                continue;
            }
            const float x = -rest / a[k] - 0.5f;
            if (a[k] > 0)
                x0 = x - kWide > x0 ? static_cast<int>(std::min(std::floor(x - kWide), x1 + 1.0f)) : x0;
            else
                x1 = x + kWide < x1 ? static_cast<int>(std::max(std::ceil(x + kWide), x0 - 1.0f)) : x1;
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
#if defined(__wasi__) && !defined(_REENTRANT)
    for (uint32_t y = 0; y < rows; ++y)
        row(y);
#else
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
#endif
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
