// What a material's expressions can call (expr.cpp's nodes, noise.hpp): spirv_graph.cpp writes the calls. Places are
// kept in double, so a fine noise's cells are the CPU's; the hashes are the CPU's bit for bit; the rest is in float.
// Parameters are const: passed by value, which the written calls rely on.

// The texel being worked out.
dvec3 cPosition;
vec3 cNormal;
uint cIndex;
float cTexel;       // metres a texel, the share one sample covers
bool cNeutral;      // read the maps as they are with the placement neutral

void Here(uint idx) {
    cIndex = idx;
    cPosition = dvec3(PositionOf(idx));
    cNormal = NormalOf(idx);
    cTexel = F1(P.chartTexel).v[ChartOf(idx)] / float(P.samples);
}

dvec3 position_() { return cPosition; }
vec3 normal_() { return cNormal; }
dvec3 uv_() { return dvec3(F2(P.uv).v[cIndex], 0); }
dvec3 stock_() {
    const dvec3 p = cPosition - dvec3(P.stockFrom[0], P.stockFrom[1], P.stockFrom[2]);
    dvec3 r;
    for (int k = 0; k < 3; ++k)
        r[k] = P.stockAt[k] + (P.stockTurn[3 * k] * p.x + P.stockTurn[3 * k + 1] * p.y + P.stockTurn[3 * k + 2] * p.z) * P.stockScale;
    return r;
}
vec3 stockNormal_() {
    vec3 r;
    for (int k = 0; k < 3; ++k)
        r[k] = float(P.stockTurn[3 * k]) * cNormal.x + float(P.stockTurn[3 * k + 1]) * cNormal.y + float(P.stockTurn[3 * k + 2]) * cNormal.z;
    return r;
}
float uniform_(const int i) { return F1(P.uniforms).v[i]; }
double uniformD_(const int i) { return D1(P.uniformsD).v[i]; }
float map_(const int i) {
    const uint64_t at = cNeutral ? P.neutral[i] : P.maps[i];
    return at == 0UL ? 0 : F1(at).v[cIndex];
}

float smooth_(const float e0, const float e1, const float x) { return Smooth(e0, e1, x); }
float smoothD_(const double e0, const double e1, const double x) {
    const float t = Clamp01(float(x - e0) / float(e1 - e0));
    return t * t * (3 - 2 * t);
}
float pow_(const float a, const float b) {
    if (b == 0) return 1;
    if (a == 0) return 0;
    const float r = pow(abs(a), b);
    return a > 0 ? r : floor(b) != b ? 0.0 / 0.0 : mod(b, 2.0) != 0 ? -r : r;
}
// (a hash made of one's far digits needs all of a double's)
double sinD_(const double x) { return SinD(x); }
double cosD_(const double x) { return CosD(x); }
float sin_(const double x) { return SinTurns(x * kPerRadian); }
float cos_(const double x) { return CosTurns(x * kPerRadian); }
// (an angle in float is good to a float: no need of double)
float sinf_(const float x) { return sin_(double(x)); }
float cosf_(const float x) { return cos_(double(x)); }
float atan2_(const double yd, const double xd) {
    const double most = max(abs(xd), abs(yd));
    if (most == 0)
        return 0;
    const float x = float(xd / most), y = float(yd / most);
    // the smaller over the larger, halved in angle once, then the series
    const float ax = abs(x), ay = abs(y);
    const float t = min(ax, ay), h = t / (1 + sqrt(1 + t * t)), h2 = h * h;
    float r = 2 * h * (1 + h2 * (-1.0 / 3 + h2 * (1.0 / 5 + h2 * (-1.0 / 7 + h2 * (1.0 / 9 + h2 * (-1.0 / 11 + h2 * (1.0 / 13 - h2 / 15)))))));
    if (ay > ax) r = 1.57079632679 - r;
    if (x < 0) r = 3.14159265359 - r;
    return y < 0 ? -r : r;
}

float ValueNoise(dvec3 p, uint64_t seed) {
    const dvec3 f = floor(p);
    const vec3 r = vec3(p - f), t = r * r * r * (r * (r * 6 - 15) + 10);
    const i64vec3 i = i64vec3(f);
    float c[8];
    [[unroll]] for (int z = 0; z < 2; ++z) {
        const uint64_t hz = Mix64(uint64_t(i.z + z));
        [[unroll]] for (int y = 0; y < 2; ++y) {
            const uint64_t hy = Mix64(uint64_t(i.y + y) ^ hz);
            [[unroll]] for (int x = 0; x < 2; ++x)
                c[4 * z + 2 * y + x] = Unit(Mix64(seed ^ Mix64(uint64_t(i.x + x) ^ hy)));
        }
    }
    return Mix(Mix(Mix(c[0], c[1], t.x), Mix(c[2], c[3], t.x), t.y), Mix(Mix(c[4], c[5], t.x), Mix(c[6], c[7], t.x), t.y), t.z);
}
float Fbm(dvec3 p, double frequency, int octaves, uint64_t seed, float texel) {
    float sum = 0, amp = 1, norm = 0;
    for (int o = 0; o < octaves; ++o) {
        p = dvec3(p.x * 0.8lf + p.z * 0.6lf, p.y, -p.x * 0.6lf + p.z * 0.8lf);
        const float keep = texel > 0 ? clamp((1 / (float(frequency) * texel) - 2) / 2, 0.0, 1.0) : 1.0;
        sum += amp * (keep > 0 ? keep * ValueNoise(p * frequency, seed + uint64_t(o) * 7919UL) + (1 - keep) * 0.5 : 0.5);
        norm += amp;
        amp *= 0.5;
        frequency *= 2.03lf;
    }
    return sum / norm;
}
// A material's fbm()'s, all in one loop: a call each would be inlined each, and a material of thirty of them takes the
// driver minutes to compile. (One whose arguments are worked out texel by texel is a call: fbm_, fbm6_.)
const uint kNoises = 64;
float cNoise[kNoises];
void Noises() {
    for (uint i = 0; i < P.noiseCount; ++i) {
        const NoiseCall n = NoiseRef(P.noises).v[i];
        cNoise[i] = Fbm(cPosition * dvec3(n.scale[0], n.scale[1], n.scale[2]), n.frequency, int(n.octaves), P.seed ^ n.salt, cTexel / n.stretch);
    }
}
float noiseMade_(const int i) { return cNoise[i]; }
float fbm_(const double frequency, const float octaves, const uint64_t salt) {
    return Fbm(cPosition, frequency, int(octaves), P.seed ^ salt, cTexel);
}
float fbm6_(const double frequency, const float octaves, const uint64_t salt, const double sx, const double sy, const double sz) {
    const float stretch = float(max(max(abs(sx), abs(sy)), abs(sz)));
    return Fbm(cPosition * dvec3(sx, sy, sz), frequency, int(octaves), P.seed ^ salt, cTexel / stretch);
}
float noise_(const dvec3 p, const double frequency, const float octaves, const uint64_t salt) {
    const dvec3 q = dvec3(0.36lf * p.x + 0.48lf * p.y - 0.8lf * p.z, -0.8lf * p.x + 0.6lf * p.y,
                          0.48lf * p.x + 0.64lf * p.y + 0.6lf * p.z);
    return Fbm(q, frequency, int(octaves), Mix64(salt), cTexel);
}
float wave_(const dvec3 p, const double fx, const double fy, const double fz) {
    const vec3 f = vec3(fx, fy, fz);
    const float into = dot(f, cNormal), along = sqrt(max(0.0, dot(f, f) - into * into));
    const float keep = cTexel > 0 && along > 0 ? clamp((1 / (along * cTexel) - 2) / 2, 0.0, 1.0) : 1.0;
    return keep > 0 ? keep * CosTurns(p.x * fx + p.y * fy + p.z * fz) : 0.0;
}
vec2 specks_(const double cell, const float density, const uint64_t salt) {
    const uint64_t seed = P.seed ^ salt;
    const dvec3 u = cPosition / cell, f = floor(u);
    const vec3 r = vec3(u - f);   // in cells, from the cell's corner
    const i64vec3 c = i64vec3(f);
    vec2 best = vec2(0);
    for (int z = -1; z <= 1; ++z) {
        const uint64_t hz = Mix64(uint64_t(c.z + z));
        for (int y = -1; y <= 1; ++y) {
            const uint64_t hy = Mix64(uint64_t(c.y + y) ^ hz);
            for (int x = -1; x <= 1; ++x) {
                const uint64_t state = Mix64(seed ^ Mix64(uint64_t(c.x + x) ^ hy));
                if (Unit(Mix64(state)) > density)
                    continue;
                const vec3 at = vec3(x + Unit(Mix64(state + 1UL)), y + Unit(Mix64(state + 2UL)), z + Unit(Mix64(state + 3UL)));
                const float size = Unit(Mix64(state + 4UL));
                const float d = length(r - at) / (0.06 + 0.3 * size * size * size);
                const float v = 1 - Smooth(0.75, 1.0, d);
                if (v > best.x)
                    best = vec2(v, size > 0.7 ? 1 - Smooth(0.2, 0.6, d) : 0);
            }
        }
    }
    return best;
}
// (in double: materials make angles and places of it)
double rand_(const double x, const uint64_t salt) { return Unit64(Mix64(Mix64(salt) ^ Mix64(uint64_t(int64_t(floor(x))) ^ Mix64(Mix64(0UL))))); }
// (in double throughout, as on the CPU: its index and heights are made into places again)
dvec3 layers_(const double z, const double thickness, const double vary, const uint64_t salt) {
    const uint64_t seed = Mix64(salt);
    double i = floor(z / thickness);
#define FOOT(n) ((n + 0.98lf * vary * (Unit64(Mix64(seed ^ Mix64(uint64_t(int64_t(n)) ^ Mix64(Mix64(0UL))))) - 0.5lf)) * thickness)
    double a = FOOT(i), b = FOOT(i + 1);
    if (z < a)
        i -= 1, b = a, a = FOOT(i);
    else if (z >= b)
        i += 1, a = b, b = FOOT(i + 1);
    return dvec3(i, (z - a) / (b - a), b - a);
}
struct Grain {
    vec3 at;      // edge, time, id
    vec3 local;
    double id;    // (whole: materials take rand(id * 9973), where a float falls into the next number now and then)
};
Grain grains_(const dvec3 p, const double size, const uint64_t salt, const float start, const vec3 speed, const float facet) {
    // (in cells; facet < 0: no shape of its own)
    const uint64_t seed = Mix64(salt);
    const dvec3 u = p / size, f = floor(u);
    const vec3 r = vec3(u - f);
    const i64vec3 c = i64vec3(f);
    float best = 1e30, second = 1e30;
    uint64_t id = 0UL;
    vec3 local = vec3(0);
    const bool turned = facet >= 0;
    const float soonest = turned ? 1 - 0.4227 * facet : 1;
    for (int ring = 0; ring <= 3; ++ring)
        for (int k = 0; k < 27; ++k) {
            const ivec3 d = ivec3(k % 3 - 1, k / 3 % 3 - 1, k / 9 - 1), away = abs(d);
            if (away.x + away.y + away.z != ring)
                continue;
            const vec3 gap = mix(mix(vec3(0), r, lessThan(d, ivec3(0))), 1 - r, greaterThan(d, ivec3(0)));
            if (second < 1e30 && dot(gap, gap) * soonest * soonest >= second * second)
                continue;
            const uint64_t state =
                Mix64(seed ^ Mix64(uint64_t(c.x + d.x) ^ Mix64(uint64_t(c.y + d.y) ^ Mix64(uint64_t(c.z + d.z)))));
            vec3 l = r - (vec3(d) + vec3(Unit(Mix64(state)), Unit(Mix64(state + 1UL)), Unit(Mix64(state + 2UL))));
            const float begun = Unit(Mix64(state + 3UL)) * start, straight = length(l);
            if (begun + straight * soonest >= second)
                continue;
            float reach = straight;
            if (turned) {
                const float w = Unit(Mix64(state + 5UL)), s = sqrt(1 - w), t = sqrt(w);
                const double a = Unit64(Mix64(state + 6UL)), b = Unit64(Mix64(state + 7UL));
                const vec4 q = vec4(s * SinTurns(a), s * CosTurns(a), t * SinTurns(b), t * CosTurns(b));
                l = l + 2 * cross(q.xyz, cross(q.xyz, l) + q.w * l);
                const vec3 e = l / speed;
                reach = Mix(length(e), max(max(abs(e.x), abs(e.y)), abs(e.z)), facet);
            }
            const float time = begun + reach;
            if (time < best) {
                second = best;
                best = time, id = Mix64(state + 4UL), local = l;
            } else if (time < second)
                second = time;
        }
    const float metres = float(size);
    return Grain(vec3(0.5 * (second - best) * metres, best * metres, Unit(id)), local * metres, Unit64(id));
}

// Called by the bodies the graph's code replaces, so the compiler keeps everything it may call.
float KeepNodes() {
    const uint64_t one = 1UL;
    const Grain g = grains_(cPosition, 1.0lf, one, 1.0, vec3(1), 1.0);
    const vec3 v = vec3(position_() + uv_() + stock_()) + normal_() + stockNormal_() + vec3(layers_(1.0lf, 1.0lf, 1.0lf, one)) + g.at + g.local + float(g.id);
    const vec2 s = specks_(1.0lf, 1.0, one);
    return v.x + v.y + v.z + uniform_(0) + float(uniformD_(0)) + map_(0) + smooth_(0, 1, 0.5) + smoothD_(0, 1, 0.5) + pow_(1, 1) + sin_(1.0lf) +
           cos_(1.0lf) + sinf_(1) + float(sinD_(1.0lf) + cosD_(1.0lf)) + noiseMade_(0) + cosf_(1) + atan2_(1.0lf, 1.0lf) + fbm_(1.0lf, 1, one) + fbm6_(1.0lf, 1, one, 1.0lf, 1.0lf, 1.0lf) +
           noise_(cPosition, 1.0lf, 1, one) + wave_(cPosition, 1.0lf, 1.0lf, 1.0lf) + s.x + s.y + float(rand_(1.0lf, one));
}
