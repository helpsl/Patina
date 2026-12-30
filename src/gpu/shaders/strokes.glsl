// A line drawn over the texels of one chart, one text for C++ (generators.cpp), Vulkan and WebGL2, over what each has of
// the texels: AtlasWidth, AtlasHeight and ChartOf. Scratches (scratches.glsl) and branches (branches.glsl) are made of them.
struct Stroke {
    int face;       // the chart it stays on
    float x, y;     // where it starts, texels
    float angle, len, bend, depth;
    int steps;      // 0: none
};
// The texel its step `i` is on; -1: off the atlas.
int StrokeAt(Stroke k, int i) {
    const float t = Div(float(i), float(k.steps)), a = k.angle + k.bend * t;
    const float px = k.x + Cos(a) * k.len * t, py = k.y + Sin(a) * k.len * t;
    if (px < 0.0f || py < 0.0f || px >= float(AtlasWidth()) || py >= float(AtlasHeight()))
        return -1;
    return int(uint(py) * AtlasWidth() + uint(px));
}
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
