// How many steps each stroke of a level has before it comes to another.
uniform highp usampler2D tFree;           // those with nothing in the way
uniform uint uEnd;                        // of the list, from uFirst
layout(location = 0) out uint oSteps;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint n = at.y * kListWidth + at.x;
    if (n < uFirst || n >= uEnd)
        discard;
    NodesOf(n);
    oSteps = texelFetch(tFree, ivec2(at), 0).x > 0u ? uint(StepsTaken(Listed(n))) : 0u;
}
