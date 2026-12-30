// What a material's expressions can call in a shader, over noise.glsl's functions and what read.glsl has of the texel:
// spirv_graph.cpp writes the calls. Parameters are const: passed by value, which the written calls rely on.

vec3 position_() { return cPosition; }
vec3 normal_() { return cNormal; }
// (StockFrame in expr.cpp)
vec3 StockTurned(vec3 v) {
    return vec3(P.stockTurn[0] * v.x + P.stockTurn[1] * v.y + P.stockTurn[2] * v.z, P.stockTurn[3] * v.x + P.stockTurn[4] * v.y + P.stockTurn[5] * v.z,
                P.stockTurn[6] * v.x + P.stockTurn[7] * v.y + P.stockTurn[8] * v.z);
}
vec3 stock_() {
    return vec3(P.stockAt[0], P.stockAt[1], P.stockAt[2]) + StockTurned(cPosition - vec3(P.stockFrom[0], P.stockFrom[1], P.stockFrom[2])) * P.stockScale;
}
vec3 stockNormal_() { return StockTurned(cNormal); }
float div_(const float a, const float b) { return Div(a, b); }
float sqrt_(const float x) { return Root(x); }
float smooth_(const float e0, const float e1, const float x) { return Smooth(e0, e1, x); }
float pow_(const float a, const float b) { return Pow(a, b); }
float sin_(const float x) { return Sin(x); }
float cos_(const float x) { return Cos(x); }
float atan2_(const float y, const float x) { return Atan2(y, x); }
float NoiseTexel() { return cPoint ? 0.0 : cTexel; }
#ifdef REPEAT
// (repeat.glsl: what is looked up by a point of the part, of its stock, and anywhere else)
Shift ShiftBy(const vec3 u, const vec3 v) { const vec2 at = OnTile(cPosition, P.tileFacing); return Shift(u, v, vec2(Div(at.x, P.tile), Div(at.y, P.tile))); }
Shift PartShift(const vec3 scale) { return ShiftBy(TileAlong(P.tileFacing) * P.tile * scale, TileUp(P.tileFacing) * P.tile * scale); }
Shift StockShift() { return ShiftBy(StockTurned(TileAlong(P.tileFacing) * P.tile) * P.stockScale, StockTurned(TileUp(P.tileFacing) * P.tile) * P.stockScale); }
#define PART_SHIFT(SCALE) , PartShift(SCALE)
#define STOCK_SHIFT , StockShift()
#else
#define PART_SHIFT(SCALE)
#define STOCK_SHIFT
#endif

// A material's fbm()'s, and its noise()'s of the stock, all in one loop: a call each would be inlined each, and a material of
// thirty of them takes the driver minutes to compile. (One whose arguments are worked out texel by texel is a call: fbm_,
// fbm6_, noise_.)
const uint kNoises = 64u;
float cNoise[kNoises];
void Noises() {
    const vec3 solid = SolidTurn(stock_());
    for (uint i = 0u; i < P.noiseCount; ++i) {
        const NoiseCall n = NoiseAt(i);
        const bool ofStock = n.stretch < 0.0;
#ifdef REPEAT
        Shift by = PartShift(vec3(n.scale[0], n.scale[1], n.scale[2]));
        if (ofStock)
            by = SolidShift(StockShift());
#endif
        cNoise[i] = Fbm(ofStock ? solid : cPosition * vec3(n.scale[0], n.scale[1], n.scale[2]), n.frequency, int(n.octaves),
                        ofStock ? Mix64(n.salt) : P.seed ^ n.salt, Div(NoiseTexel(), abs(n.stretch))
#ifdef REPEAT
                        , by
#endif
                        );
    }
}
float noiseMade_(const int i) { return cNoise[i]; }
float fbm_(const float frequency, const float octaves, const uint64_t salt) {
    return Fbm(cPosition, frequency, int(octaves), P.seed ^ salt, NoiseTexel() PART_SHIFT(vec3(1.0, 1.0, 1.0)));
}
float fbm6_(const float frequency, const float octaves, const uint64_t salt, const float sx, const float sy, const float sz) {
    return Fbm(cPosition * vec3(sx, sy, sz), frequency, int(octaves), P.seed ^ salt, Div(NoiseTexel(), max(max(abs(sx), abs(sy)), abs(sz))) PART_SHIFT(vec3(sx, sy, sz)));
}
float noise_(const vec3 p, const float frequency, const float octaves, const uint64_t salt) {
    return SolidNoise(p, frequency, int(octaves), salt, NoiseTexel() STOCK_SHIFT);
}
float wave_(const vec3 p, const float fx, const float fy, const float fz) { return WaveAt(p, vec3(fx, fy, fz), cNormal, cTexel); }
float inside_(const float d, const float rate) { return EdgeOver(d, rate, cTexel); }
float line_(const float d, const float width, const float rate) { return LineOver(d, width, rate, cTexel); }
vec3 image_(const int image, const float x, const float y, const float width) { return ImageColour(ImageOver(image, x, y, width, cTexel)); }
float imageCover_(const int image, const float x, const float y, const float width) { return ImageOver(image, x, y, width, cTexel).w; }
vec2 specks_(const float cell, const float density, const uint64_t salt) { return Specks(cPosition, cell, density, P.seed ^ salt, cNormal, cTexel PART_SHIFT(vec3(1.0, 1.0, 1.0))); }
float rand_(const float x, const uint64_t salt) { return RandAt(x, Mix64(salt)); }
#ifdef REPEAT
// (`noise_` and `grains_`: of what goes on over the tile as the stock does, and of what doesn't change there)
float noiseBy_(const vec3 p, const float frequency, const float octaves, const uint64_t salt, const vec3 u, const vec3 v) {
    return SolidNoise(p, frequency, int(octaves), salt, NoiseTexel(), ShiftBy(u, v));
}
float randEvery_(const float x, const uint64_t salt, const float every) { return RandEvery(x, Mix64(salt), int(every)); }
vec3 layers_(const float z, const float thickness, const float vary, const uint64_t salt) { return LayerAt(z, thickness, vary, Mix64(salt), 0); }
vec3 layersEvery_(const float z, const float thickness, const float vary, const uint64_t salt, const float every) {
    return LayerAt(z, thickness, vary, Mix64(salt), int(every));
}
Grain grains_(const vec3 p, const float size, const uint64_t salt, const float start, const vec3 speed, const float facet) {
    return GrainAt(p, size, Mix64(salt), start, speed, facet, ShiftBy(vec3(0.0, 0.0, 0.0), vec3(0.0, 0.0, 0.0)));
}
Grain grainsBy_(const vec3 p, const float size, const uint64_t salt, const float start, const vec3 speed, const float facet, const vec3 u, const vec3 v) {
    return GrainAt(p, size, Mix64(salt), start, speed, facet, ShiftBy(u, v));
}
#else
vec3 layers_(const float z, const float thickness, const float vary, const uint64_t salt) { return LayerAt(z, thickness, vary, Mix64(salt)); }
Grain grains_(const vec3 p, const float size, const uint64_t salt, const float start, const vec3 speed, const float facet) {
    return GrainAt(p, size, Mix64(salt), start, speed, facet);
}
#endif
float grainEdge_(const Grain g, const vec3 n) { return GrainEdge(g, n); }
