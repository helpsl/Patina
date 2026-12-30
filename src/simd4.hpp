#pragma once

// Four floats at a time: SSE on x86-64, NEON on arm64, plain C++ elsewhere.
// Every operation is IEEE single precision, rounded once (no fused
// multiply-adds, square roots and divisions correctly rounded), so the three
// give the same bits: a bake on a headset or a phone matches the desktop's.

#include <cmath>
#include <cstdint>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define PATINA_SIMD4_SSE 1
#elif defined(__ARM_NEON) && defined(__aarch64__)
#include <arm_neon.h>
#define PATINA_SIMD4_NEON 1
#endif

namespace patina::detail {

#if PATINA_SIMD4_SSE
struct F4 {
    __m128 v;
    static F4 load(const float* p) { return {_mm_loadu_ps(p)}; }
    static F4 all(float x) { return {_mm_set1_ps(x)}; }
    void store(float* p) const { _mm_storeu_ps(p, v); }
    friend F4 operator+(F4 a, F4 b) { return {_mm_add_ps(a.v, b.v)}; }
    friend F4 operator-(F4 a, F4 b) { return {_mm_sub_ps(a.v, b.v)}; }
    friend F4 operator*(F4 a, F4 b) { return {_mm_mul_ps(a.v, b.v)}; }
    friend F4 operator/(F4 a, F4 b) { return {_mm_div_ps(a.v, b.v)}; }
    friend F4 Sqrt(F4 a) { return {_mm_sqrt_ps(a.v)}; }
    friend F4 Max(F4 a, F4 b) { return {_mm_max_ps(a.v, b.v)}; }
    friend F4 Min(F4 a, F4 b) { return {_mm_min_ps(a.v, b.v)}; }
};
struct M4 {
    __m128 v;
    friend M4 operator&(M4 a, M4 b) { return {_mm_and_ps(a.v, b.v)}; }
    friend M4 AndNot(M4 a, M4 b) { return {_mm_andnot_ps(b.v, a.v)}; }   // a and not b
};
inline M4 operator>=(F4 a, F4 b) { return {_mm_cmpge_ps(a.v, b.v)}; }
inline M4 operator<=(F4 a, F4 b) { return {_mm_cmple_ps(a.v, b.v)}; }
inline M4 operator<(F4 a, F4 b) { return {_mm_cmplt_ps(a.v, b.v)}; }
inline M4 operator>(F4 a, F4 b) { return {_mm_cmpgt_ps(a.v, b.v)}; }
// a where m, else +0
inline F4 Keep(M4 m, F4 a) { return {_mm_and_ps(m.v, a.v)}; }
// Four sums of whole numbers: add() takes off what is past the point.
struct I4 {
    __m128i v = _mm_setzero_si128();
    void add(F4 a) { v = _mm_add_epi32(v, _mm_cvttps_epi32(a.v)); }
    void store(int32_t* p) const { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v); }
};
#elif PATINA_SIMD4_NEON
struct F4 {
    float32x4_t v;
    static F4 load(const float* p) { return {vld1q_f32(p)}; }
    static F4 all(float x) { return {vdupq_n_f32(x)}; }
    void store(float* p) const { vst1q_f32(p, v); }
    friend F4 operator+(F4 a, F4 b) { return {vaddq_f32(a.v, b.v)}; }
    friend F4 operator-(F4 a, F4 b) { return {vsubq_f32(a.v, b.v)}; }
    friend F4 operator*(F4 a, F4 b) { return {vmulq_f32(a.v, b.v)}; }
    friend F4 operator/(F4 a, F4 b) { return {vdivq_f32(a.v, b.v)}; }
    friend F4 Sqrt(F4 a) { return {vsqrtq_f32(a.v)}; }
    // (finite operands only: NEON and SSE differ on NaNs)
    friend F4 Max(F4 a, F4 b) { return {vmaxq_f32(a.v, b.v)}; }
    friend F4 Min(F4 a, F4 b) { return {vminq_f32(a.v, b.v)}; }
};
struct M4 {
    uint32x4_t v;
    friend M4 operator&(M4 a, M4 b) { return {vandq_u32(a.v, b.v)}; }
    friend M4 AndNot(M4 a, M4 b) { return {vbicq_u32(a.v, b.v)}; }
};
inline M4 operator>=(F4 a, F4 b) { return {vcgeq_f32(a.v, b.v)}; }
inline M4 operator<=(F4 a, F4 b) { return {vcleq_f32(a.v, b.v)}; }
inline M4 operator<(F4 a, F4 b) { return {vcltq_f32(a.v, b.v)}; }
inline M4 operator>(F4 a, F4 b) { return {vcgtq_f32(a.v, b.v)}; }
inline F4 Keep(M4 m, F4 a) { return {vreinterpretq_f32_u32(vandq_u32(m.v, vreinterpretq_u32_f32(a.v)))}; }
struct I4 {
    int32x4_t v = vdupq_n_s32(0);
    void add(F4 a) { v = vaddq_s32(v, vcvtq_s32_f32(a.v)); }
    void store(int32_t* p) const { vst1q_s32(p, v); }
};
#else
struct F4 {
    float v[4];
    static F4 load(const float* p) { F4 r; std::memcpy(r.v, p, sizeof r.v); return r; }
    static F4 all(float x) { return {{x, x, x, x}}; }
    void store(float* p) const { std::memcpy(p, v, sizeof v); }
#define PATINA_F4_OP(op) friend F4 operator op(F4 a, F4 b) { F4 r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] op b.v[i]; return r; }
    PATINA_F4_OP(+) PATINA_F4_OP(-) PATINA_F4_OP(*) PATINA_F4_OP(/)
#undef PATINA_F4_OP
    friend F4 Sqrt(F4 a) { F4 r; for (int i = 0; i < 4; ++i) r.v[i] = std::sqrt(a.v[i]); return r; }
    friend F4 Max(F4 a, F4 b) { F4 r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] > b.v[i] ? a.v[i] : b.v[i]; return r; }
    friend F4 Min(F4 a, F4 b) { F4 r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] < b.v[i] ? a.v[i] : b.v[i]; return r; }
};
struct M4 {
    bool v[4];
    friend M4 operator&(M4 a, M4 b) { M4 r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] && b.v[i]; return r; }
    friend M4 AndNot(M4 a, M4 b) { M4 r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] && !b.v[i]; return r; }
};
#define PATINA_M4_CMP(op) inline M4 operator op(F4 a, F4 b) { M4 r; for (int i = 0; i < 4; ++i) r.v[i] = a.v[i] op b.v[i]; return r; }
PATINA_M4_CMP(>=) PATINA_M4_CMP(<=) PATINA_M4_CMP(<) PATINA_M4_CMP(>)
#undef PATINA_M4_CMP
inline F4 Keep(M4 m, F4 a) { F4 r; for (int i = 0; i < 4; ++i) r.v[i] = m.v[i] ? a.v[i] : 0.0f; return r; }
struct I4 {
    int32_t v[4] = {0, 0, 0, 0};
    void add(F4 a) { for (int i = 0; i < 4; ++i) v[i] += static_cast<int32_t>(a.v[i]); }
    void store(int32_t* p) const { std::memcpy(p, v, sizeof v); }
};
#endif

} // namespace patina::detail
