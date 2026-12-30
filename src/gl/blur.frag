// Each texel the mean of those round it (blur.glsl), and which are set, for the gutter.
layout(location = 0) out float oMap;
layout(location = 1) out uint oRing;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    oMap = 0.0;
    oRing = InsideFace(idx) ? 1u : 0u;
    if (oRing != 0u)
        oMap = Blurred(PositionOf(idx), NormalOf(idx), texelFetch(tValues, PlaceOf(idx), 0).x, uPerCell, uRadius, uMask);
}
