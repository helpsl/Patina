#pragma once

// The bake's arithmetic for the CPU: the shaders' own text (gpu/shaders/arithmetic.glsl, geometry.glsl, noise.glsl)
// compiled as C++, with the few things it uses of GLSL. (The generators' texts too, where they are drawn.)

#include <patina/mesh.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace patina::detail::shared {

using uint = uint32_t;
struct vec2 {
    float x, y;
    vec2(float x, float y) : x(x), y(y) { }
};
using vec3 = Vec3;
inline vec2 operator+(vec2 a, vec2 b) { return {a.x + b.x, a.y + b.y}; }
inline vec2 operator-(vec2 a, vec2 b) { return {a.x - b.x, a.y - b.y}; }
inline vec2 operator*(vec2 a, float b) { return {a.x * b, a.y * b}; }
inline float min(float a, float b) { return std::min(a, b); }
inline float max(float a, float b) { return std::max(a, b); }
inline int min(int a, int b) { return std::min(a, b); }
inline int max(int a, int b) { return std::max(a, b); }
inline float abs(float x) { return std::fabs(x); }
inline float Div(float a, float b) { return a / b; }
inline float Root(float x) { return std::sqrt(x); }
inline float floor(float x) { return std::floor(x); }
inline vec3 floor(vec3 v) { return {std::floor(v.x), std::floor(v.y), std::floor(v.z)}; }
inline uint floatBitsToUint(float x) { return std::bit_cast<uint>(x); }
inline float uintBitsToFloat(uint x) { return std::bit_cast<float>(x); }

#define SHARED inline
#define UNROLL
#include "gpu/shaders/numbers.glsl"
#include "gpu/shaders/arithmetic.glsl"
#include "gpu/shaders/geometry.glsl"
#include "gpu/shaders/wide.glsl"
#include "gpu/shaders/noise.glsl"
#undef UNROLL
#undef SHARED

} // namespace patina::detail::shared
