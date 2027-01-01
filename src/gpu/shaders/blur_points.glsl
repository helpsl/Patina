// What a blur far wider than a texel is worked out from: a point for each square of texels, its mean. The squares are of the
// atlas, `side` texels across at most and a chart's own; where one isn't all together on the solid (a coarser chart, a fold,
// two arms of an island) its quarters are, down to a texel. An API has AtlasWidth, AtlasHeight, ChartOf, InsideFace,
// PositionOf, NormalOf and SourceAt (the value blurred).
struct BlurPoint {
    vec3 at, normal;   // (the normal as long as it has texels)
    float value;
};
// The first of the chart's texels in the square from x, y on; -1 if they are further apart than `reach` along an axis, or
// face ways too far apart for one point.
int FirstOfSquare(int x0, int y0, int side, int chart, float reach) {
    int first = -1;
    vec3 lo = vec3(0.0f, 0.0f, 0.0f), hi = lo, turnedLo = lo, turnedHi = lo;
    const int right = min(x0 + side, int(AtlasWidth())), bottom = min(y0 + side, int(AtlasHeight()));
    for (int y = max(y0, 0); y < bottom; ++y)
        for (int x = max(x0, 0); x < right; ++x) {
            const uint i = uint(y) * AtlasWidth() + uint(x);
            if (ChartOf(i) != chart || !InsideFace(i))
                continue;
            const vec3 p = PositionOf(i), n = NormalOf(i);
            if (first < 0) {
                first = int(i);
                lo = p; hi = p; turnedLo = n; turnedHi = n;
            }
            lo = min(lo, p); hi = max(hi, p); turnedLo = min(turnedLo, n); turnedHi = max(turnedHi, n);
        }
    const vec3 far = hi - lo, turned = turnedHi - turnedLo;
    return max(far.x, max(far.y, far.z)) <= reach && max(turned.x, max(turned.y, turned.z)) <= 0.5f ? first : -1;
}
// How many texels across the square is that texel i (inside its face) stands for, as the first in it; 0: it stands for none.
// `shift`: how far the squares start before the atlas does.
int SquareOf(uint i, int most, int shift, float reach) {
    const int x = int(i % AtlasWidth()) + shift, y = int(i / AtlasWidth()) + shift;
    int side = 1;
    while (side < most) {
        const int next = side * 2, first = FirstOfSquare(x / next * next - shift, y / next * next - shift, next, ChartOf(i), reach);
        if (first < 0)
            return side;   // (a square that is together has quarters that are)
        if (first != int(i))
            return 0;
        side = next;
    }
    return side;
}
BlurPoint MeanOfSquare(uint i, int side, int shift) {
    const int chart = ChartOf(i);
    const int x0 = (int(i % AtlasWidth()) + shift) / side * side - shift, y0 = (int(i / AtlasWidth()) + shift) / side * side - shift;
    const int right = min(x0 + side, int(AtlasWidth())), bottom = min(y0 + side, int(AtlasHeight()));
    const vec3 from = PositionOf(i);
    vec3 at = vec3(0.0f, 0.0f, 0.0f), normal = at;
    float value = 0.0f, n = 0.0f;
    for (int y = max(y0, 0); y < bottom; ++y)
        for (int x = max(x0, 0); x < right; ++x) {
            const uint k = uint(y) * AtlasWidth() + uint(x);
            if (ChartOf(k) != chart || !InsideFace(k))
                continue;
            at = at + (PositionOf(k) - from);
            normal = normal + NormalOf(k);
            value = value + SourceAt(k);
            n = n + 1.0f;
        }
    BlurPoint mean;
    mean.at = from + Div3(at, n);
    mean.normal = Div3(normal * n, Length(normal));
    mean.value = Div(value, n);
    return mean;
}
