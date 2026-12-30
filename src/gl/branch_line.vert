// A point for each step of each stroke.
uniform highp usampler2D tSteps;
//@ branch_kind.glsl
//@ branch.glsl
//@ gl/branch_nodes.glsl
//@ branch_path.glsl
//@ gl/branch_list.glsl
//@ gl/point.glsl
void main() {
    NoPoint();
    uint n = uFirst + uint(gl_InstanceID);
    if (gl_VertexID >= int(texelFetch(tSteps, ListAt(n), 0).x))
        return;
    NodesOf(n);
    Branch k = Listed(n);
    PointOn(uint(BranchTexel(k, gl_VertexID)), EarlyAt(k, gl_VertexID));
}
