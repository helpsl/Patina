// A band of the placement (or HEIGHT: of the heights; CHART: which chart a texel is of, -1: none, twice, and 1 more inside its face): a number's own 32 bits, 8 a channel, as it is read back in the images' 8 bits.
uniform highp sampler2D tSource;
uniform int uFirstRow;
void main() {
    ivec2 at = ivec2(gl_FragCoord.xy) - uOrigin;
    oBytes = vec4(0);
    int chart = ChartOf(uint(at.y) * P.width + uint(at.x));
#ifndef CHART
    if (chart < 0)
        return;
#endif
#ifdef CHART
    uint b = uint(chart * 2 + int(InsideFace(uint(at.y) * P.width + uint(at.x))));
#elif defined(HEIGHT)
    uint b = floatBitsToUint(texelFetch(tSource, at - ivec2(0, uFirstRow), 0).w);
#else
    uint b = floatBitsToUint(Clamp01(texelFetch(tSource, at - ivec2(0, uFirstRow), 0).x));
#endif
    oBytes = vec4(b & 255u, b >> 8 & 255u, b >> 16 & 255u, b >> 24) * (1.0 / 255.0);
}
