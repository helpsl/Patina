// Each candidate of the scratches, worked out once: the stroke and how many pieces it is drawn in (a list, uStrokes long).
uniform uint uStrokes;
uniform uvec2 uStream;
uniform float uSweep;
layout(location = 0) out vec4 oFrom;   // x, y, angle, length
layout(location = 1) out vec2 oRest;   // bend, depth
layout(location = 2) out uint oPieces;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint s = at.y * kListWidth + at.x;
    oFrom = vec4(0);
    oRest = vec2(0);
    oPieces = 0u;
    if (s >= uStrokes)
        return;
    Stroke k = StrokeOf(s, uStream, uSweep);
    oFrom = vec4(k.x, k.y, k.angle, k.len);
    oRest = vec2(k.bend, k.depth);
    oPieces = uint(k.pieces);
}
