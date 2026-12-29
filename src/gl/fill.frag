// The texels not covered, from the image half the size (tSmaller, itself filled). LAST: of the atlas, as 8 bits; else of an
// image in between, with what it has.
uniform highp sampler2D tSmaller;
#ifdef LAST
void main() {
    uvec2 at = uvec2(ivec2(gl_FragCoord.xy) - uOrigin);
    if (ChartOf(at.y * P.width + at.x) >= 0)
        discard;
    oBytes = Bytes(texelFetch(tSmaller, ivec2(at / 2u), 0));
}
#else
uniform highp sampler2D tSource, tCovered;
layout(location = 0) out vec4 oImage;
void main() {
    ivec2 at = ivec2(gl_FragCoord.xy);
    oImage = texelFetch(tCovered, at, 0).x != 0.0 ? texelFetch(tSource, at, 0) : texelFetch(tSmaller, at / 2, 0);
}
#endif
