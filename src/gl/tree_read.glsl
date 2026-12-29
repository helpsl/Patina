// The part's triangles for the rays, and their ways, from lists.
uniform highp sampler2D tNodes, tTris, tWays;
uniform bool uAnything;   // there are triangles
BvhNode NodeAt(uint i) {
    vec4 a = texelFetch(tNodes, ListAt(2u * i), 0), b = texelFetch(tNodes, ListAt(2u * i + 1u), 0);
    return BvhNode(a.xyz, b.xyz, uint(a.w), uint(b.w));
}
BvhTri TriAt(uint i) {
    return BvhTri(texelFetch(tTris, ListAt(3u * i), 0).xyz, texelFetch(tTris, ListAt(3u * i + 1u), 0).xyz, texelFetch(tTris, ListAt(3u * i + 2u), 0).xyz);
}
vec3 WayAt(uint k) { return texelFetch(tWays, ListAt(k), 0).xyz; }
bool Stopped(vec3 o, vec3 d, float tNear, float tFar) { return uAnything && TraceTree(o, d, tNear, tFar, true) >= 0.0; }
