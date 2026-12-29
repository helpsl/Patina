// The arithmetic of the materials, one text for all three: C++ (shared_shaders.hpp), Vulkan and WebGL2. All in float, as
// WebGL2 has no doubles, each operation as written: the same bits wherever +, -, * and / are rounded as IEEE has them.
// So: no built-in sin, pow, dot, length or mix, which every device has its own of; Div and Root (each API's own) for a / b
// and sqrt, but for a / b of two numbers written here; numbers as 1.0f; no swizzles.
SHARED float Clamp01(float x) { return min(1.0f, max(0.0f, x)); }
SHARED float Smooth(float e0, float e1, float x) {
    const float t = Clamp01(Div(x - e0, e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}
SHARED float Mix(float a, float b, float t) { return a + (b - a) * t; }
SHARED float Dot(vec3 a, vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
SHARED vec3 Div3(vec3 a, float b) { return vec3(Div(a.x, b), Div(a.y, b), Div(a.z, b)); }
SHARED float Length(vec3 v) { return Root(Dot(v, v)); }

// x: turns, any number of them.
SHARED float SinTurns(float turns) {
    // to -1/4..1/4 of a turn, where a short series is enough
    float x = turns - floor(turns + 0.5f);
    if (x > 0.25f) x = 0.5f - x;
    else if (x < -0.25f) x = -0.5f - x;
    const float r = x * 6.28318530717958648f, r2 = r * r;
    return r * (1.0f + r2 * (-1.0f / 6.0f + r2 * (1.0f / 120.0f + r2 * (-1.0f / 5040.0f + r2 * (1.0f / 362880.0f - r2 * (1.0f / 39916800.0f))))));
}
SHARED float CosTurns(float turns) { return SinTurns(turns + 0.25f); }
SHARED float Sin(float x) { return SinTurns(x * 0.15915494309189533577f); }
SHARED float Cos(float x) { return CosTurns(x * 0.15915494309189533577f); }
SHARED float Atan2(float yOf, float xOf) {
    const float most = max(abs(xOf), abs(yOf));
    if (most == 0.0f)
        return 0.0f;
    const float x = Div(xOf, most), y = Div(yOf, most);
    // the smaller over the larger, halved in angle once, then the series
    const float ax = abs(x), ay = abs(y);
    const float t = min(ax, ay), h = Div(t, 1.0f + Root(1.0f + t * t)), h2 = h * h;
    float r = 2.0f * h * (1.0f + h2 * (-1.0f / 3.0f + h2 * (1.0f / 5.0f + h2 * (-1.0f / 7.0f + h2 * (1.0f / 9.0f + h2 * (-1.0f / 11.0f + h2 * (1.0f / 13.0f - h2 * (1.0f / 15.0f))))))));
    if (ay > ax) r = 1.57079632679f - r;
    if (x < 0.0f) r = 3.14159265359f - r;
    return y < 0.0f ? -r : r;
}
SHARED float Log2(float x) {   // x > 0
    if (x < 1.17549435e-38f)
        return -127.0f;
    // x = m 2^e, m about 1; then the series of atanh
    const uint bits = floatBitsToUint(x);
    int e = int(bits >> 23) - 127;
    float m = uintBitsToFloat((bits & 0x7fffffu) | 0x3f800000u);
    if (m > 1.41421356f) {
        m = m * 0.5f;
        e = e + 1;
    }
    const float f = Div(m - 1.0f, m + 1.0f), f2 = f * f;
    return float(e) + f * 2.88539008f * (1.0f + f2 * (1.0f / 3.0f + f2 * (1.0f / 5.0f + f2 * (1.0f / 7.0f + f2 * (1.0f / 9.0f)))));
}
SHARED float Exp2(float x) {
    if (!(x > -126.0f))
        return 0.0f;
    if (x >= 127.0f)
        return uintBitsToFloat(0x7f800000u);
    const float k = floor(x + 0.5f), r = (x - k) * 0.69314718f;
    const float s = 1.0f + r * (1.0f + r * (0.5f + r * (1.0f / 6.0f + r * (1.0f / 24.0f + r * (1.0f / 120.0f + r * (1.0f / 720.0f))))));
    return s * uintBitsToFloat(uint(int(k) + 127) << 23);
}
SHARED float Pow(float a, float b) {
    if (b == 0.0f) return 1.0f;
    if (b == 2.0f) return a * a;
    if (a == 0.0f) return b < 0.0f ? uintBitsToFloat(0x7f800000u) : 0.0f;
    const float r = Exp2(b * Log2(abs(a)));
    if (a > 0.0f) return r;
    if (floor(b) != b) return uintBitsToFloat(0x7fc00000u);
    return b - 2.0f * floor(b * 0.5f) != 0.0f ? -r : r;
}

// To 8 bits.
SHARED float ToSrgb(float x) {
    const float c = Clamp01(x);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * Pow(c, 1.0f / 2.4f) - 0.055f;
}
SHARED uint Byte(float x) { return uint(floor(Clamp01(x) * 255.0f + 0.5f)); }
// Heights' slopes as a normal, 0..1 (a: before, b: after, `steps` texels apart, each `metres`).
SHARED float Slope(float a, float b, float steps, float metres) { return steps == 0.0f ? 0.0f : Div(b - a, steps * metres); }
SHARED vec3 SlopeNormal(float gx, float gy) {
    const float l = Root(gx * gx + gy * gy + 1.0f);
    return vec3(Div(-gx, l) * 0.5f + 0.5f, Div(-gy, l) * 0.5f + 0.5f, Div(1.0f, l) * 0.5f + 0.5f);
}
// The nearest number a half holds, of two as near the even one: what the fill reads. (Rounded here: how a device does is its
// own. By its bits: a compiler may take a rounding made of sums apart.)
SHARED float ToHalf(float x) {
    if (abs(x) < 6.103515625e-5f)
        return floor(x * 16777216.0f + 0.5f) * (1.0f / 16777216.0f);
    const uint b = floatBitsToUint(x);
    if ((b & 0x7fffffffu) >= 0x7f800000u)
        return x;   // (no number: whatever its bits, a device's own)
    return uintBitsToFloat((b + 4095u + (b >> 13 & 1u)) & 0xffffe000u);
}
