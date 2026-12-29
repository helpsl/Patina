// What is round each texel (neighbours.glsl).
layout(location = 0) out vec4 oMap;
layout(location = 1) out vec4 oSecond;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    vec2 r = ChartOf(idx) < 0 ? vec2(0) : RoundIt(PositionOf(idx), NormalOf(idx), uPerCell, uRadius, uMask);
    oMap = vec4(r.x, 0, 0, 0);
    oSecond = vec4(r.y, 0, 0, 0);
}
