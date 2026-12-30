// Where a branch is along its line, once that is walked (branch_trace.glsl). Over branch.glsl, NodeAt, AtlasWidth, AtlasHeight
// and ChartOf.

// Its line `t` (0 to 1) along.
Node LineAt(Branch k, float t) {
    const int legs = BranchLegs(k), n = min(int(t * float(legs)), legs - 1);
    const float f = t * float(legs) - float(n);
    const Node a = NodeAt(n), b = NodeAt(n + 1);
    Node at;
    at.x = a.x + (b.x - a.x) * f;
    at.y = a.y + (b.y - a.y) * f;
    at.angle = a.angle + (b.angle - a.angle) * f;
    at.early = a.early + (b.early - a.early) * f;
    return at;
}
// Where it is itself: x, y, texels.
vec3 BranchPoint(Branch k, float t) {
    const Node at = LineAt(k, t);
    const float aside = Stray(k, t);
    return vec3(at.x - Sin(at.angle) * aside, at.y + Cos(at.angle) * aside, 0.0f);
}
// The texel its step `i` is on; -1: off its face.
int BranchTexel(Branch k, int i) {
    const vec3 at = BranchPoint(k, Div(float(i), float(k.steps)));
    if (at.x < 0.0f || at.y < 0.0f || at.x >= float(AtlasWidth()) || at.y >= float(AtlasHeight()))
        return -1;
    const uint idx = uint(at.y) * AtlasWidth() + uint(at.x);
    return ChartOf(idx) == k.face ? int(idx) : -1;
}
float EarlyAt(Branch k, int i) { return max(0.0f, LineAt(k, Div(float(i), float(k.steps))).early); }
bool Spent(Branch k, int i) { return LineAt(k, Div(float(i), float(k.steps))).early < k.until; }
// How many of its steps there are before it leaves its face, or its time is up.
int StepsFree(Branch k) {
    int i = 0;
    for (; k.steps > 0 && i <= k.steps && BranchTexel(k, i) >= 0 && !Spent(k, i); ++i) { }
    return i;
}
