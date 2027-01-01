// Where drops start, one text for C++ (flow.cpp) and Vulkan (flow_starts.comp, flow_steps.comp), over what each has of the
// texels: TexelSize, ChartOf, InsideFace, ChartScale, PositionOf, NormalOf.

// A texel's side, metres (coarser away from the focus).
float StartSide(uint idx) { return Div(TexelSize(), ChartScale(ChartOf(idx))); }
uint64_t StartSeed(uint idx, uint64_t partSeed) { return Mix64(partSeed ^ uint64_t(0xf10d) ^ (uint64_t(idx) * 0x9e3779b97f4a7c15UL)); }
// How many start on a texel where the source is `s`: its area times the seeds, the odd part of one by a draw.
int DropsOn(uint idx, float s, uint64_t partSeed, FlowKind kind) {
    if (!(s > 0.0f))
        return 0;
    const float side = StartSide(idx), expected = kind.seeds * 10000.0f * side * side * s;
    return int(expected) + (Unit(Mix64(StartSeed(idx, partSeed))) < expected - floor(expected) ? 1 : 0);
}
// Its drop `d`: each has its own draws, however far the others ran.
Drop Started(uint idx, int d, uint64_t partSeed) {
    const uint64_t state = Mix64(StartSeed(idx, partSeed) ^ (uint64_t(d + 1) * 0xbf58476d1ce4e5b9UL));
    const float side = StartSide(idx);
    const vec3 n = NormalOf(idx), t = Aside(n), b = Cross(n, t);
    const float ot = Unit(Mix64(state)), ob = Unit(Mix64(state + uint64_t(1))), ow = Unit(Mix64(state + uint64_t(2)));
    Drop drop;
    drop.p = PositionOf(idx) + t * ((ot - 0.5f) * side) + b * ((ob - 0.5f) * side);
    drop.n = n;
    drop.water = 0.6f + 0.8f * ow;
    drop.wander = 0.0f;
    drop.state = state + uint64_t(3);
    return drop;
}
