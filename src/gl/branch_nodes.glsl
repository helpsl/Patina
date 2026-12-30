// The nodes gl/branch_trace.frag walked, of strokes `uFirst` on of the list: uStride for each.
uniform highp sampler2D tNodes;
uniform uint uFirst, uStride;
uint cNodesFrom;
void NodesOf(uint n) { cNodesFrom = (n - uFirst) * uStride; }
Node NodeAt(int n) {
    vec4 v = texelFetch(tNodes, ListAt(cNodesFrom + uint(n)), 0);
    return Node(v.x, v.y, v.z, v.w);
}
