// The pieces of each stroke.
uniform highp usampler2D tSteps;
uniform float uWidth;  // metres
//@ branch_kind.glsl
//@ branch.glsl
//@ gl/branch_nodes.glsl
//@ branch_path.glsl
//@ piece.glsl
//@ branch_sides.glsl
//@ gl/branch_list.glsl
//@ gl/piece.glsl
void main() {
    NoPiece();
    uint n = uFirst + uint(gl_InstanceID);
    int drawn = int(texelFetch(tSteps, ListAt(n), 0).x), i = gl_VertexID / 6;
    NodesOf(n);
    Branch k = Listed(n);
    if (i >= BranchPieces(k, drawn))
        return;
    float end = Div(float(drawn), float(k.steps));
    PieceOn(SidesAt(k, Div(float(i), float(k.steps)), end, uWidth), SidesAt(k, Div(float(i + 1), float(k.steps)), end, uWidth), max(0.02, EarlyAt(k, i)), 1.0,
            k.face, gl_VertexID % 6);
}
