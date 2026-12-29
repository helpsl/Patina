// Each candidate of the scratches, worked out once: the stroke and how many of its steps are drawn (a list, uStrokes long).
uniform uint uStrokes;
uniform uvec2 uStream;
uniform float uSweep;
layout(location = 0) out vec4 oFrom;   // x, y, angle, length
layout(location = 1) out vec4 oRest;   // bend, depth, steps, those drawn
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint s = at.y * 2048u + at.x;
    oFrom = oRest = vec4(0);
    if (s >= uStrokes)
        return;
    Stroke k = StrokeOf(s, uStream, uSweep);
    oFrom = vec4(k.x, k.y, k.angle, k.len);
    oRest = vec4(k.bend, k.depth, float(k.steps), float(StrokeSteps(k)));
}
