// A fine scratch, one text for C++ (generators.cpp), Vulkan (scratches.comp) and WebGL2 (src/gl/scratches.*), over what each
// has of the texels: AtlasWidth, AtlasHeight, TexelSize, ChartOf, InsideFace, ChartScale, ChartAngle and Density.
struct Stroke {
    int face;       // the chart it stays on
    float x, y;     // where it starts, texels
    float angle, len, bend, depth;
    int pieces;     // it is drawn in, two texels long or so (scratch_sides.glsl); 0: none
};
// Candidate `s` of a stream, `sweep` the way most go: each its own draws, all made before any test, so a stroke kept or
// dropped (a contact moved) leaves every other as it was.
Stroke StrokeOf(uint s, uint64_t stream, float sweep) {
    Stroke k;
    k.face = -1;
    k.x = k.y = k.angle = k.len = k.bend = k.depth = 0.0f;
    k.pieces = 0;
    // (a texture that repeats: each starts on the tile, and is drawn again so many tiles on, those across its margin too)
    const uint tile = TilePixels(), images = TileImages(), image = tile > 0u ? s % (images * images) : 0u;
    const uint64_t state = Mix64(stream ^ StreamOf(tile > 0u ? s / (images * images) : s));
    const uint across = tile > 0u ? tile : AtlasWidth(), down = tile > 0u ? tile : AtlasHeight(), margin = tile > 0u ? TileMargin() : 0u;
    const uint x = margin + uint(Unit(Mix64(state)) * float(across)), y = margin + uint(Unit(Mix64(Plus(state, 1))) * float(down));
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
    k.pieces = int(k.len * 0.5f) + 1;
    if (tile > 0u) {
        k.x += (float(image % images) - float(images / 2u)) * float(tile);
        k.y += (float(image / images) - float(images / 2u)) * float(tile);
        if (k.x + k.len < 0.0f || k.y + k.len < 0.0f || k.x - k.len > float(AtlasWidth()) || k.y - k.len > float(AtlasHeight()))
            k.pieces = 0;
    }
    return k;
}
