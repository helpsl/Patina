// A point for each step of each stroke, on its texel; as deep as it is, so the depth test keeps the deepest.
uniform highp sampler2D tFrom, tRest;
float Density(uint idx) { return 0.0; }
//@ strokes.glsl
//@ scratches.glsl
flat out float vDepth;
void main() {
    vec4 a = texelFetch(tFrom, ListAt(uint(gl_InstanceID)), 0), b = texelFetch(tRest, ListAt(uint(gl_InstanceID)), 0);
    gl_PointSize = 1.0;
    vDepth = 0.0;
    gl_Position = vec4(2, 2, 2, 1);
    if (gl_VertexID >= int(b.w))
        return;
    Stroke k;
    k.x = a.x, k.y = a.y, k.angle = a.z, k.len = a.w, k.bend = b.x, k.depth = b.y, k.steps = int(b.z), k.face = 0;
    uint at = uint(StrokeAt(k, gl_VertexID));
    vDepth = StrokeDepth(k, gl_VertexID);
    gl_Position = vec4((float(at % P.width) + 0.5) / float(P.width) * 2.0 - 1.0, (float(at / P.width) + 0.5) / float(P.height2) * 2.0 - 1.0, 0, 1);
}
