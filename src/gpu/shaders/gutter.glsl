// The texels round each chart from those beside them, a ring at a time (texelgrid.hpp's FillGutter): what texel `idx` takes in
// ring `ring` from those set before it (two maps' means), and of how many. An API has SetAt (0: not yet, else the ring that
// did and 1) and ValuesAt.
vec3 FromBeside(uint idx, uvec2 at, uint ring) {
    const int chart = ChartOf(idx);
    vec2 sum = vec2(0);
    float n = 0.0;
    for (int k = 0; k < 4; ++k) {
        const bool there = k == 0 ? at.x > 0u : k == 1 ? at.x + 1u < P.width : k == 2 ? at.y > 0u : at.y + 1u < P.height2;
        const uint beside = k == 0 ? idx - 1u : k == 1 ? idx + 1u : k == 2 ? idx - P.width : idx + P.width;
        if (!there || ChartOf(beside) != chart)
            continue;
        const uint when = SetAt(beside);
        if (when == 0u || when > ring)
            continue;
        sum += ValuesAt(beside);
        n += 1.0;
    }
    return n > 0.0 ? vec3(Div(sum.x, n), Div(sum.y, n), n) : vec3(0);
}
