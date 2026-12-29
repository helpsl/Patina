// A texel's normal from the slopes of the heights round it in its chart (bake.cpp's step 4), 0..1; `metres` a texel. An API
// has HeightAt.
vec3 NormalFrom(uint idx, uvec2 at, float metres) {
    const int c = ChartOf(idx);
    float slope[2];
    for (int k = 0; k < 2; ++k) {
        const uint by = k == 0 ? 1u : P.width, here = k == 0 ? at.x : at.y, size = k == 0 ? P.width : P.height2;
        const bool before = here > 0u && ChartOf(idx - by) == c, after = here + 1u < size && ChartOf(idx + by) == c;
        const float a = HeightAt(before ? idx - by : idx), b = HeightAt(after ? idx + by : idx);
        slope[k] = Slope(a, b, float(before) + float(after), metres);
    }
    return SlopeNormal(slope[0], slope[1]);
}
