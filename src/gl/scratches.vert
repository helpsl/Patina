// A point for each step of each stroke, on its texel; as deep as it is, so the depth test keeps the deepest.
uniform highp sampler2D tFrom, tRest;
uniform highp usampler2D tSteps;
float Density(uint idx) { return 0.0; }
//@ scratches.glsl
//@ gl/point.glsl
void main() {
    NoPoint();
    uint n = uint(gl_InstanceID);
    uvec2 steps = texelFetch(tSteps, ListAt(n), 0).xy;
    if (gl_VertexID >= int(steps.y))
        return;
    vec4 a = texelFetch(tFrom, ListAt(n), 0);
    vec2 b = texelFetch(tRest, ListAt(n), 0).xy;
    Stroke k;
    k.x = a.x, k.y = a.y, k.angle = a.z, k.len = a.w, k.bend = b.x, k.depth = b.y, k.steps = int(steps.x), k.face = 0;
    PointOn(uint(StrokeAt(k, gl_VertexID)), StrokeDepth(k, gl_VertexID));
}
