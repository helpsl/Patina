// A branch: what it sets out with, how it strays from its line, and the legs its line is walked in.
struct Branch {
    int face;              // the chart it stays on
    float x, y;            // where it starts, texels
    float angle, len, bend, jagged;
    float early, whole;    // at its start; the longest stem's length, texels
    float until;           // how early it is when its time is up
    float from;            // how far along what it leaves, 0 to 1
    int left;              // the steps of that
    uint own;              // its own number, for how it strays
    int steps;             // 0: none
};
// Between two legs: where, which way (radians), and how early.
struct Node {
    float x, y, angle, early;
};
int BranchLegs(Branch k) { return min(kMostLegs, int(k.len * 0.25f) + 1); }

// Between -1/2 and 1/2.
float Kink(uint own, uint i) {
    uint x = own + i * 0x9e3779b9u;
    x = (x ^ (x >> 16)) * 0x7feb352du;
    x = (x ^ (x >> 15)) * 0x846ca68bu;
    return float((x ^ (x >> 16)) >> 8) * (1.0f / 16777216.0f) - 0.5f;
}
// How far to the side of its line it is, texels: straight pieces between kinks, and kinks in those, down to 3 texels or so.
float Stray(Branch k, float t) {
    float sum = 0.0f, much = k.len * k.jagged * 0.5f, often = 3.0f;
    for (int o = 0; o < 7 && often * 3.0f < k.len; ++o) {
        const float at = t * often, i = floor(at);
        const uint n = k.own + uint(o) * 7919u, j = uint(i);
        const float a = Kink(n, j);
        sum = sum + much * (a + (Kink(n, j + 1u) - a) * (at - i) - Kink(n, 0u));
        much = much * 0.5f;
        often = often * 2.0f;
    }
    return sum;
}
