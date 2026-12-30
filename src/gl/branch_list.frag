// Each stroke that there may be, worked out once.
uniform highp usampler2D tList;        // its tree, its number in it, where in the list what it leaves is
uniform uint uStrokes;
uniform uvec2 uStream;
uniform BranchKind uKind;
layout(location = 0) out vec4 oFrom;   // x, y, angle, length
layout(location = 1) out vec4 oRest;   // bend, how early, how early when its time is up, how far along what it leaves
layout(location = 2) out uvec4 oWhole; // its own number, its steps, those of what it leaves, its face + 1
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    oFrom = oRest = vec4(0);
    oWhole = uvec4(0u);
    if (at.y * kListWidth + at.x >= uStrokes)
        return;
    uvec4 which = texelFetch(tList, ivec2(at), 0);
    Branch k = BranchOf(which.x, int(which.y), uStream, uKind);
    oFrom = vec4(k.x, k.y, k.angle, k.len);
    oRest = vec4(k.bend, k.early, k.until, k.from);
    oWhole = uvec4(k.own, uint(k.steps), uint(k.left), uint(k.face + 1));
}
