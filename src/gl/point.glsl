// A point on a texel, as deep as its value, for the depth test to keep the most (gl/scratches.frag).
flat out float vDepth;
void NoPoint() {
    gl_PointSize = 1.0;
    vDepth = 0.0;
    gl_Position = vec4(2, 2, 2, 1);
}
void PointOn(uint at, float value) {
    vDepth = value;
    gl_Position = vec4((float(at % P.width) + 0.5) / float(P.width) * 2.0 - 1.0, (float(at / P.width) + 0.5) / float(P.height2) * 2.0 - 1.0, 0, 1);
}
