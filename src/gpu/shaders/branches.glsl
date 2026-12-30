// Something that grows over a surface in stems that branch (frost, cracks, roots, veins), one text for C++ (generators.cpp),
// Vulkan (branches.comp) and WebGL2 (src/gl/branches.*), over strokes.glsl and what each has of the texels: TexelSize,
// InsideFace, ChartScale, PositionOf and Density. A tree is a stem, `splits` branches of it and twigs of those, a stroke
// each, every one worked out from its tree's number alone. What is drawn is how early it gets to each texel: 1 where a
// stem starts, falling with the way there to 0 at its end.
struct BranchKind {
    vec3 way;              // the way they set out, over the surface; none: away from where the source is
    float least, most;     // a stem's length, metres
    float turn;            // between a branch and what it leaves, radians
    float width;           // metres, at the start
    float wander, spread;  // how they bend, and how unlike each other branches are; how unevenly they set out (1: any way)
    float side;            // how long a branch is, of what is left of what it leaves
    int splits, twigs;     // branches of a stem; twigs of a branch
};
struct Branch {
    Stroke line;
    float early, whole;    // at its start; the length of its tree's stem, texels
};
int BranchesOf(BranchKind kind) { return 1 + kind.splits + kind.splits * kind.twigs; }

// The texel so far beside one, or itself where that is off its face.
uint Beside(uint idx, int dx, int dy) {
    const int x = int(idx % AtlasWidth()) + dx, y = int(idx / AtlasWidth()) + dy;
    if (x < 0 || y < 0 || x >= int(AtlasWidth()) || y >= int(AtlasHeight()))
        return idx;
    const uint at = uint(y) * AtlasWidth() + uint(x);
    return InsideFace(at) && ChartOf(at) == ChartOf(idx) ? at : idx;
}
// The way a stem sets out in the atlas: x, y (not a direction where there is none: 0, 0).
vec3 WayOut(uint idx, vec3 way, float scale) {
    if (Dot(way, way) > 0.0f) {
        const vec3 across = PositionOf(Beside(idx, 2, 0)) - PositionOf(Beside(idx, -2, 0)), down = PositionOf(Beside(idx, 0, 2)) - PositionOf(Beside(idx, 0, -2));
        return vec3(Dot(across, way), Dot(down, way), 0.0f);
    }
    // down the source's slope, over 2 mm or so
    const int r = max(2, min(64, int(Div(0.002f, TexelSize()) * scale)));
    const float x = Density(Beside(idx, -r, 0)) - Density(Beside(idx, r, 0)), y = Density(Beside(idx, 0, -r)) - Density(Beside(idx, 0, r));
    return abs(x) + abs(y) > 0.02f ? vec3(x, y, 0.0f) : vec3(0.0f, 0.0f, 0.0f);
}
// The branch `b` (0 first) of a stroke, by its own draws.
Branch SideOf(Branch from, uint64_t state, int b, int of, BranchKind kind) {
    const float r1 = Unit(Mix64(state)), r2 = Unit(Mix64(Plus(state, 1))), r3 = Unit(Mix64(Plus(state, 2))), r4 = Unit(Mix64(Plus(state, 3)));
    const float t = 0.06f + 0.9f * Div(float(b) + 0.15f + 0.7f * r1, float(of));   // (how far along it)
    const float a = from.line.angle + from.line.bend * t, gone = from.line.len * t;
    Branch k = from;
    k.line.x = from.line.x + Cos(a) * gone;
    k.line.y = from.line.y + Sin(a) * gone;
    k.line.angle = a + from.line.bend * t + (b % 2 == 0 ? 1.0f : -1.0f) * kind.turn * (1.0f + (r2 - 0.5f) * min(1.0f, kind.wander));
    k.line.len = from.line.len * (1.0f - t) * kind.side * (1.0f - 0.6f * min(1.0f, kind.wander) * r3);
    k.line.bend = (r4 - 0.5f) * kind.wander;
    k.line.steps = int(k.line.len * 2.0f) + 1;
    k.early = from.early - Div(gone, from.whole);
    return k;
}
// Stroke `j` of tree `s`. No steps: none. (The draws are made before any test: a tree kept or dropped leaves the others.)
Branch BranchOf(uint s, int j, uint64_t stream, BranchKind kind) {
    Branch k;
    k.line.face = -1;
    k.line.x = k.line.y = k.line.angle = k.line.len = k.line.bend = k.line.depth = 0.0f;
    k.line.steps = 0;
    k.early = 1.0f;
    k.whole = 1.0f;
    const uint64_t state = Mix64(stream ^ StreamOf(s));
    const uint x = uint(Unit(Mix64(state)) * float(AtlasWidth())), y = uint(Unit(Mix64(Plus(state, 1))) * float(AtlasHeight()));
    const uint idx = y * AtlasWidth() + x;
    if (!InsideFace(idx) || Unit(Mix64(Plus(state, 2))) >= Density(idx))
        return k;
    const float r1 = Unit(Mix64(Plus(state, 3))), r2 = Unit(Mix64(Plus(state, 4))), r3 = Unit(Mix64(Plus(state, 5)));
    k.line.face = ChartOf(idx);
    const float scale = ChartScale(k.line.face);
    const vec3 way = WayOut(idx, kind.way, scale);
    const bool any = way.x == 0.0f && way.y == 0.0f;
    k.line.x = float(x) + 0.5f;
    k.line.y = float(y) + 0.5f;
    k.line.angle = (any ? 0.0f : Atan2(way.y, way.x)) + (r1 - 0.5f) * 6.2831853f * (any ? 1.0f : kind.spread);
    k.line.len = Div(kind.least + (kind.most - kind.least) * r2, TexelSize()) * scale;
    k.line.bend = (r3 - 0.5f) * kind.wander;
    k.line.steps = int(k.line.len * 2.0f) + 1;
    k.whole = k.line.len;
    if (j == 0)
        return k;
    const int b = j <= kind.splits ? j - 1 : (j - 1 - kind.splits) / kind.twigs;
    const uint64_t own = Mix64(state ^ StreamOf(uint(b + 1)));
    k = SideOf(k, own, b, kind.splits, kind);
    if (j <= kind.splits)
        return k;
    const int c = (j - 1 - kind.splits) % kind.twigs;
    return SideOf(k, Mix64(own ^ StreamOf(uint(c + 1))), c, kind.twigs, kind);
}
// Half its width there, texels.
float BranchHalf(Branch k, float width) { return 0.5f * max(1.0f, Div(width, TexelSize()) * ChartScale(k.line.face) * max(0.1f, Clamp01(k.early))); }
// How many texels to each side of its line are drawn.
int BranchLanes(Branch k, float width) { return min(24, int(BranchHalf(k, width) + 1.0f)); }
// The texel `lane` beside its step `i` (-1: none), and how early it gets there: less towards its sides.
struct Reached {
    int at;
    float early;
};
Reached BranchAt(Branch k, int i, int lane, float width) {
    Reached r;
    r.at = -1;
    r.early = 0.0f;
    const float t = Div(float(i), float(k.line.steps)), a = k.line.angle + k.line.bend * t, along = a + k.line.bend * t;
    const float gone = k.line.len * t;   // (once: of a product of three, a driver may take another two first)
    const float cx = k.line.x + Cos(a) * gone, cy = k.line.y + Sin(a) * gone;
    const float px = cx - Sin(along) * float(lane), py = cy + Cos(along) * float(lane);
    if (px < 0.0f || py < 0.0f || px >= float(AtlasWidth()) || py >= float(AtlasHeight()))
        return r;
    const uint x = uint(px), y = uint(py), at = y * AtlasWidth() + x;
    if (ChartOf(at) != k.line.face)
        return r;
    const float early = k.early - Div(gone, k.whole);
    const float off = abs((float(y) + 0.5f - cy) * Cos(along) - (float(x) + 0.5f - cx) * Sin(along));
    const float reach = BranchHalf(k, width) * (1.0f - 0.75f * t);
    r.at = int(at);
    r.early = Clamp01(early) * Clamp01(reach + 0.5f - off);
    return r;
}
