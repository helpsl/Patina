// The rest of what a material's expressions read (nodes.glsl): the texel being worked out, the maps, the parameters.
uniform ivec2 uLayers[kMapCount];      // each map's layer, and its layer with the placement neutral (-1: 0 everywhere)
uniform vec4 uUniforms[kUniformCount];
uniform vec4 uNoises[2 * kNoiseCount]; // frequency and scales; octaves and stretch
uniform uvec2 uSalts[kNoiseCount];
uniform highp usampler2D tImages;     // the host's (image.glsl)
uint ImageWord(uint i) { return texelFetch(tImages, ListAt(i), 0).x; }

vec3 cPosition;
vec3 cNormal;
uint cIndex;
float cTexel;
int cBand;
bool cPoint;        // the noise as it is at the point, not faded for the texel
bool cNeutral;
void Here(uint idx) {
    cIndex = idx;
    cBand = 0;
    cPoint = false;
    cPosition = PositionOf(idx);
    vec4 n = texelFetch(tNormal, PlaceOf(idx), 0);
    cNormal = n.xyz;
    cTexel = n.w;
}
vec3 uv_() { return vec3(texelFetch(tUv, PlaceOf(cIndex), 0).xy, 0.0); }
float uniform_(const int i) { return uUniforms[i / 4][i % 4]; }
float LayerOf(int layer, uint idx) { return layer < 0 ? 0.0 : texelFetch(tMaps, ivec3(PlaceOf(idx), layer), 0).x; }
float WideShare(const int band) { return P.wide[band]; }
float MapAt(const int i) { return LayerOf(cNeutral ? uLayers[i].y : uLayers[i].x, cIndex); }

struct NoiseCall {
    float frequency, scale[3];
    uvec2 salt;
    float octaves, stretch;
};
NoiseCall NoiseAt(uint i) {
    vec4 a = uNoises[2u * i], b = uNoises[2u * i + 1u];
    return NoiseCall(a.x, float[3](a.y, a.z, a.w), uSalts[i], b.x, b.y);
}
