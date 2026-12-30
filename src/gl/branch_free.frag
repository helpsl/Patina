// How many steps each stroke of a level has where nothing is in its way.
uniform highp usampler2D tList, tSteps;   // tSteps: those drawn of the levels before
uniform uint uEnd;                        // of the list, from uFirst
layout(location = 0) out uint oSteps;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint n = at.y * kListWidth + at.x;
    if (n < uFirst || n >= uEnd)
        discard;
    uvec4 which = texelFetch(tList, ivec2(at), 0);
    NodesOf(n);
    Branch k = Listed(n);
    bool there = k.steps > 0 && (which.y == 0u || k.from * float(k.left) < float(texelFetch(tSteps, ListAt(which.z), 0).x));   // (what it leaves got that far)
    oSteps = there ? uint(StepsFree(k)) : 0u;
}
