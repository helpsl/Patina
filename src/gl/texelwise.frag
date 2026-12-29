// Maps of a texel alone. uContacts: how near the marks of hands (a list: centre and radius, strength); else how it faces.
uniform int uContacts;   // -1: none of this
uniform highp sampler2D tContacts;
uniform vec3 uWay;
uniform bool uSide;
layout(location = 0) out vec4 oMap;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    float v = 0.0;
    if (ChartOf(idx) >= 0) {
        if (uContacts < 0)
            v = Facing(NormalOf(idx), uWay, uSide);
        else {
            vec3 p = PositionOf(idx);
            for (int i = 0; i < uContacts; ++i) {
                vec4 c = texelFetch(tContacts, ListAt(2u * uint(i)), 0);
                v += Touch(p - c.xyz, c.w, texelFetch(tContacts, ListAt(2u * uint(i) + 1u), 0).x);
            }
            v = min(1.0, v);
        }
    }
    oMap = vec4(v, 0, 0, 0);
}
