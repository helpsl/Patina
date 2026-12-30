// The flecks that start on a texel, one text for C++ (generators.cpp) and Vulkan (flecks.comp), over what each has of
// the texels: AtlasWidth, AtlasHeight, TexelSize, ChartOf, InsideFace, ChartScale, PositionOf, NormalOf, Density, and
// Cover, which adds up what they cover of a texel, in 1024ths.

// An ellipse, `r` across and `ra` along `way` (texels), and how much it covers of the square from (x, y) off its middle to
// (x + 1, y + 1): the length of it above each point along x, cut to the square, added up over the four points of Gauss's
// rule. So one far finer than a texel is there, as faintly as it is small.
float ChordOver(float x, float y, float r, float ra, float lean, float broad) {
    const float along = Div(x, ra), middle = Div(lean * x, broad), half_ = Div(r * Root(max(0.0f, broad - along * along)), broad);
    return max(0.0f, min(middle + half_, y + 1.0f) - max(middle - half_, y));
}
float EllipseOver(float x, float y, float r, float ra, vec2 way) {
    const float thin = Div(r, ra), by = thin * thin;
    const float broad = way.y * way.y * by + way.x * way.x, lean = way.x * way.y * (1.0f - by);
    const float side = Root(broad) * ra, from = max(x, -side), to = min(x + 1.0f, side);
    if (!(to > from))
        return 0.0f;
    const float middle = 0.5f * (from + to), out_ = 0.5f * (to - from), a = 0.3399810436f * out_, b = 0.8611363116f * out_;
    return out_ * (0.6521451549f * (ChordOver(middle - a, y, r, ra, lean, broad) + ChordOver(middle + a, y, r, ra, lean, broad)) +
                   0.3478548451f * (ChordOver(middle - b, y, r, ra, lean, broad) + ChordOver(middle + b, y, r, ra, lean, broad)));
}
// A disc of radius r (texels), or an ellipse drawn out along `way` from its start at (x, y); clipped to its chart.
void Disc(int chart, float x, float y, float r, vec2 way, float stretch) {
    const float ra = r * stretch, mx = x + way.x * (ra - r), my = y + way.y * (ra - r);
    const int x0 = int(max(0.0f, floor(mx - ra))), x1 = int(min(float(AtlasWidth()) - 1.0f, floor(mx + ra)));
    const int y0 = int(max(0.0f, floor(my - ra))), y1 = int(min(float(AtlasHeight()) - 1.0f, floor(my + ra)));
    const bool round = way.x == 0.0f && way.y == 0.0f;
    for (int ty = y0; ty <= y1; ++ty)
        for (int tx = x0; tx <= x1; ++tx) {
            const uint j = uint(ty) * AtlasWidth() + uint(tx);
            if (ChartOf(j) != chart)
                continue;
            const uint covers = uint(min(1.0f, EllipseOver(float(tx) - mx, float(ty) - my, r, ra, round ? vec2(1.0f, 0.0f) : way)) * 1024.0f + 0.5f);
            if (covers != 0u)
                Cover(j, covers);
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
// The texel whose flecks it has: in the margin of a texture that repeats, the tile's own.
uint OnTile(uint idx) {
    const uint tile = TilePixels();
    if (tile == 0u)
        return idx;
    const uint before = tile - TileMargin() % tile;
    return (idx / AtlasWidth() + before) % tile * tile + (idx % AtlasWidth() + before) % tile;
}
void Flecks(uint idx, uint64_t partSeed, FleckKind kind) {
    if (!InsideFace(idx))
        return;
    const int chart = ChartOf(idx);
    const float side = Div(TexelSize(), ChartScale(chart));   // metres
    const uint64_t texelSeed = Mix64(partSeed ^ uint64_t(0xf1ec) ^ (uint64_t(OnTile(idx)) * 0x9e3779b97f4a7c15UL));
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
            Disc(chart, x + (ax * along - ay * across) * radius, y + (ay * along + ax * across) * radius, radius * (0.15f + 0.25f * s2),
                 vec2(0.0f, 0.0f), 1.0f);
        }
    }
}
