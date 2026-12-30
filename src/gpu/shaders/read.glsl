// How the material's expressions read the bake, from its buffers. WebGL2's own, from textures: src/gl/read.glsl.
// The texel being worked out.
vec3 cPosition;
vec3 cNormal;
uint cIndex;
float cTexel;       // metres a texel, the share one sample covers
int cBand;          // the band of it (bands.glsl)
bool cPoint;        // the noise as it is at the point, not faded for the texel
bool cNeutral;      // read the maps as they are with the placement neutral

void Here(uint idx) {
    cIndex = idx;
    cBand = 0;
    cPoint = false;
    cPosition = PositionOf(idx);
    cNormal = NormalOf(idx);
    cTexel = F1(P.chartTexel).v[ChartOf(idx)];
}
vec3 uv_() { return vec3(F2(P.uv).v[cIndex], 0); }
float uniform_(const int i) { return F1(P.uniforms).v[i]; }
float WideShare(const int band) { return P.wide[band]; }
float MapAt(const int i) {
    const uint64_t at = cNeutral ? P.neutral[i] : P.maps[i];
    return at == 0UL ? 0 : F1(at).v[cIndex];
}
#include "bands.glsl"
// Whether the placement changes a map at a texel.
bool PlacementAt(uint i, uint idx) {
    return F1(P.maps[i]).v[idx] != (P.neutral[i] == 0UL ? 0 : F1(P.neutral[i]).v[idx]);
}
uint ImageWord(uint i) { return U1(P.images).v[i]; }
#define NoiseAt(i) NoiseRef(P.noises).v[i]
