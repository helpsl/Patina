// A branch's line, walked leg by leg over what the surface is like. It feels for imperfections to either side ahead, and
// turns to them, so it comes to a scratch and runs along it; and where growth is slow it is later to get on. Over
// branch.glsl, AtlasWidth, AtlasHeight, ChartOf, and Flaw and Speed: how imperfect a texel is and how fast it grows there, 0 to 1.
Node cNodes[kMostLegs + 1];
Node NodeAt(int n) { return cNodes[n]; }

int TexelOver(Branch k, float x, float y) {
    if (x < 0.0f || y < 0.0f || x >= float(AtlasWidth()) || y >= float(AtlasHeight()))
        return -1;
    const uint idx = uint(y) * AtlasWidth() + uint(x);
    return ChartOf(idx) == k.face ? int(idx) : -1;
}
float FlawOver(Branch k, float x, float y) {
    const int at = TexelOver(k, x, y);
    return at < 0 ? 0.0f : Clamp01(Flaw(uint(at)));
}
// The most imperfect it finds ahead, `aside` radians from its way.
float FlawAhead(Branch k, float x, float y, float angle, float leg) {
    float most = 0.0f;
    for (int q = 1; q <= 2; ++q) {
        const float far = max(2.0f, leg * 0.8f) * float(q);
        most = max(most, FlawOver(k, x + Cos(angle) * far, y + Sin(angle) * far));
    }
    return most;
}
// Its nodes 0 to `last`.
void Trace(Branch k, float follow, int last) {
    const int legs = BranchLegs(k);
    const float leg = Div(k.len, float(legs));
    float x = k.x, y = k.y, early = k.early, swerve = 0.0f;
    for (int n = 0; n <= last && n <= legs; ++n) {
        const float t = Div(float(n), float(legs)), angle = k.angle + 2.0f * k.bend * t + swerve;
        cNodes[n].x = x;
        cNodes[n].y = y;
        cNodes[n].angle = angle;
        cNodes[n].early = early;
        const float c = Cos(angle), s = Sin(angle), aside = Stray(k, t), px = x - s * aside, py = y + c * aside;
        const int at = TexelOver(k, px, py);
        const float speed = at < 0 ? 1.0f : max(0.02f, Clamp01(Speed(uint(at))));
        early = early - Div(leg, speed * k.whole);
        if (follow > 0.0f) {
            const float left = max(FlawAhead(k, px, py, angle + 0.3f, leg), FlawAhead(k, px, py, angle + 0.8f, leg));
            const float right = max(FlawAhead(k, px, py, angle - 0.3f, leg), FlawAhead(k, px, py, angle - 0.8f, leg));
            swerve = max(-1.3f, min(1.3f, swerve * 0.95f + follow * (left - right)));
        }
        x = x + c * leg;
        y = y + s * leg;
    }
}
