// An expression at each texel inside its face, and which those are, for the gutter.
layout(location = 0) out float oMap;
layout(location = 1) out uint oRing;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    oRing = InsideFace(idx) ? 1u : 0u;
    oMap = oRing != 0u ? Density(idx) : 0.0;
}
