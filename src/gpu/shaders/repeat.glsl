// What lets the patterns of noise.glsl repeat: a texture that tiles is a flat square of the surface, and what is looked up
// at a point of it has gone on by `u` (3 numbers) where the square ends along one side, and by `v` along the other. A pattern
// that hangs on a grid's cells repeats if both ways are whole cells and cells that far apart are the same one. So the
// point is moved a little, evenly over the square, until they are (FitTo), and cells are known by the first of those
// that are the same (FirstOfSame). One text for C++, Vulkan and WebGL2; the shaders of other bakes have none of it.
struct Shift {
    vec3 u, v;
    vec2 at;        // where on the square, 0 to 1 (or past it: the margin it is baked with)
};
// The square faces x, y or z (0, 1, 2): its two sides, as ways in the part, and where a point is along them.
SHARED vec3 TileAlong(uint facing) { return facing == 0u ? vec3(0.0f, 0.0f, 1.0f) : vec3(1.0f, 0.0f, 0.0f); }
SHARED vec3 TileUp(uint facing) { return facing == 1u ? vec3(0.0f, 0.0f, 1.0f) : vec3(0.0f, 1.0f, 0.0f); }
SHARED vec2 OnTile(vec3 p, uint facing) { return vec2(facing == 0u ? p.z : p.x, facing == 1u ? p.z : p.y); }
// The cells that are the same: those a * i + b * j apart, a.x and b.y over 0 (or that way there are none), b.x 0. In axes
// taken round by `turn`, so that what they span is seen as much from the side as it can be and no number grows large.
struct Repeat {
    ivec3 a, b;
    int turn;
};
SHARED int DivDown(int a, int b) {   // (b over 0)
    const int q = (a < 0 ? -a : a) / b;
    return a >= 0 ? q : -q * b == a ? -q : -q - 1;
}
SHARED ivec3 MinusTimes(ivec3 a, ivec3 b, int times) { return ivec3(a.x - b.x * times, a.y - b.y * times, a.z - b.z * times); }
SHARED ivec3 TurnedBy(ivec3 v, int turn) { return turn == 0 ? v : turn == 1 ? ivec3(v.y, v.z, v.x) : ivec3(v.z, v.x, v.y); }
SHARED int AbsInt(int x) { return x < 0 ? -x : x; }
SHARED Repeat RepeatOf(ivec3 u, ivec3 v) {
    // (the way across both: its largest is the axis to leave to the last; none: they are along one line)
    const int x = AbsInt(u.y * v.z - u.z * v.y), y = AbsInt(u.z * v.x - u.x * v.z), z = AbsInt(u.x * v.y - u.y * v.x);
    const int lx = AbsInt(u.x) + AbsInt(v.x), ly = AbsInt(u.y) + AbsInt(v.y), lz = AbsInt(u.z) + AbsInt(v.z);
    const int turn = max(max(x, y), z) > 0 ? (z >= x && z >= y ? 0 : x >= y ? 1 : 2) : (lx >= ly && lx >= lz ? 0 : ly >= lz ? 1 : 2);
    ivec3 a = TurnedBy(u, turn), b = TurnedBy(v, turn);
    // Euclid's, along x
    for (int k = 0; k < 40 && b.x != 0; ++k) {
        const int times = (AbsInt(a.x) / AbsInt(b.x)) * ((a.x < 0) == (b.x < 0) ? 1 : -1);
        const ivec3 rest = MinusTimes(a, b, times);
        a = b;
        b = rest;
    }
    if (a.x < 0)
        a = ivec3(-a.x, -a.y, -a.z);
    if (b.y < 0)
        b = ivec3(-b.x, -b.y, -b.z);
    if (b.y > 0)
        a = MinusTimes(a, b, DivDown(a.y, b.y));
    return Repeat(a, b, turn);
}
SHARED ivec3 FirstOfSame(ivec3 cell, Repeat every) {
    ivec3 c = TurnedBy(cell, every.turn);
    if (every.a.x > 0)
        c = MinusTimes(c, every.a, DivDown(c.x, every.a.x));
    if (every.b.y > 0)
        c = MinusTimes(c, every.b, DivDown(c.y, every.b.y));
    return c;
}
SHARED uint64_t CellHash(ivec3 cell, Repeat every) {
    const ivec3 c = FirstOfSame(cell, every);
    return Mix64(Wide(c.x) ^ Mix64(Wide(c.y) ^ Mix64(Wide(c.z))));
}
// Of numbers, those `every` apart (0: none).
SHARED int SameNumber(int i, int every) { return every > 0 ? i - every * DivDown(i, every) : i; }

struct Fitted {
    vec3 at;        // the point, in cells
    Repeat every;
};
SHARED ivec3 NearestWhole(vec3 v) {   // (as far as the sums of RepeatOf hold)
    const vec3 r = floor(min(max(v, vec3(-16000.0f, -16000.0f, -16000.0f)), vec3(16000.0f, 16000.0f, 16000.0f)) + 0.5f);
    return ivec3(int(r.x), int(r.y), int(r.z));
}
SHARED vec3 Number3(ivec3 v) { return vec3(float(v.x), float(v.y), float(v.z)); }
SHARED Fitted FitTo(vec3 p, Shift by, float cells) {
    const vec3 u = by.u * cells, v = by.v * cells;
    const ivec3 nu = NearestWhole(u), nv = NearestWhole(v);
    return Fitted(p * cells + (Number3(nu) - u) * by.at.x + (Number3(nv) - v) * by.at.y, RepeatOf(nu, nv));
}
