// Something that grows over a surface in stems that fork (frost, lightning, cracks, roots, veins). A tree is a stem,
// `splits` branches of it and twigs of those, each worked out from its tree's number and what the surface is like. What
// comes later to where another has been stops there. First, for all: how imperfect each texel is and how fast it grows there
// (two maps of the stage's own expressions, source.comp). Then the stems are drawn, then the branches, then the twigs, each time:
//   0. what each sets out with (this), and the way it takes (branch_trace.glsl);
//   1. how many steps each has where nothing is in its way, and its line (branch_path.glsl);
//   2. how many till it comes to where another was before it (branch_walk.glsl);
//   3. those, as wide as they are (piece.glsl, branch_sides.glsl).
// What is drawn is how early it gets to each texel: 1 where a stem starts, falling with the way there to 0 at the longest's
// end; and how much of the texel is covered, over all that go there. One text for C++ (generators.cpp), Vulkan (branch_*.comp) and WebGL2 (src/gl/branch_*).
//
// This: a stroke of a tree. Over branch_path.glsl and branch_trace.glsl, TexelSize, InsideFace, ChartScale, PositionOf and Density.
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
// How far along what it leaves branch `b` of `of` does, `off` its share's middle: never past either end.
float ForkAt(int b, int of, float off) { return min(0.97f, max(0.03f, 0.04f + 0.92f * Div(float(b) + 0.5f + off, float(of)))); }
// How early it is once it has had the time to go its length where nothing slows it.
float TimeUp(Branch k) { return k.early - Div(k.len + 0.5f, k.whole); }
// The branch `b` (0 first) of `of` that another, walked already, has: by its own draws. It leaves near its share of the way,
// at the most imperfect of a few places there; and where even that is sound it may not be there at all.
Branch SideOf(Branch from, uint64_t state, int b, int of, BranchKind kind) {
    const float r1 = Unit(Mix64(state)), r2 = Unit(Mix64(Plus(state, 1))), r3 = Unit(Mix64(Plus(state, 2))), r4 = Unit(Mix64(Plus(state, 3))),
                r5 = Unit(Mix64(Plus(state, 4)));
    const float odd = min(1.0f, kind.wander), loose = 0.7f + 0.9f * odd, own = ForkAt(b, of, (r1 - 0.5f) * loose);
    float t = own;
    bool there = true;
    if (kind.follow > 0.0f) {
        const vec3 at = BranchPoint(from, own);
        float most = FlawOver(from, at.x, at.y);
        for (int c = 0; c < 8; ++c) {
            const float other = ForkAt(b, of, (Unit(Mix64(Plus(state, 6 + c))) - 0.5f) * loose);
            const vec3 p = BranchPoint(from, other);
            const float flaw = FlawOver(from, p.x, p.y);
            if (flaw > most + 0.05f) {
                most = flaw;
                t = other;
            }
        }
        there = Unit(Mix64(Plus(state, 14))) >= kind.follow * (1.0f - most);
    }
    const vec3 at = BranchPoint(from, t);
    const Node line = LineAt(from, t);
    // (one side and the other in turn, or any)
    const bool left = (b % 2 == 0) != (r5 < 0.5f * odd);
    Branch k = from;
    k.x = at.x;
    k.y = at.y;
    k.angle = line.angle + (left ? 1.0f : -1.0f) * kind.turn * (1.0f + (r2 - 0.5f) * 1.4f * odd);
    k.len = from.len * (1.0f - own) * kind.side * (1.0f - odd * (1.0f - r3 * r3) * 0.8f);
    k.bend = (r4 - 0.5f) * kind.wander;
    k.steps = there ? int(k.len * (1.5f + 3.0f * k.jagged)) + 1 : 0;
    k.early = line.early;
    k.until = max(from.until, TimeUp(k));   // (none has more time than what it leaves)
    k.from = t;
    k.left = from.steps;
    k.own = uint(Unit(Mix64(Plus(state, 5))) * 16777216.0f);
    return k;
}
// The last node of a walk that SideOf asks of for branch `b` of `of`.
int NodesFor(Branch from, int b, int of) { return int(float(BranchLegs(from)) * min(1.0f, 0.05f + 0.92f * Div(float(b) + 1.3f, float(of)))) + 2; }
// The draws of tree `s`, and of a branch by the draws of what it leaves.
uint64_t TreeDraws(uint s, uint64_t stream) { return Mix64(stream ^ StreamOf(s)); }
uint64_t SideDraws(uint64_t state, int b) { return Mix64(state ^ StreamOf(uint(b + 1))); }
// The stem of a tree, by its draws. No face, no steps: none. (They are made before any test: a tree kept or dropped leaves the others.)
Branch StemOf(uint64_t state, BranchKind kind) {
    Branch k;
    k.face = -1;
    k.x = k.y = k.angle = k.len = k.bend = k.from = 0.0f;
    k.jagged = kind.jagged;
    k.own = 0u;
    k.steps = k.left = 0;
    k.early = 1.0f;
    k.whole = 1.0f;
    k.until = 1.0f;
    const uint x = uint(Unit(Mix64(state)) * float(AtlasWidth())), y = uint(Unit(Mix64(Plus(state, 1))) * float(AtlasHeight()));
    const uint idx = y * AtlasWidth() + x;
    if (!InsideFace(idx) || Unit(Mix64(Plus(state, 2))) >= Density(idx) * Clamp01(Speed(idx)))   // (fewer start where they grow slowly)
        return k;
    const float r1 = Unit(Mix64(Plus(state, 3))), r2 = Unit(Mix64(Plus(state, 4))), r3 = Unit(Mix64(Plus(state, 5)));
    k.face = ChartOf(idx);
    const float scale = ChartScale(k.face);
    const vec3 way = WayOut(idx, kind.way, scale);
    const bool any = way.x == 0.0f && way.y == 0.0f;
    k.x = float(x) + 0.5f;
    k.y = float(y) + 0.5f;
    k.angle = (any ? 0.0f : Atan2(way.y, way.x)) + (r1 - 0.5f) * 6.2831853f * (any ? 1.0f : kind.spread);
    k.len = Div(kind.least + (kind.most - kind.least) * r2 * r2, TexelSize()) * scale;
    k.bend = (r3 - 0.5f) * kind.wander;
    k.steps = int(k.len * (1.5f + 3.0f * k.jagged)) + 1;
    k.whole = Div(kind.most, TexelSize()) * scale;
    k.until = TimeUp(k);
    k.own = uint(Unit(Mix64(Plus(state, 6))) * 16777216.0f);
    return k;
}
// Stroke `j` of tree `s`, for who has only their numbers: what it leaves is walked as far as it, again for each.
Branch BranchOf(uint s, int j, uint64_t stream, BranchKind kind) {
    const uint64_t tree = TreeDraws(s, stream);
    Branch k = StemOf(tree, kind);
    if (j == 0 || k.steps == 0)
        return k;
    const int b = j <= kind.splits ? j - 1 : (j - 1 - kind.splits) / kind.twigs;
    const uint64_t own = SideDraws(tree, b);
    Trace(k, kind.follow, NodesFor(k, b, kind.splits));
    k = SideOf(k, own, b, kind.splits, kind);
    if (j <= kind.splits || k.steps == 0)
        return k;
    const int c = (j - 1 - kind.splits) % kind.twigs;
    Trace(k, kind.follow, NodesFor(k, c, kind.twigs));
    return SideOf(k, SideDraws(own, c), c, kind.twigs, kind);
}
// What stroke `j` leaves: a stroke of the same tree (0: the stem, also its own).
int LeavesOf(int j, BranchKind kind) { return j <= kind.splits ? 0 : 1 + (j - 1 - kind.splits) / kind.twigs; }
