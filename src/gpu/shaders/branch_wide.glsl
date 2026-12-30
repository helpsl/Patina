// A branch as wide as it is. Over branch_path.glsl, TexelSize and ChartScale.
// Half its width there, texels: `drawn` of its steps, thin at the last.
float BranchHalf(Branch k, float t, float end, float width) {
    const float full = Div(width, TexelSize()) * ChartScale(k.face) * max(0.15f, k.early * Clamp01(k.early));
    return 0.5f * max(1.0f, full * (1.0f - 0.8f * min(1.0f, Div(t, end))));
}
// How many texels to each side of its line are drawn.
int BranchLanes(Branch k, float width) { return min(24, int(BranchHalf(k, 0.0f, 1.0f, width) + 1.5f)); }
// The texel `lane` beside its step `i` of `drawn` (-1: none), and how early it gets there: a little less towards its sides.
struct Reached {
    int at;
    float early;
};
Reached BranchAt(Branch k, int i, int lane, int drawn, float width) {
    Reached r;
    r.at = -1;
    r.early = 0.0f;
    const float t = Div(float(i), float(k.steps)), next = Div(float(i + 1), float(k.steps));
    const vec3 c = BranchPoint(k, t), d = BranchPoint(k, next) - c;
    const float far = max(0.0001f, Root(d.x * d.x + d.y * d.y)), ax = Div(d.x, far), ay = Div(d.y, far);
    const float px = c.x - ay * float(lane), py = c.y + ax * float(lane);
    if (px < 0.0f || py < 0.0f || px >= float(AtlasWidth()) || py >= float(AtlasHeight()))
        return r;
    const uint x = uint(px), y = uint(py), at = y * AtlasWidth() + x;
    if (ChartOf(at) != k.face)
        return r;
    const float off = abs((float(y) + 0.5f - c.y) * ax - (float(x) + 0.5f - c.x) * ay);
    // (how much of the texel it covers hardly counts: it would look like getting there later, and leave gaps as it grows)
    const float covers = Clamp01(BranchHalf(k, t, Div(float(drawn), float(k.steps)), width) + 0.5f - off);
    if (covers < 0.3f)
        return r;
    r.at = int(at);
    r.early = max(0.02f, EarlyAt(k, i)) * (0.9f + 0.1f * covers);
    return r;
}
