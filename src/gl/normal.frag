// The normals from the heights (normal.glsl): HALVES: for the fill; else as 8 bits.
uniform highp sampler2D tHeight;
float HeightAt(uint i) { return texelFetch(tHeight, PlaceOf(i), 0).x; }
//@ normal.glsl
#ifdef HALVES
layout(location = 0) out vec4 oHalves;
const ivec2 uOrigin = ivec2(0);
#endif
void main() {
    uvec2 at = uvec2(ivec2(gl_FragCoord.xy) - uOrigin);
    uint idx = at.y * P.width + at.x;
    vec4 v = vec4(0);
    if (ChartOf(idx) >= 0)
        v = vec4(NormalFrom(idx, at, texelFetch(tNormal, ivec2(at), 0).w), 1);
#ifdef HALVES
    oHalves = vec4(ToHalf(v.x), ToHalf(v.y), ToHalf(v.z), ToHalf(v.w));
#else
    oBytes = Bytes(v);
#endif
}
