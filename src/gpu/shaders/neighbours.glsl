// What is round a texel (surface.cpp's BendRound and CoverRound), from points hashed by cell: 1 / cell in `perCell`, `mask`
// the buckets'. An API has BucketFrom, BucketTo, PointAt and PointNormalAt. x: convexity, y: concavity; ENCLOSURE: x: how
// much is over the texel. Added up as whole numbers: the same whatever the order.
vec2 RoundIt(vec3 p, vec3 n, float perCell, float radius, uint mask) {
    const float r2 = radius * radius, inv = Div(1.0, radius);
    const ivec3 cell = CellOf(p, perCell);
    int64_t sumW = kNoSum, sumA = kNoSum, sumB = kNoSum;
    for (int z = -1; z <= 1; ++z)
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x) {
                const ivec3 here = cell + ivec3(x, y, z);
                const uint b = Bucket(here, mask);
                const uint to = BucketTo(b);
                for (uint i = BucketFrom(b); i < to; ++i) {
                    const vec3 q = PointAt(i), d = q - p;
                    const float len2 = Dot(d, d);
#ifdef ENCLOSURE
                    if (!(len2 >= 1e-12 && len2 <= r2) || CellOf(q, perCell) != here)
                        continue;
                    const float len = Root(len2), up = Dot(n, d);
                    if (!(up >= -0.15 * len))   // (behind the surface: not over it)
                        continue;
                    const float w = 1.0 - len * inv;
                    sumW = Added(sumW, int(w * kShare));
                    sumA = Added(sumA, int(w * Div(max(up, 0.0), len) * kShare));
#else
                    if (!(len2 >= 1e-14 && len2 <= r2) || CellOf(q, perCell) != here)
                        continue;
                    const vec3 m = PointNormalAt(i);
                    if (Dot(m, n) < -0.3 && Dot(n, d) < 0.0)   // (the far side of a thin wall is not this surface's edge)
                        continue;
                    const float len = Root(len2), w = 1.0 - len * inv;
                    const int ws = int(w * Div(Dot(m - n, d), len) * kShare);
                    sumW = Added(sumW, int(w * kShare));
                    if (ws > 0)
                        sumA = Added(sumA, ws);
                    else
                        sumB = Added(sumB, -ws);
#endif
                }
            }
    return vec2(Ratio(sumA, sumW), Ratio(sumB, sumW));
}
