// Each texel the mean of those round it (blur.glsl), and which are set, for the gutter.
layout(location = 0) out vec4 oMap;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    oMap = vec4(0);
    if (InsideFace(idx))
        oMap = vec4(Blurred(PositionOf(idx), NormalOf(idx), texelFetch(tValues, PlaceOf(idx), 0).x, uPerCell, uRadius, uMask), 1, 0, 0);
}
