// How open each texel is (exposure.glsl).
uniform uint uRays;
uniform bool uAround;
uniform float uLift, uReach;
layout(location = 0) out vec4 oMap;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    oMap = vec4(ChartOf(idx) < 0 ? 0.0 : Openness(PositionOf(idx), NormalOf(idx), uRays, uAround, uLift, uReach), 0, 0, 0);
}
