// How wide a branch is (piece.glsl). Over branch_path.glsl, TexelSize and ChartScale.
// `end`: how far along (0 to 1) it is drawn, thinning to there.
Sides SidesAt(Branch k, float t, float end, float width) {
    const float full = Div(width, TexelSize()) * ChartScale(k.face) * max(0.15f, k.early * Clamp01(k.early));
    const float half_ = 0.5f * full * (1.0f - 0.9f * min(1.0f, Div(t, end)));
    const Node line = LineAt(k, t);
    const float aside = Stray(k, t), x = -Sin(line.angle), y = Cos(line.angle);
    Sides s;
    s.ax = line.x + x * (aside - half_);
    s.ay = line.y + y * (aside - half_);
    s.bx = line.x + x * (aside + half_);
    s.by = line.y + y * (aside + half_);
    return s;
}
// The pieces it is drawn in, of the steps it was free to take: one to each, and none past its end.
int BranchPieces(Branch k, int free_) { return min(free_, k.steps); }
