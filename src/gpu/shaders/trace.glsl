// The nearest triangle along a ray between tNear and tFar (any: the first found); its distance, or -1.
#ifdef RAYS
float Trace(uint64_t scene, uint64_t unused, vec3 o, vec3 d, float tNear, float tFar, bool any) {
    rayQueryEXT q;
    rayQueryInitializeEXT(q, accelerationStructureEXT(scene), gl_RayFlagsOpaqueEXT | (any ? gl_RayFlagsTerminateOnFirstHitEXT : 0),
                          0xff, o, tNear, d, tFar);
    while (rayQueryProceedEXT(q)) {}
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT ? -1 : rayQueryGetIntersectionTEXT(q, true);
}
#else
struct BvhNode { vec3 lo, hi; uint first, count; };   // (Occluders::Node)
struct BvhTri { vec3 a, e1, e2; };
REF(NodeRef, BvhNode);
REF(BvhTriRef, BvhTri);
float Trace(uint64_t scene, uint64_t triangles, vec3 o, vec3 d, float tNear, float tFar, bool any) {
    NodeRef nodes = NodeRef(scene);
    BvhTriRef tris = BvhTriRef(triangles);
    vec3 inv;
    for (int k = 0; k < 3; ++k)
        inv[k] = d[k] != 0 ? 1 / d[k] : 1e30;
    float found = -1;
    uint stack[40];
    int top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const BvhNode n = nodes.v[stack[--top]];
        const vec3 a = (n.lo - o) * inv, b = (n.hi - o) * inv, near = min(a, b), far = max(a, b);
        if (max(max(near.x, near.y), max(near.z, tNear)) > min(min(far.x, far.y), min(far.z, tFar)))
            continue;
        if (n.count == 0) {
            if (top + 2 > 40)
                return any ? tNear : found;
            stack[top++] = n.first;
            stack[top++] = n.first - 1;
            continue;
        }
        for (uint i = n.first; i < n.first + n.count; ++i) {
            // Moller-Trumbore
            const BvhTri t = tris.v[i];
            const vec3 p = cross(d, t.e2);
            const float det = dot(t.e1, p);
            if (abs(det) < 1e-20)
                continue;
            const float invDet = 1 / det;
            const vec3 s = o - t.a;
            const float u = dot(s, p) * invDet;
            if (u < 0 || u > 1)
                continue;
            const vec3 q = cross(s, t.e1);
            const float v = dot(d, q) * invDet;
            if (v < 0 || u + v > 1)
                continue;
            const float at = dot(t.e2, q) * invDet;
            if (at > tNear && at < tFar) {
                if (any)
                    return at;
                found = tFar = at;
            }
        }
    }
    return found;
}
#endif
