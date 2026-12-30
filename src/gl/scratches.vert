// The pieces of each stroke.
uniform float uWidth;  // metres
//@ gl/stroke_list.glsl
//@ piece.glsl
//@ scratch_sides.glsl
//@ gl/piece.glsl
void main() {
    NoPiece();
    Stroke k = Listed(uint(gl_InstanceID));
    int pieces = k.pieces, i = gl_VertexID / 6;
    if (i >= pieces)
        return;
    PieceOn(StrokeSides(k, Div(float(i), float(pieces)), uWidth), StrokeSides(k, Div(float(i + 1), float(pieces)), uWidth), 0.0, k.depth, k.face, gl_VertexID % 6);
}
