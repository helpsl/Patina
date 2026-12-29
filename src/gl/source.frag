// An expression at each texel on a face.
layout(location = 0) out vec4 oMap;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    oMap = vec4(InsideFace(idx) ? Density(idx) : 0.0, 0, 0, 0);
}
