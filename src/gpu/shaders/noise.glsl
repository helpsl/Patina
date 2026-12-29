// The noises and patterns a material can call, one text for C++, Vulkan and WebGL2 (arithmetic.glsl says how).
// In 3D (scene space, metres): the patterns run on across faces and parts because they are looked up where the texel
// is on the solid, not where it is in the texture. The hashes are of 64 bits, a draw from one its first 24.

// Value noise, 0..1, smooth between the integer lattice.
SHARED float ValueNoise(vec3 p, uint64_t seed) {
    const vec3 f = floor(p), r = p - f;
    const vec3 t = r * r * r * (r * (r * 6.0f - 15.0f) + 10.0f);
    const int ix = int(f.x), iy = int(f.y), iz = int(f.z);
    float c[8];
    UNROLL for (int z = 0; z < 2; ++z) {
        const uint64_t hz = Mix64(Wide(iz + z));
        UNROLL for (int y = 0; y < 2; ++y) {
            const uint64_t hy = Mix64(Wide(iy + y) ^ hz);
            UNROLL for (int x = 0; x < 2; ++x)
                c[4 * z + 2 * y + x] = Unit(Mix64(seed ^ Mix64(Wide(ix + x) ^ hy)));
        }
    }
    return Mix(Mix(Mix(c[0], c[1], t.x), Mix(c[2], c[3], t.x), t.y), Mix(Mix(c[4], c[5], t.x), Mix(c[6], c[7], t.x), t.y), t.z);
}
// Octaves of it, the first at `frequency` cycles per metre. 0..1, mean 0.5. Octaves finer than the texels can hold (a
// wavelength under 2 texels: each texel would get an unrelated value, and a mask thresholded from them comes out in
// blocks) are faded to their mean, fully from 4 texels down. `texel`: metres per texel, divided by the axes' largest
// scale; 0 keeps every octave.
SHARED float Fbm(vec3 at, float first, int octaves, uint64_t seed, float texel) {
    vec3 p = at;
    float sum = 0.0f, amp = 1.0f, norm = 0.0f, frequency = first;
    for (int o = 0; o < octaves; ++o) {
        // a turn between octaves keeps the lattice from lining up
        p = vec3(p.x * 0.8f + p.z * 0.6f, p.y, p.z * 0.8f - p.x * 0.6f);
        const float keep = texel > 0.0f ? Clamp01((Div(1.0f, frequency * texel) - 2.0f) * 0.5f) : 1.0f;
        sum += amp * (keep > 0.0f ? keep * ValueNoise(p * frequency, Plus(seed, o * 7919)) + (1.0f - keep) * 0.5f : 0.5f);
        norm += amp;
        amp *= 0.5f;
        frequency *= 2.03f;
    }
    return Div(sum, norm);
}
// It at a point in a solid, turned first: the lattice's planes along no face a block is likely cut to.
SHARED float SolidNoise(vec3 p, float frequency, int octaves, uint64_t salt, float texel) {
    const vec3 q = vec3(0.36f * p.x + 0.48f * p.y - 0.8f * p.z, -0.8f * p.x + 0.6f * p.y, 0.48f * p.x + 0.64f * p.y + 0.6f * p.z);
    return Fbm(q, frequency, octaves, Mix64(salt), texel);
}
// A cosine of f cycles a metre, faded where the texels can't hold the cycles met along the surface (normal n): straight
// into it there are none.
SHARED float WaveAt(vec3 p, vec3 f, vec3 n, float texel) {
    const float into = Dot(f, n), along = Root(max(0.0f, Dot(f, f) - into * into));
    const float keep = texel > 0.0f && along > 0.0f ? Clamp01((Div(1.0f, along * texel) - 2.0f) * 0.5f) : 1.0f;
    return keep > 0.0f ? keep * CosTurns(Dot(p, f)) : 0.0f;
}
// Scattered chips: in each cell of a 3D grid, with chance `density`, a chip of random size at a random point. How deep
// into the nearest chip p is, 0..1, and whether it is a big one, through to the metal.
SHARED vec2 Specks(vec3 p, float cell, float density, uint64_t seed) {
    const vec3 u = Div3(p, cell), f = floor(u), r = u - f;   // in cells, from the cell's corner
    const int cx = int(f.x), cy = int(f.y), cz = int(f.z);
    vec2 best = vec2(0.0f, 0.0f);
    for (int z = -1; z <= 1; ++z) {
        const uint64_t hz = Mix64(Wide(cz + z));
        for (int y = -1; y <= 1; ++y) {
            const uint64_t hy = Mix64(Wide(cy + y) ^ hz);
            for (int x = -1; x <= 1; ++x) {
                const uint64_t state = Mix64(seed ^ Mix64(Wide(cx + x) ^ hy));
                if (Unit(Mix64(state)) > density)
                    continue;
                const vec3 at = vec3(float(x) + Unit(Mix64(Plus(state, 1))), float(y) + Unit(Mix64(Plus(state, 2))), float(z) + Unit(Mix64(Plus(state, 3))));
                const float size = Unit(Mix64(Plus(state, 4)));
                const float d = Div(Length(r - at), 0.06f + 0.3f * size * size * size);
                const float v = 1.0f - Smooth(0.75f, 1.0f, d);
                if (v > best.x)
                    best = vec2(v, size > 0.7f ? 1.0f - Smooth(0.2f, 0.6f, d) : 0.0f);
            }
        }
    }
    return best;
}
// A number's own random number.
SHARED float RandAt(float x, uint64_t seed) { return Unit(Mix64(seed ^ Mix64(Wide(int(floor(x))) ^ Mix64(Mix64(kZero64))))); }
// Layers laid one on another along z, about `thickness` each; `vary` 0 all the same, 1 from nearly nothing to twice
// that. Its number (whole, up along z), how far up it (0 at its foot to 1 at its top), its thickness.
SHARED float LayerFoot(float i, float thickness, float vary, uint64_t seed) { return (i + 0.98f * vary * (RandAt(i, seed) - 0.5f)) * thickness; }
SHARED vec3 LayerAt(float z, float thickness, float vary, uint64_t seed) {
    float i = floor(Div(z, thickness));
    float a = LayerFoot(i, thickness, vary, seed), b = LayerFoot(i + 1.0f, thickness, vary, seed);
    if (z < a) {
        i = i - 1.0f;
        b = a;
        a = LayerFoot(i, thickness, vary, seed);
    } else if (z >= b) {
        i = i + 1.0f;
        a = b;
        b = LayerFoot(i + 1.0f, thickness, vary, seed);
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
};
SHARED float GapTo(float r, int d) { return d < 0 ? r : d > 0 ? 1.0f - r : 0.0f; }   // to the cells beside, along an axis
SHARED Grain GrainAt(vec3 p, float size, uint64_t seed, float start, vec3 speed, float facet) {
    // (in cells)
    const vec3 u = Div3(p, size), f = floor(u), r = u - f;
    const int cx = int(f.x), cy = int(f.y), cz = int(f.z);
    float best = 1e30f, second = 1e30f;
    uint64_t id = kZero64;
    vec3 local = vec3(0.0f, 0.0f, 0.0f);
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
            const uint64_t state = Mix64(seed ^ Mix64(Wide(cx + dx) ^ Mix64(Wide(cy + dy) ^ Mix64(Wide(cz + dz)))));
            vec3 l = r - vec3(float(dx) + Unit(Mix64(state)), float(dy) + Unit(Mix64(Plus(state, 1))), float(dz) + Unit(Mix64(Plus(state, 2))));
            const float begun = Unit(Mix64(Plus(state, 3))) * start, straight = Length(l);
            if (begun + straight * soonest >= second)
                continue;
            float reach = straight;
            if (turned) {
                // a random turn (Shoemake's quaternion)
                const float w = Unit(Mix64(Plus(state, 5))), a = Unit(Mix64(Plus(state, 6))), b = Unit(Mix64(Plus(state, 7)));
                const float s = Root(1.0f - w), t = Root(w);
                const float qx = s * SinTurns(a), qy = s * CosTurns(a), qz = t * SinTurns(b), qw = t * CosTurns(b);
                l = vec3((1.0f - 2.0f * (qy * qy + qz * qz)) * l.x + 2.0f * (qx * qy - qz * qw) * l.y + 2.0f * (qx * qz + qy * qw) * l.z,
                         2.0f * (qx * qy + qz * qw) * l.x + (1.0f - 2.0f * (qx * qx + qz * qz)) * l.y + 2.0f * (qy * qz - qx * qw) * l.z,
                         2.0f * (qx * qz - qy * qw) * l.x + 2.0f * (qy * qz + qx * qw) * l.y + (1.0f - 2.0f * (qx * qx + qy * qy)) * l.z);
                const vec3 e = vec3(Div(l.x, speed.x), Div(l.y, speed.y), Div(l.z, speed.z));
                reach = Mix(Length(e), max(max(abs(e.x), abs(e.y)), abs(e.z)), facet);
            }
            const float time = begun + reach;
            if (time < best) {
                second = best;
                best = time;
                id = Mix64(Plus(state, 4));
                local = l;
            } else if (time < second)
                second = time;
        }
    return Grain(vec3(0.5f * (second - best) * size, best * size, Unit(id)), local * size);
}
