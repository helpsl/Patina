// An image half the size each way (smaller.glsl), and which of it is covered. FIRST: of the atlas, covered where there is a chart.
uniform highp sampler2D tSource, tCovered;
uniform ivec2 uSize;   // the source's
ivec2 SourcePlace(uint i) { return ivec2(i % uint(uSize.x), i / uint(uSize.x)); }
vec4 SourceAt(uint i) { return texelFetch(tSource, SourcePlace(i), 0); }
#ifdef FIRST
bool CoveredAt(uint i) { return ChartOf(i) >= 0; }
#else
bool CoveredAt(uint i) { return texelFetch(tCovered, SourcePlace(i), 0).x != 0.0; }
#endif
//@ smaller.glsl
layout(location = 0) out vec4 oImage;
layout(location = 1) out vec4 oCovered;
void main() {
    bool covered;
    oImage = Smaller(uvec2(gl_FragCoord.xy), uint(uSize.x), uint(uSize.y), covered);
    oCovered = vec4(covered ? 1 : 0, 0, 0, 0);
}
