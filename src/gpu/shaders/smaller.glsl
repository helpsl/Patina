// A texel of an image half the size each way: the mean of those of its four that are covered (float_image.cpp's FillUncovered), of a source
// `w` x `h`; `covered`: whether any is. An API has CoveredAt and SourceAt.
vec4 Smaller(uvec2 at, uint w, uint h, out bool covered) {
    vec4 sum = vec4(0);
    float n = 0.0;
    for (uint dy = 0u; dy < 2u; ++dy)
        for (uint dx = 0u; dx < 2u; ++dx) {
            const uvec2 s = at * 2u + uvec2(dx, dy);
            if (s.x >= w || s.y >= h || !CoveredAt(s.y * w + s.x))
                continue;
            sum += SourceAt(s.y * w + s.x);
            n += 1.0;
        }
    covered = n > 0.0;
    return covered ? vec4(Div(sum.x, n), Div(sum.y, n), Div(sum.z, n), Div(sum.w, n)) : vec4(0);
}
