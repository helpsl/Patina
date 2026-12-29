// The nearest triangle along a ray between tNear and tFar (any: the first found); its distance, or -1.
#ifdef RAYS
float Trace(uint64_t scene, uint64_t unused, vec3 o, vec3 d, float tNear, float tFar, bool any) {
    rayQueryEXT q;
    rayQueryInitializeEXT(q, accelerationStructureEXT(scene), gl_RayFlagsOpaqueEXT | (any ? gl_RayFlagsTerminateOnFirstHitEXT : 0),
                          0xff, o, tNear, d, tFar);
    while (rayQueryProceedEXT(q)) {}
    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
        return -1;
    const float found = rayQueryGetIntersectionTEXT(q, true);
    if (any)
        return found;
    // (how far, to the CPU's last bit)
    const float t[9] = TriRef(P.tris).v[rayQueryGetIntersectionPrimitiveIndexEXT(q, true)].p;
    const vec3 a = vec3(t[0], t[1], t[2]);
    const float exact = RayTriangle(o, d, a, vec3(t[3], t[4], t[5]) - a, vec3(t[6], t[7], t[8]) - a, tNear, tFar);
    return exact < 0 ? found : exact;
}
#else
#include "tree.glsl"
REF(NodeRef, BvhNode);
REF(BvhTriRef, BvhTri);
uint64_t cNodes, cTris;
BvhNode NodeAt(uint i) { return NodeRef(cNodes).v[i]; }
BvhTri TriAt(uint i) { return BvhTriRef(cTris).v[i]; }
float Trace(uint64_t scene, uint64_t triangles, vec3 o, vec3 d, float tNear, float tFar, bool any) {
    cNodes = scene, cTris = triangles;
    return TraceTree(o, d, tNear, tFar, any);
}
#endif
