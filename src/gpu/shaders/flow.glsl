// The drops that start on a texel, one text for C++ (flow.cpp) and Vulkan (flow.comp), over what each has of the
// texels: TexelSize, ChartOf, InsideFace, ChartScale, PositionOf, NormalOf, Density; NearestTexel (within a radius of a
// point, its normal's cosine to one given over a least; the lowest number of those as near; -1: none), Spread (water
// over the texels round a point), AddWater, and Falls (how far down the part is under a point; negative: not there).
struct FlowKind {
    vec3 up;               // against gravity
    float seeds, len;      // drops a square centimetre where the source is 1; metres one runs
    float trail, pool;     // metres its trail and its last pool reach
    float meander;
};

void Pour(int what, vec3 p, vec3 n, float water, float radius) {
    const float h = TexelSize();
    if (radius > h * 0.75f) {
        Spread(what, p, n, SpreadShare(water, h, radius), radius);
        return;
    }
    const int q = NearestTexel(p, h * 1.5f, n, 0.5f);
    if (q >= 0)
        AddWater(what, uint(q), water);
}
void Drops(uint idx, uint64_t partSeed, FlowKind kind) {
    if (!InsideFace(idx))
        return;
    const float s = Density(idx);
    if (!(s > 0.0f))
        return;
    const float h = TexelSize(), lift = max(0.0003f, h * 0.5f);
    const float keep = 1.0f - Div(h, kind.len);   // a step: the rest has dried or been left behind
    const int most = int(Div(3.0f * kind.len, h)) + 1;
    const vec3 down = kind.up * -1.0f;
    // drops starting on this texel: its area times the seeds
    const float side = Div(h, ChartScale(ChartOf(idx)));
    const uint64_t texelSeed = Mix64(partSeed ^ uint64_t(0xf10d) ^ (uint64_t(idx) * 0x9e3779b97f4a7c15UL));
    const float expected = kind.seeds * 10000.0f * side * side * s;
    const int drops = int(expected) + (Unit(Mix64(texelSeed)) < expected - floor(expected) ? 1 : 0);
    for (int d = 0; d < drops; ++d) {
        // each its own draws, however far the others ran
        uint64_t state = Mix64(texelSeed ^ (uint64_t(d + 1) * 0xbf58476d1ce4e5b9UL));
        vec3 n = NormalOf(idx);
        const vec3 t = Aside(n), b = Cross(n, t);
        const float ot = Unit(Mix64(state)), ob = Unit(Mix64(state + uint64_t(1))), ow = Unit(Mix64(state + uint64_t(2)));
        state = state + uint64_t(3);
        vec3 p = PositionOf(idx) + t * ((ot - 0.5f) * side) + b * ((ob - 0.5f) * side);
        float water = 0.6f + 0.8f * ow, wander = 0.0f;
        for (int k = 0; k < most && water > 0.02f; ++k) {
            int q = NearestTexel(p, h * 1.5f, n, -0.3f);
            if (q >= 0 && Dot(NormalOf(uint(q)), kind.up) < -0.3f) {
                // an underside: it hangs, then drips; a stain at the lip
                AddWater(kDeposit, uint(q), water * 0.5f);
                q = -1;
            }
            if (q < 0) {
                // off the surface: fall, and run on where it lands on this part
                const vec3 from = p + n * lift;
                const float fall = Falls(from, down, lift * 0.5f, kind.len);
                if (fall < 0.0f)
                    break;
                q = NearestTexel(from + down * fall, h * 1.5f, kind.up, -0.3f);
                if (q < 0)
                    break;
                water = water * 0.7f;   // some splashes off
            }
            n = NormalOf(uint(q));
            p = p - n * Dot(p - PositionOf(uint(q)), n);   // onto the surface's plane there
            const vec3 slope = down - n * Dot(down, n);
            const float steep = Length(slope);   // 0 level, 1 vertical
            if (steep < 0.05f) {
                // level: it pools and dries where it stops
                Pour(kDeposit, p, n, water, kind.pool);
                break;
            }
            Pour(kWet, p, n, water, kind.trail);
            // slow water leaves more behind
            Pour(kDeposit, p, n, Div(water * max(0.0f, 1.0f - steep) * h, kind.len) * 4.0f, kind.trail);
            wander = wander * 0.9f + Gauss(Unit(Mix64(state)), Unit(Mix64(state + uint64_t(1)))) * kind.meander * 0.15f;
            state = state + uint64_t(2);
            const vec3 way = slope * Div(1.0f, steep);
            p = p + (way * Cos(wander) + Cross(n, way) * Sin(wander)) * h;
            water = water * keep;
        }
    }
}
