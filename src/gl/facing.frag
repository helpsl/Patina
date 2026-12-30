// How each texel faces (geometry.glsl).
uniform vec3 uWay;
uniform bool uSide;
layout(location = 0) out float oMap;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    oMap = ChartOf(idx) < 0 ? 0.0 : Facing(NormalOf(idx), uWay, uSide);
}
