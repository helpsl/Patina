// What the measures and the generators work out, one text for C++, Vulkan and WebGL2 (arithmetic.glsl says how).
SHARED vec3 Cross(vec3 a, vec3 b) { return vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
SHARED vec3 Normalised(vec3 a) {
    const float l = Length(a);
    return l > 0.0f ? a * Div(1.0f, l) : vec3(0.0f, 0.0f, 1.0f);
}
// By a turn's rows.
SHARED vec3 Turn(vec3 x, vec3 y, vec3 z, vec3 v) { return vec3(Dot(x, v), Dot(y, v), Dot(z, v)); }
// Where a pose (a turn's rows, a scale, a place) puts a point.
SHARED vec3 PosePoint(vec3 x, vec3 y, vec3 z, float scale, vec3 at, vec3 p) { return Turn(x, y, z, p * scale) + at; }
// At right angles to n.
SHARED vec3 Aside(vec3 n) { return Normalised(abs(n.x) < 0.9f ? vec3(0.0f, n.z, -n.y) : vec3(-n.z, 0.0f, n.x)); }
// Two draws as one of the normal distribution.
SHARED float Gauss(float u, float v) { return Root(-1.38629436f * Log2(max(2.98023224e-8f, u))) * CosTurns(v); }
const float kShare = 1048576.0f;   // the shares they are sums of

// ---- triangles in the atlas, texels

SHARED float Cross2(vec2 a, vec2 b) { return a.x * b.y - a.y * b.x; }
struct Near {
    vec3 weights;   // the corners'
    float apart;
};
// The point of the side from a to b nearest the origin: how far along, how far off.
SHARED vec2 NearSide(vec2 a, vec2 b) {
    const vec2 ab = b - a;
    const float l2 = ab.x * ab.x + ab.y * ab.y;
    const float t = l2 > 0.0f ? Clamp01(Div(-(a.x * ab.x + a.y * ab.y), l2)) : 0.0f;
    const vec2 q = a + ab * t;
    return vec2(t, Root(q.x * q.x + q.y * q.y));
}
// The point of a triangle nearest the origin (take the texel's centre from its corners first: what is near stays
// exact). 0 apart inside, sides included: no texel falls between two triangles.
SHARED Near NearTriangle(vec2 a, vec2 b, vec2 c) {
    Near best;
    const float wa = Cross2(b, c), wb = Cross2(c, a), wc = Cross2(a, b), area = wa + wb + wc;
    if (area != 0.0f && ((wa >= 0.0f && wb >= 0.0f && wc >= 0.0f) || (wa <= 0.0f && wb <= 0.0f && wc <= 0.0f))) {
        const vec2 ab = b - a, ac = c - a;
        float v = Div(wb, area), w = Div(wc, area);
        // (once more by what is left over: a long triangle's products are too long for a float)
        const vec2 left = a + ab * v + ac * w;
        v = v - Div(Cross2(left, ac), area);
        w = w - Div(Cross2(ab, left), area);
        best.weights = vec3(1.0f - v - w, v, w);
        best.apart = 0.0f;
        return best;
    }
    const vec2 s = NearSide(a, b), t = NearSide(b, c), u = NearSide(c, a);
    best.weights = vec3(1.0f - s.x, s.x, 0.0f);
    best.apart = s.y;
    if (t.y < best.apart) {
        best.weights = vec3(0.0f, 1.0f - t.x, t.x);
        best.apart = t.y;
    }
    if (u.y < best.apart) {
        best.weights = vec3(u.x, 0.0f, 1.0f - u.x);
        best.apart = u.y;
    }
    return best;
}
// From three corners' to a point between them.
SHARED vec3 Between(vec3 a, vec3 b, vec3 c, vec3 weights) { return a + (b - a) * weights.y + (c - a) * weights.z; }

// ---- points over triangles

SHARED float AreaOf(vec3 a, vec3 b, vec3 c) { return 0.5f * Length(Cross(b - a, c - a)); }
// ---- what hands reach, rays

// A mark of hands at a point `from` off its middle.
SHARED float Touch(vec3 from, float radius, float strength) {
    const float r = Div(Length(from), radius), rest = 1.0f - r * r;
    return r < 1.0f ? strength * rest * rest : 0.0f;
}
// How far along a ray a triangle (a corner, and the sides from it) is, between `least` and `most`; -1: not there.
// (Moller-Trumbore)
SHARED float RayTriangle(vec3 origin, vec3 way, vec3 a, vec3 e1, vec3 e2, float least, float most) {
    const vec3 p = Cross(way, e2);
    const float det = Dot(e1, p);
    if (abs(det) < 1.0e-20f)
        return -1.0f;
    const float over = Div(1.0f, det);
    const vec3 s = origin - a;
    const float u = Dot(s, p) * over;
    if (u < 0.0f || u > 1.0f)
        return -1.0f;
    const vec3 q = Cross(s, e1);
    const float v = Dot(way, q) * over;
    if (v < 0.0f || u + v > 1.0f)
        return -1.0f;
    const float t = Dot(e2, q) * over;
    return t > least && t < most ? t : -1.0f;
}

// ---- points hashed by cell (a cell a little wider than what is looked for, so that is in the 27 round it)

SHARED float PerCell(float radius) { return Div(1.0f, radius * 1.001f); }
SHARED uint BucketOf(int x, int y, int z, uint mask) {
    uint h = (uint(x) * 0x8da6b343u) ^ (uint(y) * 0xd8163841u) ^ (uint(z) * 0xcb1ab31fu);
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    return h & mask;
}

// ---- which way it faces

// The cosine between a normal and a way; `side`: 1 less its size.
SHARED float Facing(vec3 n, vec3 way, bool side) {
    const float d = Dot(n, way);
    return side ? 1.0f - abs(d) : d;
}

// ---- water

// Each texel's share of water spread over a radius: a cone's, whose volume is pi r^2 / 3.
SHARED float SpreadShare(float water, float h, float radius) { return Div(water * 3.0f * h * h, 3.14159265f * radius * radius); }
