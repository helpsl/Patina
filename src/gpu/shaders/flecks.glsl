// The flecks that start on a texel, one text for C++ (generators.cpp) and Vulkan (flecks.comp), over what each has of
// the texels: AtlasWidth, AtlasHeight, TexelSize, ChartOf, InsideFace, ChartScale, PositionOf, NormalOf, Density, and
// Cover, which keeps the most over a texel.
struct FleckKind {
    float amount, sizeMin, sizeMax;   // a square centimetre; metres across
    float smear;                      // drawn out so many times, along
    vec3 way;                         // (scene space)
};

// A disc of radius r (texels), or an ellipse drawn out along `way` from its start at (x, y); clipped to its chart.
void Disc(int chart, float x, float y, float r, vec2 way, float stretch) {
    const float ra = r * stretch, reach = ra + 1.0f;
    const float mx = x + way.x * (ra - r), my = y + way.y * (ra - r);
    const int x0 = int(max(0.0f, floor(mx - reach))), x1 = int(min(float(AtlasWidth()) - 1.0f, -floor(-(mx + reach))));
    const int y0 = int(max(0.0f, floor(my - reach))), y1 = int(min(float(AtlasHeight()) - 1.0f, -floor(-(my + reach))));
    const bool round = way.x == 0.0f && way.y == 0.0f;
    for (int ty = y0; ty <= y1; ++ty)
        for (int tx = x0; tx <= x1; ++tx) {
            const uint j = uint(ty) * AtlasWidth() + uint(tx);
            if (ChartOf(j) != chart)
                continue;
            const float dx = float(tx) + 0.5f - mx, dy = float(ty) + 0.5f - my;
            const float along = Div(round ? dx : dx * way.x + dy * way.y, ra), across = Div(round ? dy : dy * way.x - dx * way.y, r);
            const float v = Clamp01((1.0f - Root(along * along + across * across)) * r + 0.5f);
            if (v > 0.0f)
                Cover(j, v);
        }
}
// How the solid goes on from a texel to the next along the atlas (`by` texels on; `at` of `size` along it).
vec3 StepOver(uint idx, uint by, uint at, uint size) {
    const int chart = ChartOf(idx);
    if (at + 1u < size && ChartOf(idx + by) == chart)
        return PositionOf(idx + by) - PositionOf(idx);
    if (at > 0u && ChartOf(idx - by) == chart)
        return PositionOf(idx) - PositionOf(idx - by);
    return vec3(0.0f, 0.0f, 0.0f);
}
// The smear's way across the surface, then into the texture (0, 0: none): a * du + b * dv = it, du and dv those steps.
vec2 SmearAt(uint idx, vec3 way) {
    const vec3 n = NormalOf(idx), along = way - n * Dot(way, n);
    // (in texels, not metres: the products of what is so small are no floats)
    const float over = Div(1.0f, TexelSize());
    const vec3 du = StepOver(idx, 1u, idx % AtlasWidth(), AtlasWidth()) * over;
    const vec3 dv = StepOver(idx, AtlasWidth(), idx / AtlasWidth(), AtlasHeight()) * over;
    const float a11 = Dot(du, du), a12 = Dot(du, dv), a22 = Dot(dv, dv), det = a11 * a22 - a12 * a12;
    if (!(Length(along) > 0.1f && det > 1.0e-6f))
        return vec2(0.0f, 0.0f);
    const float b1 = Dot(du, along), b2 = Dot(dv, along), a = a22 * b1 - a12 * b2, b = a11 * b2 - a12 * b1;
    const float l = Root(a * a + b * b);
    return l > 0.0f ? vec2(Div(a, l), Div(b, l)) : vec2(0.0f, 0.0f);
}
void Flecks(uint idx, uint64_t partSeed, FleckKind kind) {
    if (!InsideFace(idx))
        return;
    const int chart = ChartOf(idx);
    const float side = Div(TexelSize(), ChartScale(chart));   // metres
    const uint64_t texelSeed = Mix64(partSeed ^ uint64_t(0xf1ec) ^ (uint64_t(idx) * 0x9e3779b97f4a7c15UL));
    const float expected = kind.amount * 10000.0f * side * side;
    const int count = int(expected) + (Unit(Mix64(texelSeed)) < expected - floor(expected) ? 1 : 0);
    if (count <= 0)
        return;
    const float keep = Density(idx), x = float(idx % AtlasWidth()) + 0.5f, y = float(idx / AtlasWidth()) + 0.5f;
    for (int k = 0; k < count; ++k) {
        // each its own draws: one kept or dropped leaves the others as they were
        const uint64_t state = Mix64(texelSeed ^ (uint64_t(k + 1) * 0xbf58476d1ce4e5b9UL));
        if (Unit(Mix64(state)) >= keep)
            continue;
        const float u = Unit(Mix64(state + uint64_t(1))), pick = Unit(Mix64(state + uint64_t(2))), many = Unit(Mix64(state + uint64_t(3)));
        const float radius = Div(kind.sizeMin * Exp2(u * u * Log2(Div(kind.sizeMax, kind.sizeMin))) * 0.5f, side);
        const vec2 way = kind.smear > 0.0f ? SmearAt(idx, kind.way) : vec2(0.0f, 0.0f);
        const bool smeared = way.x != 0.0f || way.y != 0.0f;
        const float stretch = smeared ? 1.0f + kind.smear * 3.0f : 1.0f;
        Disc(chart, x, y, radius, way, stretch);
        if (pick >= 0.4f)
            continue;
        // droplets, along the smear (or anywhere round it), in the fleck's radii
        const int droplets = 1 + int(many * 3.0f);
        for (int s = 0; s < droplets; ++s) {
            const uint64_t draws = state + uint64_t(4) + uint64_t(3 * s);
            const float s0 = Unit(Mix64(draws)), s1 = Unit(Mix64(draws + uint64_t(1))), s2 = Unit(Mix64(draws + uint64_t(2)));
            const float along = smeared ? stretch * (1.3f + s0) : (s0 - 0.5f) * 5.0f, across = (s1 - 0.5f) * (smeared ? 1.5f : 5.0f);
            const float ax = smeared ? way.x : 1.0f, ay = smeared ? way.y : 0.0f;
            Disc(chart, x + (ax * along - ay * across) * radius, y + (ay * along + ax * across) * radius, max(0.5f, radius * (0.15f + 0.25f * s2)),
                 vec2(0.0f, 0.0f), 1.0f);
        }
    }
}
