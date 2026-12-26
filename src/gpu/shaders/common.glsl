#extension GL_EXT_buffer_reference2 : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#extension GL_EXT_shader_explicit_arithmetic_types_float64 : require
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
REF8(D1, double);
REF8(U2, uint64_t);
REF8(TriRef, TriData);
REF8(FlagRef, FlagData);
REF8(NoiseRef, NoiseCall);
layout(buffer_reference, scalar, buffer_reference_align = 8) readonly buffer PartRef { PartData d; };

// (each dispatch's own few numbers and addresses)
layout(push_constant, scalar) uniform Push {
    PartRef part;
    uint64_t p0, p1, p2, p3, p4, p5;
    double d0, d1, d2, d3;
    uint a, b, c, d, e, f;
} push;
#define P push.part.d

const uint kNone = 0xffffffffu;
const float kInside = 1e-3;
const int kGutter = 4;

uint64_t Mix64(uint64_t z) {
    z += 0x9e3779b97f4a7c15UL;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9UL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebUL;
    return z ^ (z >> 31);
}
// The CPU's draws, 0..1: all 53 bits, or the first 24 of them.
double Unit64(uint64_t h) { return double(h >> 11) * (1.0lf / 9007199254740992.0lf); }
float Unit(uint64_t h) { return float(uint(h >> 40)) * (1.0 / 16777216.0); }

float Clamp01(float x) { return min(1.0, max(0.0, x)); }
float Smooth(float e0, float e1, float x) {
    const float t = Clamp01((x - e0) / (e1 - e0));
    return t * t * (3 - 2 * t);
}
float Mix(float a, float b, float t) { return a + (b - a) * t; }

// Our own sines, the same on every device (Vulkan's may be off by 2^-11). x: turns, any number of them.
float SinTurns(double turns) {
    // to -1/4..1/4 of a turn, where a short series is enough
    float x = float(turns - floor(turns + 0.5lf));
    if (x > 0.25) x = 0.5 - x;
    else if (x < -0.25) x = -0.5 - x;
    const float r = x * 6.28318530717958648, r2 = r * r;
    return r * (1 + r2 * (-1.0 / 6 + r2 * (1.0 / 120 + r2 * (-1.0 / 5040 + r2 * (1.0 / 362880 - r2 / 39916800)))));
}
float CosTurns(double turns) { return SinTurns(turns + 0.25lf); }
const double kPerRadian = 0.15915494309189533577lf;

// In double, near enough the CPU's libm that a path drawn with them crosses the same texels.
double SinD(double x) {
    precise double k = floor(x * 0.31830988618379067154lf + 0.5lf);
    precise double r = (x - k * 3.1415926535897931160lf) - k * 1.2246467991473531772e-16lf;
    const double r2 = r * r;
    double s = -1.0lf / 121645100408832000.0lf;
    s = s * r2 + 1.0lf / 355687428096000.0lf;
    s = s * r2 - 1.0lf / 1307674368000.0lf;
    s = s * r2 + 1.0lf / 6227020800.0lf;
    s = s * r2 - 1.0lf / 39916800.0lf;
    s = s * r2 + 1.0lf / 362880.0lf;
    s = s * r2 - 1.0lf / 5040.0lf;
    s = s * r2 + 1.0lf / 120.0lf;
    s = s * r2 - 1.0lf / 6.0lf;
    s = r + r * r2 * s;
    return (int64_t(k) & 1L) != 0L ? -s : s;
}
double CosD(double x) { return SinD(x + 1.5707963267948966192lf); }
double LogD(double x) {
    // x = m 2^e, m about 1; then the series of atanh
    uint64_t bits = doubleBitsToUint64(x);
    int e = int((bits >> 52) & 0x7ffUL) - 1023;
    double m = uint64BitsToDouble((bits & 0xfffffffffffffUL) | 0x3ff0000000000000UL);
    if (m > 1.4142135623730951lf) m *= 0.5lf, e += 1;
    const double f = (m - 1) / (m + 1), f2 = f * f;
    double s = 0;
    for (int k = 25; k >= 1; k -= 2)
        s = s * f2 + 1.0lf / double(k);
    return 2 * f * s + double(e) * 0.69314718055994530942lf;
}
double ExpD(double x) {
    const double k = floor(x * 1.4426950408889634074lf + 0.5lf);
    const double r = (x - k * 0.69314718036912381649lf) - k * 1.9082149292705877e-10lf;
    double s = 1;
    for (int i = 14; i >= 1; --i)
        s = 1 + s * r / double(i);
    return s * uint64BitsToDouble(uint64_t(int64_t(k) + 1023L) << 52);
}
// Rng::gauss from its two draws
double GaussD(double u, double v) {
    return sqrt(-2 * LogD(max(1e-12lf, u))) * CosD(6.283185307179586lf * v);
}

uvec2 PackHalf(vec4 v) { return uvec2(packHalf2x16(v.xy), packHalf2x16(v.zw)); }
vec4 UnpackHalf(uvec2 v) { return vec4(unpackHalf2x16(v.x), unpackHalf2x16(v.y)); }

vec3 NormalOf(uint i) { return F3(P.normal).v[i]; }
vec3 PositionOf(uint i) { return F3(P.position).v[i]; }
int ChartOf(uint i) { return I1(P.chart).v[i]; }
bool InsideFace(uint i) { return ChartOf(i) >= 0 && F1(P.dist).v[i] < kInside; }

// Points hashed by cell: `ends` has each bucket's end (its start the end of the one before).
ivec3 CellOf(vec3 p, float perCell) { return ivec3(floor(p * perCell)); }
uint Bucket(ivec3 c, uint mask) {
    const uvec3 u = uvec3(c) * uvec3(0x8da6b343u, 0xd8163841u, 0xcb1ab31fu);
    uint h = u.x ^ u.y ^ u.z;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    return h & mask;
}
uint BucketStart(U1 ends, uint b) { return b == 0 ? 0 : ends.v[b - 1]; }

// Texels a dispatch covers: tiles of 8 x 8 from tile row push.a.
#define TEXELS layout(local_size_x = 8, local_size_y = 8) in;
uvec2 TexelHere() { return uvec2(gl_GlobalInvocationID.x, gl_GlobalInvocationID.y + push.a * 8); }
