// A triangle's box of the atlas: all the texels it may reach, gutter included (GlBake::drawTexels).
uniform highp sampler2D tCorners;   // a corner: its point and its face U; its normal and face V; its place in the atlas, chart and metres a texel
flat out int vTriangle;
flat out vec4 vCorner[3];
void main() {
    int i = gl_VertexID / 6, k = gl_VertexID % 6;
    vTriangle = i;
    for (int c = 0; c < 3; ++c)
        vCorner[c] = texelFetch(tCorners, ListAt(uint(9 * i + 3 * c + 2)), 0);
    vec2 size = vec2(P.width, P.height2);
    vec2 lo = max(vec2(0), floor(min(min(vCorner[0].xy, vCorner[1].xy), vCorner[2].xy)) - float(kGutter));
    vec2 hi = min(size, ceil(max(max(vCorner[0].xy, vCorner[1].xy), vCorner[2].xy)) + float(kGutter) + 1.0);
    vec2 at = vec2(k == 1 || k == 2 || k == 4 ? hi.x : lo.x, k == 2 || k == 4 || k == 5 ? hi.y : lo.y);
    gl_Position = vec4(at / size * 2.0 - 1.0, 0.0, 1.0);
}
