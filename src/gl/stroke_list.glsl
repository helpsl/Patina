// A scratch as gl/strokes.frag has worked it out.
uniform highp sampler2D tFrom, tRest;
uniform highp usampler2D tPieces;
float Density(uint idx) { return 0.0; }
//@ scratches.glsl
Stroke Listed(uint n) {
    vec4 a = texelFetch(tFrom, ListAt(n), 0);
    vec2 b = texelFetch(tRest, ListAt(n), 0).xy;
    Stroke k;
    k.x = a.x, k.y = a.y, k.angle = a.z, k.len = a.w, k.bend = b.x, k.depth = b.y;
    k.pieces = int(texelFetch(tPieces, ListAt(n), 0).x);
    k.face = k.pieces > 0 && TilePixels() > 0u ? 0 : k.pieces > 0 ? ChartOf(uint(a.y) * P.width + uint(a.x)) : -1;
    return k;
}
