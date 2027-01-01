// A texel's value the mean of those round it on the solid, nearer ones more, from the texels
// hashed by cell, or from points that each stand for some of them (blur_points.glsl). An API has BucketFrom, BucketTo, TexelAt
// (where one is, and what its value is by), ValueBy, PointNormalAt, and ForMany: whether they are such points.
float Blurred(vec3 p, vec3 n, float own, float perCell, float r, uint mask) {
    const ivec3 cell = CellOf(p, perCell);
    int64_t sum = kNoSum, weight = kNoSum;
    for (int z = -1; z <= 1; ++z)
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x) {
                const ivec3 here = cell + ivec3(x, y, z);
                const uint b = Bucket(here, mask);
                const uint to = BucketTo(b);
                for (uint i = BucketFrom(b); i < to; ++i) {
                    const vec4 q = TexelAt(i);
                    const float d = Length(q.xyz - p);
                    if (d >= r || CellOf(q.xyz, perCell) != here || Dot(PointNormalAt(i), n) <= 0.0f)
                        continue;
                    const float w = (1.0f - Div(d, r)) * (ForMany() ? floor(Length(PointNormalAt(i)) + 0.5f) : 1.0f);
                    sum = AddedLong(sum, w * ValueBy(q.w) * kShare);
                    weight = AddedLong(weight, w * kShare);
                }
            }
    return Some(weight) ? Ratio(sum, weight) : own;
}
