// How near each texel is to the marks of hands (a list: centre and radius, strength).
uniform uint uContacts;
uniform highp sampler2D tContacts;
layout(location = 0) out float oMap;
void main() {
    uvec2 at = uvec2(gl_FragCoord.xy);
    uint idx = at.y * P.width + at.x;
    oMap = 0.0;
    if (ChartOf(idx) < 0)
        return;
    vec3 p = PositionOf(idx);
    for (uint i = 0u; i < uContacts; ++i) {
        vec4 c = texelFetch(tContacts, ListAt(2u * i), 0);
        oMap += Touch(p - c.xyz, c.w, texelFetch(tContacts, ListAt(2u * i + 1u), 0).x);
    }
    oMap = min(1.0, oMap);
}
