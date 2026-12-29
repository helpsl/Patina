// The part of geometry.glsl in 64-bit whole numbers, for C++ and Vulkan. (WebGL2 has a Ratio of its own, src/gl/numbers.glsl;
// it makes no points and no water.)
// A sum of whole numbers over another (`over` > 0). (Cut to what a float holds: how a longer one rounds is a device's own.)
SHARED float Ratio(int64_t sum, int64_t over) {
    int64_t a = sum < int64_t(0) ? -sum : sum, b = over;
    while (a >= int64_t(16777216) || b >= int64_t(16777216)) {
        a = a >> 1;
        b = b >> 1;
    }
    const float r = b > int64_t(0) ? Div(float(int(a)), float(int(b))) : 0.0f;
    return sum < int64_t(0) ? -r : r;
}

// ---- points over triangles

SHARED uint64_t PointsSeed(uint64_t seed, uint corner) { return Mix64(seed ^ (uint64_t(corner) * 0x9e3779b97f4a7c15UL)); }
// How many of a triangle's points: `perArea` a square metre, the odd part of one by a draw.
SHARED uint PointsOver(float area, float perArea, uint64_t seed) {
    const float expected = min(area * perArea, 1.0e9f), whole = floor(expected);
    return uint(whole) + (Unit(Mix64(seed)) < expected - whole ? 1u : 0u);
}
// Where its point `k` is, as weights.
SHARED vec3 PointOver(uint64_t seed, uint k) {
    const uint64_t draws = seed + uint64_t(1) + uint64_t(2) * uint64_t(k);
    float u = Unit(Mix64(draws)), v = Unit(Mix64(draws + uint64_t(1)));
    if (u + v > 1.0f) {
        u = 1.0f - u;
        v = 1.0f - v;
    }
    return vec3(1.0f - u - v, u, v);
}

// ---- water

const int kWet = 0;       // the water that passed
const int kDeposit = 1;   // what it left
// Water in whole numbers, added in any order to the same sum.
SHARED uint64_t WaterUnits(float water) { return uint64_t(uint(water * 1048576.0f + 0.5f)); }
// A sum of them as wet, 0..1: 1 - exp(-it).
SHARED float Dried(uint64_t sum) {
    if (sum >> 26 != uint64_t(0))
        return 1.0f;
    const uint units = uint(sum);
    return 1.0f - Exp2(-1.44269504f * (float(units >> 12) * (1.0f / 256.0f) + float(units & 4095u) * (1.0f / 1048576.0f)));
}
