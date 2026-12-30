// What is round each texel (neighbours.glsl).
layout(location = 0) out float oMap;
layout(location = 1) out float oSecond;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    vec2 r = ChartOf(idx) < 0 ? vec2(0) : RoundIt(PositionOf(idx), NormalOf(idx), uPerCell, uRadius, uMask);
    oMap = r.x;
    oSecond = r.y;
}
