// Each stroke of the branches, worked out once (a list, uStrokes long): those of tree s at s, s + uTrees...
uniform uint uStrokes, uTrees;
uniform uvec2 uStream;
uniform vec3 uTheWay;
uniform float uLeast, uMost, uTurn, uWidth, uWander, uSpread, uSide;
uniform int uSplits, uTwigs;
layout(location = 0) out vec4 oFrom;   // x, y, angle, length
layout(location = 1) out vec4 oRest;   // bend, how early, its stem's length, the steps drawn
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint n = at.y * 2048u + at.x;
    oFrom = oRest = vec4(0);
    if (n >= uStrokes)
        return;
    Branch k = BranchOf(n % uTrees, int(n / uTrees), uStream, BranchKind(uTheWay, uLeast, uMost, uTurn, uWidth, uWander, uSpread, uSide, uSplits, uTwigs));
    oFrom = vec4(k.line.x, k.line.y, k.line.angle, k.line.len);
    oRest = vec4(k.line.bend, k.early, k.whole, float(StrokeSteps(k.line)));
}
