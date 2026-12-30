// A stroke of the branches as gl/branch_list.frag has worked it out.
uniform highp sampler2D tFrom, tRest;
uniform highp usampler2D tWhole;
uniform float uJagged, uMost;
Branch Listed(uint n) {
    vec4 a = texelFetch(tFrom, ListAt(n), 0), b = texelFetch(tRest, ListAt(n), 0);
    uvec4 c = texelFetch(tWhole, ListAt(n), 0);
    Branch k;
    k.x = a.x, k.y = a.y, k.angle = a.z, k.len = a.w;
    k.bend = b.x, k.early = b.y, k.until = b.z, k.from = b.w;
    k.own = c.x, k.steps = int(c.y), k.left = int(c.z), k.face = int(c.w) - 1, k.jagged = uJagged;
    k.whole = k.face < 0 ? 1.0 : uMost / TexelSize() * ChartScale(k.face);
    return k;
}
