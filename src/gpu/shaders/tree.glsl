// The triangles in occluders.hpp's tree, for rays where there are none in the hardware. An API has NodeAt, TriAt.
struct BvhNode { vec3 lo, hi; uint first, count; };   // (Occluders::Node)
struct BvhTri { vec3 a, e1, e2; };
BvhNode NodeAt(uint i);
BvhTri TriAt(uint i);
// The nearest triangle along a ray between two distances (any: the first found); its distance, or -1.
float TraceTree(vec3 o, vec3 d, float tNear, float tMost, bool any) {
    float tFar = tMost;
    const vec3 inv = vec3(d.x != 0.0f ? Div(1.0f, d.x) : 1e30f, d.y != 0.0f ? Div(1.0f, d.y) : 1e30f, d.z != 0.0f ? Div(1.0f, d.z) : 1e30f);
    float found = -1.0f;
    uint stack[40];
    int top = 0;
    stack[top++] = 0u;
    while (top > 0) {
        const BvhNode n = NodeAt(stack[--top]);
        const vec3 a = (n.lo - o) * inv, b = (n.hi - o) * inv, nearer = min(a, b), further = max(a, b);
        if (max(max(nearer.x, nearer.y), max(nearer.z, tNear)) > min(min(further.x, further.y), min(further.z, tFar)))
            continue;
        if (n.count == 0u) {
            if (top + 2 > 40)
                return any ? tNear : found;
            stack[top++] = n.first;
            stack[top++] = n.first - 1u;
            continue;
        }
        for (uint i = n.first; i < n.first + n.count; ++i) {
            const BvhTri t = TriAt(i);
            const float at = RayTriangle(o, d, t.a, t.e1, t.e2, tNear, tFar);
            if (at >= 0.0f) {
                if (any)
                    return at;
                found = tFar = at;
            }
        }
    }
    return found;
}
