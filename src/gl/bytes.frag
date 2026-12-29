// A band of an image of the material's, as 8 bits. uWhat: 0 as it is, 1 its first three (and 1), 2 a number's own 32 bits.
uniform highp sampler2D tSource;
uniform int uWhat, uFirstRow;
void main() {
    ivec2 at = ivec2(gl_FragCoord.xy) - uOrigin;
    oBytes = vec4(0);
    if (ChartOf(uint(at.y) * P.width + uint(at.x)) < 0)
        return;
    vec4 v = texelFetch(tSource, at - ivec2(0, uFirstRow), 0);
    if (uWhat == 2) {
        uint b = floatBitsToUint(Clamp01(v.x));
        oBytes = vec4(b & 255u, b >> 8 & 255u, b >> 16 & 255u, b >> 24) * (1.0 / 255.0);
    } else
        oBytes = Bytes(uWhat == 1 ? vec4(v.xyz, 1) : v);
}
