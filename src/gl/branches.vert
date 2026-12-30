// A point for each texel across each step of each stroke; as deep as it is early, so the depth test keeps the earliest.
uniform highp sampler2D tFrom, tRest;
uniform uint uFirst;   // of the list: the stems', the branches', the twigs'
uniform int uLanes;    // the most to a side
uniform float uWidth;
float Density(uint idx) { return 0.0; }
//@ strokes.glsl
//@ branches.glsl
flat out float vDepth;
void main() {
    uint n = uFirst + uint(gl_InstanceID);
    vec4 a = texelFetch(tFrom, ListAt(n), 0), b = texelFetch(tRest, ListAt(n), 0);
    gl_PointSize = 1.0;
    vDepth = 0.0;
    gl_Position = vec4(2, 2, 2, 1);
    int across = 2 * uLanes + 1, i = gl_VertexID / across, lane = gl_VertexID % across - uLanes;
    if (i >= int(b.w))
        return;
    Branch k;
    k.line.x = a.x, k.line.y = a.y, k.line.angle = a.z, k.line.len = a.w, k.line.bend = b.x, k.line.depth = 0.0, k.line.steps = int(a.w * 2.0) + 1;
    k.early = b.y, k.whole = b.z;
    k.line.face = ChartOf(uint(StrokeAt(k.line, 0)));
    if (abs(lane) > BranchLanes(k, uWidth))
        return;
    Reached r = BranchAt(k, i, lane, uWidth);
    if (r.at < 0)
        return;
    vDepth = r.early;
    gl_Position = vec4((float(uint(r.at) % P.width) + 0.5) / float(P.width) * 2.0 - 1.0, (float(uint(r.at) / P.width) + 0.5) / float(P.height2) * 2.0 - 1.0, 0, 1);
}
