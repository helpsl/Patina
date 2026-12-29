// A ring of the texels round each chart (gutter.glsl): a map, and the ring that set each texel and 1.
uniform highp sampler2D tValues;
uniform uint uRing;
vec2 ValuesAt(uint i) { return texelFetch(tValues, PlaceOf(i), 0).xx; }
uint SetAt(uint i) { return uint(texelFetch(tValues, PlaceOf(i), 0).y); }
//@ gutter.glsl
layout(location = 0) out vec4 oMap;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    oMap = texelFetch(tValues, ivec2(at), 0);
    if (oMap.y != 0.0 || ChartOf(idx) < 0)
        return;
    vec3 v = FromBeside(idx, at, uRing);
    if (v.z > 0.0)
        oMap = vec4(v.x, float(uRing) + 1.0, 0, 0);
}
