// The texels each piece of each stroke may cover (two triangles over them), and the piece.
uniform highp usampler2D tSteps;
uniform float uWidth;  // metres
//@ branch_kind.glsl
//@ branch.glsl
//@ gl/branch_nodes.glsl
//@ branch_path.glsl
//@ branch_piece.glsl
//@ gl/branch_list.glsl
flat out vec4 vFrom, vTo;
flat out float vEarly;
flat out int vFace;
void main() {
    gl_Position = vec4(2, 2, 2, 1);
    vFrom = vTo = vec4(0);
    vEarly = 0.0;
    vFace = -1;
    uint n = uFirst + uint(gl_InstanceID);
    int drawn = int(texelFetch(tSteps, ListAt(n), 0).x), i = gl_VertexID / 6, corner = gl_VertexID % 6;
    if (i >= drawn)
        return;
    NodesOf(n);
    Branch k = Listed(n);
    float end = Div(float(drawn), float(k.steps));
    Sides a = SidesAt(k, Div(float(i), float(k.steps)), end, uWidth), b = SidesAt(k, Div(float(i + 1), float(k.steps)), end, uWidth);
    vFrom = vec4(a.ax, a.ay, a.bx, a.by);
    vTo = vec4(b.ax, b.ay, b.bx, b.by);
    vEarly = max(0.02, EarlyAt(k, i));
    vFace = k.face;
    bool right = corner == 1 || corner == 2 || corner == 4, bottom = corner == 2 || corner == 4 || corner == 5;
    int x = right ? PieceTo(a.ax, a.bx, b.ax, b.bx, AtlasWidth()) + 1 : PieceFrom(a.ax, a.bx, b.ax, b.bx);
    int y = bottom ? PieceTo(a.ay, a.by, b.ay, b.by, AtlasHeight()) + 1 : PieceFrom(a.ay, a.by, b.ay, b.by);
    gl_Position = vec4(float(x) / float(P.width) * 2.0 - 1.0, float(y) / float(P.height2) * 2.0 - 1.0, 0, 1);
}
