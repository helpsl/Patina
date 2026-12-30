// A ring of the texels round each chart (gutter.glsl): a map, and the ring that set each texel and 1.
uniform highp sampler2D tValues;
uniform highp usampler2D tRings;
uniform uint uRing;
vec2 ValuesAt(uint i) { return texelFetch(tValues, PlaceOf(i), 0).xx; }
uint SetAt(uint i) { return texelFetch(tRings, PlaceOf(i), 0).x; }
//@ gutter.glsl
layout(location = 0) out float oMap;
layout(location = 1) out uint oRing;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    oMap = texelFetch(tValues, ivec2(at), 0).x;
    oRing = SetAt(idx);
    if (oRing != 0u || ChartOf(idx) < 0)
        return;
    vec3 v = FromBeside(idx, at, uRing);
    if (v.z > 0.0) {
        oMap = v.x;
        oRing = uRing + 1u;
    }
}
