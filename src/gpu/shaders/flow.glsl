// How a drop runs, one text for C++ (flow.cpp) and Vulkan (flow_steps.comp), over what each has of the texels: TexelSize,
// PositionOf, NormalOf; NearestTexel (within a radius of a point, its normal's cosine to one given over a least; the lowest
// number of those as near; -1: none), Spread (water over the texels round a point), AddWater, and Falls (how far down the
// part is under a point; negative: not there).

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
// The most steps a drop takes.
int MostSteps(FlowKind kind) { return int(Div(3.0f * kind.len, TexelSize())) + 1; }
// A drop that has water left, a texel further.
Drop Stepped(Drop at, FlowKind kind) {
    const float h = TexelSize(), lift = max(0.0003f, h * 0.5f);
    const float keep = 1.0f - Div(h, kind.len);   // a step: the rest has dried or been left behind
    const vec3 down = kind.up * -1.0f;
    Drop drop = at;
    int q = NearestTexel(drop.p, h * 1.5f, drop.n, -0.3f);
    if (q >= 0 && Dot(NormalOf(uint(q)), kind.up) < -0.3f) {
        // an underside: it hangs, then drips; a stain at the lip
        AddWater(kDeposit, uint(q), drop.water * 0.5f);
        q = -1;
    }
    if (q < 0) {
        // off the surface: fall, and run on where it lands on this part
        const vec3 from = drop.p + drop.n * lift;
        const float fall = Falls(from, down, lift * 0.5f, kind.len);
        if (!(fall < 0.0f))
            q = NearestTexel(from + down * fall, h * 1.5f, kind.up, -0.3f);
        if (q < 0) {
            drop.water = 0.0f;
            return drop;
        }
        drop.water = drop.water * 0.7f;   // some splashes off
    }
    const vec3 n = NormalOf(uint(q));
    drop.n = n;
    drop.p = drop.p - n * Dot(drop.p - PositionOf(uint(q)), n);   // onto the surface's plane there
    const vec3 slope = down - n * Dot(down, n);
    const float steep = Length(slope);   // 0 level, 1 vertical
    if (steep < 0.05f) {
        // level: it pools and dries where it stops
        Pour(kDeposit, drop.p, n, drop.water, kind.pool);
        drop.water = 0.0f;
        return drop;
    }
    Pour(kWet, drop.p, n, drop.water, kind.trail);
    // slow water leaves more behind
    Pour(kDeposit, drop.p, n, Div(drop.water * max(0.0f, 1.0f - steep) * h, kind.len) * 4.0f, kind.trail);
    drop.wander = drop.wander * 0.9f + Gauss(Unit(Mix64(drop.state)), Unit(Mix64(drop.state + uint64_t(1)))) * kind.meander * 0.15f;
    drop.state = drop.state + uint64_t(2);
    const vec3 way = slope * Div(1.0f, steep);
    drop.p = drop.p + (way * Cos(drop.wander) + Cross(n, way) * Sin(drop.wander)) * h;
    drop.water = drop.water * keep;
    return drop;
}
