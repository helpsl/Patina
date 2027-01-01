// At the first texel of each of a blur's squares, what the square is on average (blur_points.glsl); which squares there are
// the processor says: tSides has how many texels across each is, 0 elsewhere.
layout(location = 0) out float oMap;
uniform highp usampler2D tSides;
uniform int uShift;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    int side = int(texelFetch(tSides, PlaceOf(idx), 0).x);
    oMap = side == 0 ? 0.0 : MeanOfSquare(idx, side, uShift).value;
}
