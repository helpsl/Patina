// A node of each stroke's way.
uniform uint uFirst, uEnd, uStride;   // of the list; nodes a stroke
uniform float uFollow;
layout(location = 0) out vec4 oNode;  // x, y, angle, how early
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint i = at.y * kListWidth + at.x, n = uFirst + i / uStride;
    int last = int(i % uStride);
    oNode = vec4(0);
    if (n >= uEnd)
        return;
    Branch k = Listed(n);
    if (k.steps == 0 || last > BranchLegs(k))
        return;
    Trace(k, uFollow, last);
    oNode = vec4(cNodes[last].x, cNodes[last].y, cNodes[last].angle, cNodes[last].early);
}
