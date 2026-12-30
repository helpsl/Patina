// A fine scratch, one text for C++ (generators.cpp), Vulkan (scratches.comp) and WebGL2 (src/gl/scratches.*), over what each
// has of the texels: AtlasWidth, AtlasHeight, TexelSize, ChartOf, InsideFace, ChartScale, ChartAngle and Density.
struct Stroke {
    int face;       // the chart it stays on
    float x, y;     // where it starts, texels
    float angle, len, bend, depth;
    int steps;      // 0: none
};
// Candidate `s` of a stream, `sweep` the way most go: each its own draws, all made before any test, so a stroke kept or
// dropped (a contact moved) leaves every other as it was.
Stroke StrokeOf(uint s, uint64_t stream, float sweep) {
    Stroke k;
    k.face = -1;
    k.x = k.y = k.angle = k.len = k.bend = k.depth = 0.0f;
    k.steps = 0;
    const uint64_t state = Mix64(stream ^ StreamOf(s));
    const uint x = uint(Unit(Mix64(state)) * float(AtlasWidth())), y = uint(Unit(Mix64(Plus(state, 1))) * float(AtlasHeight()));
    const uint idx = y * AtlasWidth() + x;
    if (!InsideFace(idx) || Unit(Mix64(Plus(state, 2))) > Density(idx))
        return k;
    const float r1 = Unit(Mix64(Plus(state, 3))), r2 = Unit(Mix64(Plus(state, 4))), r3 = Unit(Mix64(Plus(state, 5))),
                r4 = Unit(Mix64(Plus(state, 6))), g = Gauss(Unit(Mix64(Plus(state, 7))), Unit(Mix64(Plus(state, 8))));
    k.face = ChartOf(idx);
    k.x = float(x);
    k.y = float(y);
    // (the sweep is along the face's UVs: turned as its chart is in the atlas)
    k.angle = (r1 < 0.7f ? sweep + g * 0.35f : r1 * 6.2832f) + ChartAngle(k.face);
    k.len = Div(0.004f + 0.035f * r2 * r2, TexelSize()) * ChartScale(k.face);   // texels
    k.depth = 0.25f + 0.75f * r3;
    k.bend = (r4 - 0.5f) * 0.4f;
    k.steps = int(k.len * 2.0f) + 1;
    return k;
}
// The texel its step `i` is on; -1: off the atlas.
int StrokeAt(Stroke k, int i) {
    const float t = Div(float(i), float(k.steps)), a = k.angle + k.bend * t;
    const float px = k.x + Cos(a) * k.len * t, py = k.y + Sin(a) * k.len * t;
    if (px < 0.0f || py < 0.0f || px >= float(AtlasWidth()) || py >= float(AtlasHeight()))
        return -1;
    return int(uint(py) * AtlasWidth() + uint(px));
}
// How deep it is there: the most of any over a texel is kept.
float StrokeDepth(Stroke k, int i) { return max(0.0f, k.depth * SinTurns(0.5f * Div(float(i), float(k.steps)))); }
// How many of its steps there are before it leaves its chart.
int StrokeSteps(Stroke k) {
    int i = 0;
    for (; k.steps > 0 && i <= k.steps; ++i) {
        const int j = StrokeAt(k, i);
        if (j < 0 || ChartOf(uint(j)) != k.face)
            break;
    }
    return i;
}
