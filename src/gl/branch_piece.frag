// One texel under a piece: how early it is there, as deep, for the depth test to keep the most; or (COVERS) what it covers of
// it, to be added up. Halves do for that: they hold whole numbers to 2048, and one that has come so far stays there.
//@ branch_kind.glsl
//@ branch.glsl
//@ gl/branch_nodes.glsl
//@ branch_path.glsl
//@ branch_piece.glsl
flat in vec4 vFrom, vTo;
flat in float vEarly;
flat in int vFace;
layout(location = 0) out float oMap;
void main() {
    ivec2 at = ivec2(gl_FragCoord.xy);
    Piece p;
    p.from = Sides(vFrom.x, vFrom.y, vFrom.z, vFrom.w);
    p.to = Sides(vTo.x, vTo.y, vTo.z, vTo.w);
    uint covers = ChartOf(uint(at.y) * P.width + uint(at.x)) == vFace ? CoverOf(p, at.x, at.y) : 0u;
    if (covers == 0u)
        discard;
#ifdef COVERS
    oMap = float(covers);
#else
    gl_FragDepth = vEarly;
    oMap = vEarly;
#endif
}
