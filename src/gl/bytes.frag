// A band of an image of the material's, as 8 bits. OPAQUE: its first three. EXTRA: the two after its first.
uniform highp sampler2D tSource;
uniform int uFirstRow;
void main() {
    ivec2 at = ivec2(gl_FragCoord.xy) - uOrigin;
    oBytes = vec4(0);
    if (ChartOf(uint(at.y) * P.width + uint(at.x)) < 0)
        return;
    vec4 v = texelFetch(tSource, at - ivec2(0, uFirstRow), 0);
#ifdef OPAQUE
    v.w = 1.0;
#endif
#ifdef EXTRA
    v = vec4(v.yz, 0, 1);
#endif
    oBytes = Bytes(v);
}
