// A fine scratch, one text for C++ (generators.cpp), Vulkan (scratches.comp) and WebGL2 (src/gl/scratches.*), over strokes.glsl and
// what each has of the texels: TexelSize, InsideFace, ChartScale, ChartAngle and Density.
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
// How deep it is there: the most of any over a texel is kept.
float StrokeDepth(Stroke k, int i) { return max(0.0f, k.depth * SinTurns(0.5f * Div(float(i), float(k.steps)))); }
