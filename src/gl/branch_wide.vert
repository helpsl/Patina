// A point for each texel across each step of each stroke.
uniform highp usampler2D tSteps;
uniform int uLanes;    // the most to a side
uniform float uWidth;  // metres
//@ branch_kind.glsl
//@ branch.glsl
//@ gl/branch_nodes.glsl
//@ branch_path.glsl
//@ branch_wide.glsl
//@ gl/branch_list.glsl
//@ gl/point.glsl
void main() {
    NoPoint();
    uint n = uFirst + uint(gl_InstanceID);
    int drawn = int(texelFetch(tSteps, ListAt(n), 0).x), across = 2 * uLanes + 1, i = gl_VertexID / across, lane = gl_VertexID % across - uLanes;
    if (i >= drawn)
        return;
    NodesOf(n);
    Branch k = Listed(n);
    if (abs(lane) > BranchLanes(k, uWidth))
        return;
    Reached r = BranchAt(k, i, lane, drawn, uWidth);
    if (r.at >= 0)
        PointOn(uint(r.at), r.early);
}
