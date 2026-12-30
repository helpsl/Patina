// The noises and patterns a material can call, one text for C++, Vulkan and WebGL2 (arithmetic.glsl says how).
// In 3D (scene space, metres): the patterns run on across faces and parts because they are looked up where the texel
// is on the solid, not where it is in the texture. The hashes are of 64 bits, a draw from one its first 24.

// (REPEAT: as a texture that tiles has them, over repeat.glsl. A variant of its own: other bakes have none of it.)
#ifdef REPEAT
#define BY_SHIFT , const Shift by
#define BY_CELL , const Repeat every
#define BY_NUMBER , const int every
#define EVERY , every
#define CELL_HASH(X, Y, Z) CellHash(ivec3(X, Y, Z), every)
#else
#define BY_SHIFT
#define BY_CELL
#define BY_NUMBER
#define EVERY
#define CELL_HASH(X, Y, Z) Mix64(Wide(X) ^ Mix64(Wide(Y) ^ Mix64(Wide(Z))))
#endif

// Value noise, 0..1, smooth between the integer lattice.
SHARED float ValueNoise(vec3 p, uint64_t seed BY_CELL) {
    const vec3 f = floor(p), r = p - f;
    const vec3 t = r * r * r * (r * (r * 6.0f - 15.0f) + 10.0f);
    const int ix = int(f.x), iy = int(f.y), iz = int(f.z);
    float c[8];
#ifdef REPEAT
    for (int k = 0; k < 8; ++k)
        c[k] = Unit(Mix64(seed ^ CELL_HASH(ix + k % 2, iy + k / 2 % 2, iz + k / 4)));
#else
    UNROLL for (int z = 0; z < 2; ++z) {
        const uint64_t hz = Mix64(Wide(iz + z));
        UNROLL for (int y = 0; y < 2; ++y) {
            const uint64_t hy = Mix64(Wide(iy + y) ^ hz);
            UNROLL for (int x = 0; x < 2; ++x)
                c[4 * z + 2 * y + x] = Unit(Mix64(seed ^ Mix64(Wide(ix + x) ^ hy)));
        }
    }
#endif
    return Mix(Mix(Mix(c[0], c[1], t.x), Mix(c[2], c[3], t.x), t.y), Mix(Mix(c[4], c[5], t.x), Mix(c[6], c[7], t.x), t.y), t.z);
}
SHARED vec3 OctaveTurn(vec3 p) { return vec3(p.x * 0.8f + p.z * 0.6f, p.y, p.z * 0.8f - p.x * 0.6f); }
// Octaves of it, the first at `frequency` cycles per metre. 0..1, mean 0.5. Octaves finer than the texels can hold (a
// wavelength under 2 texels: each texel would get an unrelated value, and a mask thresholded from them comes out in
// blocks) are faded to their mean, fully from 4 texels down. `texel`: metres per texel, divided by the axes' largest
// scale; 0 keeps every octave.
SHARED float Fbm(vec3 at, float first, int octaves, uint64_t seed, float texel BY_SHIFT) {
    vec3 p = at;
    float sum = 0.0f, amp = 1.0f, norm = 0.0f, frequency = first;
#ifdef REPEAT
    Shift on = by;
#endif
    for (int o = 0; o < octaves; ++o) {
        // a turn between octaves keeps the lattice from lining up
        p = OctaveTurn(p);
        const float keep = texel > 0.0f ? Clamp01((Div(1.0f, frequency * texel) - 2.0f) * 0.5f) : 1.0f;
#ifdef REPEAT
        on = Shift(OctaveTurn(on.u), OctaveTurn(on.v), on.at);
        float value = 0.5f;
        if (keep > 0.0f) {
            const Fitted f = FitTo(p, on, frequency);
            value = keep * ValueNoise(f.at, Plus(seed, o * 7919), f.every) + (1.0f - keep) * 0.5f;
        }
        sum += amp * value;
#else
        sum += amp * (keep > 0.0f ? keep * ValueNoise(p * frequency, Plus(seed, o * 7919)) + (1.0f - keep) * 0.5f : 0.5f);
#endif
        norm += amp;
        amp *= 0.5f;
        frequency *= 2.03f;
    }
    return Div(sum, norm);
}
// It at a point in a solid, turned first: the lattice's planes along no face a block is likely cut to.
SHARED vec3 SolidTurn(vec3 p) { return vec3(0.36f * p.x + 0.48f * p.y - 0.8f * p.z, -0.8f * p.x + 0.6f * p.y, 0.48f * p.x + 0.64f * p.y + 0.6f * p.z); }
#ifdef REPEAT
SHARED Shift SolidShift(Shift by) { return Shift(SolidTurn(by.u), SolidTurn(by.v), by.at); }
SHARED float SolidNoise(vec3 p, float frequency, int octaves, uint64_t salt, float texel, Shift by) { return Fbm(SolidTurn(p), frequency, octaves, Mix64(salt), texel, SolidShift(by)); }
#else
SHARED float SolidNoise(vec3 p, float frequency, int octaves, uint64_t salt, float texel) { return Fbm(SolidTurn(p), frequency, octaves, Mix64(salt), texel); }
#endif
// A cosine of f cycles a metre, faded where the texels can't hold the cycles met along the surface (normal n): straight
// into it there are none.
SHARED float WaveAt(vec3 p, vec3 f, vec3 n, float texel) {
    const float into = Dot(f, n), along = Root(max(0.0f, Dot(f, f) - into * into));
    const float keep = texel > 0.0f && along > 0.0f ? Clamp01((Div(1.0f, along * texel) - 2.0f) * 0.5f) : 1.0f;
    return keep > 0.0f ? keep * CosTurns(Dot(p, f)) : 0.0f;
}
// How much of a texel is on the near side of an edge, `d` metres from its middle (over 0: that is on the near side
// itself), and how much of one a line covers, `width` metres across, its middle `d` away: worked out, not sampled at a
// point, so what is finer than a texel is there, faintly, and covers as much at any size of texel. `rate`: how fast d
// grows along the surface, 1 straight across it, less where what it is a distance to goes in aslant.
SHARED float TexelAcross(float rate, float texel) { return max(1.0e-7f, texel * abs(rate)); }
SHARED float EdgeOver(float d, float rate, float texel) { return Clamp01(Div(d, TexelAcross(rate, texel)) + 0.5f); }
SHARED float LineOver(float d, float width, float rate, float texel) {
    const float across = TexelAcross(rate, texel), from = max(d - 0.5f * width, -0.5f * across), to = min(d + 0.5f * width, 0.5f * across);
    return Clamp01(Div(to - from, across));
}
// A round spot, 1 to `inner` from its middle and falling to 0 at `outer`, as the texels show it: spread over them where they
// are too coarse for its edge, and as much fainter, so that it adds up to the same.
SHARED float SpotArea(float inner, float wide) { return inner * inner + inner * wide + 0.3f * wide * wide; }
SHARED float SpotOver(float d, float inner, float outer, float texel) {
    const float wide = max(outer - inner, 1.5f * texel), middle = 0.5f * (inner + outer), from = max(0.0f, middle - 0.5f * wide), to = middle + 0.5f * wide;
    return d >= to ? 0.0f : Div(SpotArea(inner, outer - inner), SpotArea(from, to - from)) * (1.0f - Smooth(from, to, d));
}
// SpotOver for a ball that a surface cuts `high` off its middle.
SHARED float BallOver(float d, float high, float inner, float outer, float texel) {
    if (high >= outer)
        return 0.0f;
    return (1.0f - Smooth(inner, outer, high)) *
           SpotOver(d, Root(max(0.0f, inner * inner - high * high)), Root(outer * outer - high * high), texel);
}
// Scattered chips: in each cell of a 3D grid, with chance `density`, a chip of random size at a random point. How deep
// into the nearest chip p is, 0..1, and whether it is a big one, through to the metal. n: the surface's normal there.
SHARED vec2 Specks(vec3 p, float cell, float density, uint64_t seed, vec3 n, float texel BY_SHIFT) {
#ifdef REPEAT
    const Fitted fit = FitTo(p, by, Div(1.0f, cell));
    const Repeat every = fit.every;
    const vec3 u = fit.at;
#else
    const vec3 u = Div3(p, cell);
#endif
    const vec3 f = floor(u), r = u - f;   // in cells, from the cell's corner
    const float fine = min(0.8f, Div(texel, cell));          // (so none reaches past the cells beside)
    const int cx = int(f.x), cy = int(f.y), cz = int(f.z);
    vec2 best = vec2(0.0f, 0.0f);
    for (int z = -1; z <= 1; ++z) {
#ifndef REPEAT
        const uint64_t hz = Mix64(Wide(cz + z));
#endif
        for (int y = -1; y <= 1; ++y) {
#ifndef REPEAT
            const uint64_t hy = Mix64(Wide(cy + y) ^ hz);
#endif
            for (int x = -1; x <= 1; ++x) {
#ifdef REPEAT
                const uint64_t state = Mix64(seed ^ CELL_HASH(cx + x, cy + y, cz + z));
#else
                const uint64_t state = Mix64(seed ^ Mix64(Wide(cx + x) ^ hy));
#endif
                if (Unit(Mix64(state)) > density)
                    continue;
                const vec3 at = vec3(float(x) + Unit(Mix64(Plus(state, 1))), float(y) + Unit(Mix64(Plus(state, 2))), float(z) + Unit(Mix64(Plus(state, 3))));
                const float size = Unit(Mix64(Plus(state, 4))), radius = 0.06f + 0.3f * size * size * size;
                const vec3 off = r - at;
                const float high = abs(Dot(off, n)), d = Root(max(0.0f, Dot(off, off) - high * high));
                const float v = BallOver(d, high, 0.75f * radius, radius, fine);
                if (v > best.x)
                    best = vec2(v, size > 0.7f ? BallOver(d, high, 0.2f * radius, 0.6f * radius, fine) : 0.0f);
            }
        }
    }
    return best;
}
// A number's own random number.
SHARED float RandAt(float x, uint64_t seed) { return Unit(Mix64(seed ^ Mix64(Wide(int(floor(x))) ^ Mix64(Mix64(kZero64))))); }
#ifdef REPEAT
SHARED float RandEvery(float x, uint64_t seed, int every) { return RandAt(float(SameNumber(int(floor(x)), every)), seed); }
#define ITS_RAND RandEvery
#else
#define ITS_RAND RandAt
#endif
// Layers laid one on another along z, about `thickness` each; `vary` 0 all the same, 1 from nearly nothing to twice
// that. Its number (whole, up along z), how far up it (0 at its foot to 1 at its top), its thickness.
SHARED float LayerFoot(float i, float thickness, float vary, uint64_t seed BY_NUMBER) { return (i + 0.98f * vary * (ITS_RAND(i, seed EVERY) - 0.5f)) * thickness; }
SHARED vec3 LayerAt(float z, float thickness, float vary, uint64_t seed BY_NUMBER) {
    float i = floor(Div(z, thickness));
    float a = LayerFoot(i, thickness, vary, seed EVERY), b = LayerFoot(i + 1.0f, thickness, vary, seed EVERY);
    if (z < a) {
        i = i - 1.0f;
        b = a;
        a = LayerFoot(i, thickness, vary, seed EVERY);
    } else if (z >= b) {
        i = i + 1.0f;
        a = b;
        b = LayerFoot(i + 1.0f, thickness, vary, seed EVERY);
    }
    return vec3(i, Div(z - a, b - a), b - a);
}
// Crystals grown until they meet (a Johnson-Mehl tessellation). One nucleus in each cell of a cubic grid `size` across,
// anywhere in it; each starts growing at a time of its own, 0 to `start` (in sizes), and grows outward at speed 1 (time
// is a distance). A point belongs to the crystal that reaches it first. With a shape (facet not under 0), each crystal
// lies its own way round and grows at speeds `speed` (up to 1) along its three axes, as an ellipsoid (facet 0) or a box
// with flat faces (1). Stopped at a time T (time < T), the early crystals stand apart, each with its own faces, the
// first the largest; let go on, they fill the space. Bubbles, pores and pebbles are the same.
struct Grain {
    vec3 at;      // edge: about how far the next grain is (half the time by which it was later), metres; time: when it
                  // reached p; id: the grain's own random number
    vec3 local;   // p from the nucleus, along the grain's own axes
    vec3 off;     // the way the border falls away: how much edge grows a metre along each of p's axes
};
SHARED float GapTo(float r, int d) { return d < 0 ? r : d > 0 ? 1.0f - r : 0.0f; }   // to the cells beside, along an axis
SHARED Grain GrainAt(vec3 p, float size, uint64_t seed, float start, vec3 speed, float facet BY_SHIFT) {
    // (in cells)
#ifdef REPEAT
    const Fitted fit = FitTo(p, by, Div(1.0f, size));
    const Repeat every = fit.every;
    const vec3 u = fit.at;
#else
    const vec3 u = Div3(p, size);
#endif
    const vec3 f = floor(u), r = u - f;
    const int cx = int(f.x), cy = int(f.y), cz = int(f.z);
    float best = 1e30f, second = 1e30f;
    uint64_t id = kZero64;
    vec3 local = vec3(0.0f, 0.0f, 0.0f), later = vec3(0.0f, 0.0f, 0.0f), sooner = vec3(0.0f, 0.0f, 0.0f);   // (how each's time grows)
    const bool turned = facet >= 0.0f;
    // No axis grows faster than 1, so a grain can't be here before the straight way at 1 (a box's corners run ahead).
    const float soonest = turned ? 1.0f - 0.4227f * facet : 1.0f;
    // the point's own cell first, then outward: most of the far ones are passed over
    for (int ring = 0; ring <= 3; ++ring)
        for (int k = 0; k < 27; ++k) {
            const int dx = k % 3 - 1, dy = k / 3 % 3 - 1, dz = k / 9 - 1;
            if (dx * dx + dy * dy + dz * dz != ring)
                continue;
            const vec3 gap = vec3(GapTo(r.x, dx), GapTo(r.y, dy), GapTo(r.z, dz));
            if (second < 1e30f && Dot(gap, gap) * soonest * soonest >= second * second)
                continue;
            const uint64_t state = Mix64(seed ^ CELL_HASH(cx + dx, cy + dy, cz + dz));
            vec3 l = r - vec3(float(dx) + Unit(Mix64(state)), float(dy) + Unit(Mix64(Plus(state, 1))), float(dz) + Unit(Mix64(Plus(state, 2))));
            const float begun = Unit(Mix64(Plus(state, 3))) * start, straight = Length(l);
            if (begun + straight * soonest >= second)
                continue;
            float reach = straight;
            vec3 grows = l * Div(1.0f, max(1.0e-6f, straight));
            if (turned) {
                // a random turn (Shoemake's quaternion)
                const float w = Unit(Mix64(Plus(state, 5))), a = Unit(Mix64(Plus(state, 6))), b = Unit(Mix64(Plus(state, 7)));
                const float s = Root(1.0f - w), t = Root(w);
                const float qx = s * SinTurns(a), qy = s * CosTurns(a), qz = t * SinTurns(b), qw = t * CosTurns(b);
                const vec3 rx = vec3(1.0f - 2.0f * (qy * qy + qz * qz), 2.0f * (qx * qy - qz * qw), 2.0f * (qx * qz + qy * qw)),
                           ry = vec3(2.0f * (qx * qy + qz * qw), 1.0f - 2.0f * (qx * qx + qz * qz), 2.0f * (qy * qz - qx * qw)),
                           rz = vec3(2.0f * (qx * qz - qy * qw), 2.0f * (qy * qz + qx * qw), 1.0f - 2.0f * (qx * qx + qy * qy));
                l = vec3(rx.x * l.x + rx.y * l.y + rx.z * l.z, ry.x * l.x + ry.y * l.y + ry.z * l.z, rz.x * l.x + rz.y * l.y + rz.z * l.z);
                const vec3 e = vec3(Div(l.x, speed.x), Div(l.y, speed.y), Div(l.z, speed.z));
                const float round = Length(e), most = max(max(abs(e.x), abs(e.y)), abs(e.z)), by = Div(1.0f - facet, max(1.0e-6f, round));
                reach = Mix(round, most, facet);
                // (the ellipsoid's part, and the box's: one axis alone; then turned back)
                const bool first = abs(e.x) == most, second_ = !first && abs(e.y) == most;
                const float gx = Div(e.x * by + (first ? (e.x < 0.0f ? -facet : facet) : 0.0f), speed.x),
                            gy = Div(e.y * by + (second_ ? (e.y < 0.0f ? -facet : facet) : 0.0f), speed.y),
                            gz = Div(e.z * by + (!first && !second_ ? (e.z < 0.0f ? -facet : facet) : 0.0f), speed.z);
                grows = rx * gx + ry * gy + rz * gz;
            }
            const float time = begun + reach;
            if (time < best) {
                second = best;
                later = sooner;
                best = time;
                sooner = grows;
                id = Mix64(Plus(state, 4));
                local = l;
            } else if (time < second) {
                second = time;
                later = grows;
            }
        }
    return Grain(vec3(0.5f * (second - best) * size, best * size, Unit(id)), local * size, (later - sooner) * 0.5f);
}
// How far it is to the grain's border along a surface (normal n), metres: edge over how fast that grows there.
SHARED float GrainEdge(Grain g, vec3 n) {
    const vec3 along = g.off - n * Dot(g.off, n);
    return Div(g.at.x, max(0.02f, Length(along)));
}
#undef BY_SHIFT
#undef BY_CELL
#undef BY_NUMBER
#undef EVERY
#undef CELL_HASH
#undef ITS_RAND
