// A branch as wide as it is: a piece with four corners for each of its steps, and how much of each texel one covers, worked
// out and not sampled, so that a line much finer than a texel is there, faintly. A piece's ends are its neighbours' too:
// there is no gap and no overlap between them. Over branch_path.glsl, TexelSize and ChartScale.

// Its two sides at one point of its line, texels.
struct Sides {
    float ax, ay, bx, by;
};
struct Piece {
    Sides from, to;
};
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
// The texels it may cover, along one axis: `lo` to `hi` of a piece's four numbers, in an atlas so long.
int PieceFrom(float a, float b, float c, float d) { return max(0, int(floor(min(min(a, b), min(c, d))))); }
int PieceTo(float a, float b, float c, float d, uint size) { return min(int(size) - 1, int(floor(max(max(a, b), max(c, d))))); }

// The integral of x cut to 0..1.
float Ramp(float x) { return x <= 0.0f ? 0.0f : x < 1.0f ? 0.5f * x * x : x - 0.5f; }
// How much of the square from (0, 0) to (1, 1) is to the right of an edge, over the rows the edge goes through: less than 0
// where it goes up them. Those of a shape's edges, all the way round it, add up to the area they share.
float Beyond(float x0, float y0, float x1, float y1) {
    const float lo = Clamp01(y0), hi = Clamp01(y1);
    if (lo == hi)
        return 0.0f;
    const float slope = Div(x1 - x0, y1 - y0), a = x0 + (lo - y0) * slope, b = x0 + (hi - y0) * slope;
    const float left = abs(b - a) < 0.01f ? Clamp01((a + b) * 0.5f) : Div(Ramp(b) - Ramp(a), b - a);
    return (hi - lo) * (1.0f - left);
}
// What it covers of texel (x, y), in 1024ths: whole numbers, so that all that cover a texel add up to the same in any order.
uint CoverOf(Piece p, int x, int y) {
    const float u = float(x), v = float(y);
    const float ax = p.from.ax - u, ay = p.from.ay - v, bx = p.from.bx - u, by = p.from.by - v;
    const float cx = p.to.bx - u, cy = p.to.by - v, dx = p.to.ax - u, dy = p.to.ay - v;
    const float area = Beyond(ax, ay, bx, by) + Beyond(bx, by, cx, cy) + Beyond(cx, cy, dx, dy) + Beyond(dx, dy, ax, ay);
    return uint(min(1.0f, abs(area)) * 1024.0f + 0.5f);
}
