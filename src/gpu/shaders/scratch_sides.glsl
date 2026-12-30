// How wide a scratch is (piece.glsl). Over scratches.glsl.
// The two sides of a scratch at `t` of its length (0 to 1): `width` metres apart where it is deepest, closer to its ends.
Sides StrokeSides(Stroke k, float t, float width) {
    const float turned = k.bend * t, far = k.len * t, a = k.angle + turned, x = k.x + 0.5f + Cos(a) * far, y = k.y + 0.5f + Sin(a) * far;
    const float half_ = 0.5f * Div(width, TexelSize()) * ChartScale(k.face) * max(0.0f, SinTurns(0.5f * t)) * (0.5f + 0.5f * k.depth);
    // (across the way it goes there, which turns as it goes)
    const float way = a + turned, across = Cos(way), up = Sin(way);
    Sides s;
    s.ax = x + up * half_;
    s.ay = y - across * half_;
    s.bx = x - up * half_;
    s.by = y + across * half_;
    return s;
}
