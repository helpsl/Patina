// Where a texel is on the triangle drawn, if it is near enough; the nearest one's stays, the first of those as near.
uniform highp sampler2D tCorners;
uniform float uPoseScale;
flat in int vTriangle;
flat in vec4 vCorner[3];
layout(location = 0) out vec4 oPosition;   // and its chart
layout(location = 1) out vec4 oNormal;     // and its metres a texel
layout(location = 2) out vec4 oUv;         // over its face, and how far outside it
vec4 Corner(int k, int what) { return texelFetch(tCorners, ListAt(uint(9 * vTriangle + 3 * k + what)), 0); }
void main() {
    vec2 c = gl_FragCoord.xy;   // (a texel's middle)
    Near near = NearTriangle(vCorner[0].xy - c, vCorner[1].xy - c, vCorner[2].xy - c);
    if (near.apart > float(kGutter))
        discard;
    gl_FragDepth = near.apart * 0.0625;   // (exact, and under 1)
    vec4 p[3] = vec4[3](Corner(0, 0), Corner(1, 0), Corner(2, 0)), n[3] = vec4[3](Corner(0, 1), Corner(1, 1), Corner(2, 1));
    oPosition = vec4(Between(p[0].xyz, p[1].xyz, p[2].xyz, near.weights), vCorner[0].z);
    oNormal = vec4(Normalised(Between(n[0].xyz, n[1].xyz, n[2].xyz, near.weights)), vCorner[0].w);
    oUv = vec4((Between(vec3(p[0].w, n[0].w, 0), vec3(p[1].w, n[1].w, 0), vec3(p[2].w, n[2].w, 0), near.weights) * uPoseScale).xy, near.apart, 0);
}
