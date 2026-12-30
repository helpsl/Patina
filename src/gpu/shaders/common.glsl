#extension GL_EXT_buffer_reference2 : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#extension GL_EXT_control_flow_attributes : require
#include "part.h"

#define REF(N, T) layout(buffer_reference, scalar, buffer_reference_align = 4) buffer N { T v[]; }
#define REF8(N, T) layout(buffer_reference, scalar, buffer_reference_align = 8) buffer N { T v[]; }
REF(U1, uint);
REF(I1, int);
REF(F1, float);
REF(F2, vec2);
REF(F3, vec3);
REF(F4, vec4);
REF8(H4, uvec2);
REF8(U2, uint64_t);
REF(TriRef, TriData);
REF(TexelPointRef, TexelPoint);
REF8(FlagRef, FlagData);
REF8(NoiseRef, NoiseCall);
layout(buffer_reference, scalar, buffer_reference_align = 8) readonly buffer PartRef { PartData d; };

// What a dispatch is told: the part, the struct PARAMETERS stands for (part.h), and where it starts if it is one of several.
#ifndef PARAMETERS
#define PARAMETERS NoParameters
#endif
layout(push_constant, scalar) uniform Push {
    PartRef part;
    PARAMETERS by;
    layout(offset = 92) uint firstGroup;
} push;
#define P push.part.d

const uint kNone = 0xffffffffu;

#define SHARED
#define UNROLL [[unroll]]
// A quotient and a root as IEEE rounds them, which Vulkan asks of no device (2.5 of the last place are allowed): brought
// to the last place by what the device's own leaves over, then, of that and its neighbour, the one that leaves less.
float Div(float a, float b) {
    const float q = a / b;
    if (!(abs(q) > 1e-30 && abs(q) < 1e30 && abs(a) > 1e-30 && abs(b) < 1e30))
        return q;
    const float near = q + fma(-q, b, a) / b, left = fma(-near, b, a);
    const bool further = ((left > 0) == (b > 0)) == (near > 0);
    const float next = uintBitsToFloat(further ? floatBitsToUint(near) + 1 : floatBitsToUint(near) - 1);
    return abs(fma(-next, b, a)) < abs(left) ? next : near;
}
float Root(float x) {
    const float s = sqrt(x);
    if (!(x > 1e-30 && x < 1e30))
        return s;
    const float near = s + fma(-s, s, x) / (2 * s), left = fma(-near, near, x);
    const float next = uintBitsToFloat(left > 0 ? floatBitsToUint(near) + 1 : floatBitsToUint(near) - 1), other = abs(fma(-next, next, x));
    return other < abs(left) || (other == abs(left) && next > near) ? next : near;
}
#include "numbers.glsl"
#include "arithmetic.glsl"
#include "geometry.glsl"
#include "wide.glsl"
#include "cells.glsl"

uvec2 PackHalf(vec4 v) { return uvec2(packHalf2x16(vec2(ToHalf(v.x), ToHalf(v.y))), packHalf2x16(vec2(ToHalf(v.z), ToHalf(v.w)))); }
vec4 UnpackHalf(uvec2 v) { return vec4(unpackHalf2x16(v.x), unpackHalf2x16(v.y)); }

vec3 NormalOf(uint i) { return F3(P.normal).v[i]; }
vec3 PositionOf(uint i) { return F3(P.position).v[i]; }
int ChartOf(uint i) { return I1(P.chart).v[i]; }
bool InsideFace(uint i) { return ChartOf(i) >= 0 && F1(P.dist).v[i] < kInside; }

// What a generator's own text asks of the texels (scratches.glsl, flecks.glsl, flow.glsl).
uint AtlasWidth() { return P.width; }
uint AtlasHeight() { return P.height2; }
float TexelSize() { return P.texel; }
uint TilePixels() { return P.tilePixels; }
uint TileMargin() { return P.tileMargin; }
uint TileImages() { return P.tileImages; }
float ChartScale(int chart) { return F1(P.chartScale).v[chart]; }
float ChartAngle(int chart) { return F1(P.chartAngle).v[chart]; }
// (points hashed by cell: `ends` has each bucket's end, its start the end of the one before)
uint BucketStart(U1 ends, uint b) { return b == 0 ? 0 : ends.v[b - 1]; }

// Texels a dispatch covers: tiles of 8 x 8 from its first row of them.
#define TEXELS layout(local_size_x = 8, local_size_y = 8) in;
// (its first group's place: how far down, and in the upper 16 bits how far across)
uvec2 TexelHere() { return gl_GlobalInvocationID.xy + uvec2(push.firstGroup >> 16, push.firstGroup & 0xffffu) * 8; }
