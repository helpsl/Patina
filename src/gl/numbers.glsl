// What the shared shaders (src/gpu/shaders) need of an API, for WebGL2: 64-bit words as two of 32 (x the low one), as
// GLSL ES 3.00 has none. Vulkan's own: src/gpu/shaders/numbers.glsl.
#define SHARED
#define UNROLL
float Div(float a, float b) { return a / b; }
float Root(float x) { return sqrt(x); }
const uvec2 kZero64 = uvec2(0u);
uvec2 Wide(int i) { return uvec2(uint(i), i < 0 ? 0xffffffffu : 0u); }
uvec2 Whole(float x) { return uvec2(uint(x), 0u); }
uvec2 Sum64(uvec2 a, uvec2 b) {
    uint low = a.x + b.x;
    return uvec2(low, a.y + b.y + (low < a.x ? 1u : 0u));
}
uvec2 Plus(uvec2 a, int n) { return Sum64(a, uvec2(uint(n), 0u)); }
// The low 64 bits of a product.
uvec2 Times64(uvec2 a, uvec2 b) {
    uint al = a.x & 0xffffu, ah = a.x >> 16, bl = b.x & 0xffffu, bh = b.x >> 16;
    uint low = al * bl, m1 = ah * bl, m2 = al * bh;
    uint mid = (low >> 16) + (m1 & 0xffffu) + (m2 & 0xffffu);
    return uvec2(a.x * b.x, ah * bh + (m1 >> 16) + (m2 >> 16) + (mid >> 16) + a.x * b.y + a.y * b.x);
}
uvec2 Mix64(uvec2 z) {
    z = Sum64(z, uvec2(0x7f4a7c15u, 0x9e3779b9u));
    z = Times64(z ^ uvec2(z.x >> 30 | z.y << 2, z.y >> 30), uvec2(0x1ce4e5b9u, 0xbf58476du));
    z = Times64(z ^ uvec2(z.x >> 27 | z.y << 5, z.y >> 27), uvec2(0x133111ebu, 0x94d049bbu));
    return z ^ uvec2(z.x >> 31 | z.y << 1, z.y >> 31);
}
float Unit(uvec2 h) { return float(h.y >> 8) * (1.0 / 16777216.0); }
uvec2 StreamOf(uint number) { return Times64(uvec2(number + 1u, number == 0xffffffffu ? 1u : 0u), uvec2(0x7f4a7c15u, 0x9e3779b9u)); }
// Sums of whole numbers, their sign as in two's complement.
const uvec2 kNoSum = uvec2(0u);
uvec2 Less0(uvec2 a) { return Sum64(~a, uvec2(1u, 0u)); }
uvec2 Added(uvec2 sum, int n) { return Sum64(sum, Wide(n)); }
uvec2 AddedLong(uvec2 sum, float n) {
    float a = floor(abs(n)), high = floor(a * (1.0 / 4294967296.0));
    uvec2 w = uvec2(uint(a - high * 4294967296.0), uint(high));
    return Sum64(sum, n < 0.0 ? Less0(w) : w);
}
bool Some(uvec2 sum) { return sum != uvec2(0u) && (sum.y >> 31) == 0u; }
float Ratio(uvec2 sum, uvec2 over) {   // (wide.glsl)
    bool under = (sum.y >> 31) != 0u;
    uvec2 a = under ? Less0(sum) : sum, b = over;
    while (a.y != 0u || b.y != 0u || a.x >= 16777216u || b.x >= 16777216u) {
        a = uvec2(a.x >> 1 | a.y << 31, a.y >> 1);
        b = uvec2(b.x >> 1 | b.y << 31, b.y >> 1);
    }
    float r = b.x > 0u ? float(a.x) / float(b.x) : 0.0;
    return under ? -r : r;
}
