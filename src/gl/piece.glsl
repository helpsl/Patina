// A piece (piece.glsl) as two triangles over the texels it may cover, for gl/piece.frag.
flat out vec4 vFrom, vTo;
flat out vec2 vHow;     // how early; how much of a texel it is where it covers all of it
flat out int vFace;
void NoPiece() {
    gl_Position = vec4(2, 2, 2, 1);
    vFrom = vTo = vec4(0);
    vHow = vec2(0);
    vFace = -1;
}
void PieceOn(Sides a, Sides b, float early, float much, int face, int corner) {
    vFrom = vec4(a.ax, a.ay, a.bx, a.by);
    vTo = vec4(b.ax, b.ay, b.bx, b.by);
    vHow = vec2(early, much);
    vFace = face;
    bool right = corner == 1 || corner == 2 || corner == 4, bottom = corner == 2 || corner == 4 || corner == 5;
    int x = right ? PieceTo(a.ax, a.bx, b.ax, b.bx, AtlasWidth()) + 1 : PieceFrom(a.ax, a.bx, b.ax, b.bx);
    int y = bottom ? PieceTo(a.ay, a.by, b.ay, b.by, AtlasHeight()) + 1 : PieceFrom(a.ay, a.by, b.ay, b.by);
    gl_Position = vec4(float(x) / float(P.width) * 2.0 - 1.0, float(y) / float(P.height2) * 2.0 - 1.0, 0, 1);
}
