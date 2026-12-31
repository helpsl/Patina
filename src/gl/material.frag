// The material, texel by texel: a band of the atlas's rows at a time, as many as the images drawn to have.
uniform int uPass;      // 0: the part by itself (or, with no split, as it is), 1: as it is placed
uniform int uFirstRow;
layout(location = 0) out vec4 oAlbedo;
layout(location = 1) out vec4 oRough;
layout(location = 2) out vec4 oMaskHeight;
layout(location = 3) out vec4 oPlacedExtra;   // (its first alone, for a material with no film or growth)
#ifdef LIGHT
layout(location = 4) out vec4 oLight;   // let through scattered, and straight
#endif
void main() {
    uvec2 at = uvec2(ivec2(gl_FragCoord.xy) + ivec2(0, uFirstRow));
    uint idx = at.y * P.width + at.x;
    oAlbedo = oRough = oMaskHeight = vec4(0);
    oPlacedExtra = vec4(0);
#ifdef LIGHT
    oLight = vec4(0);
#endif
    if (at.y >= P.height2 || ChartOf(idx) < 0)
        return;
    WorkOut(idx, at, uPass, uPass + 1);
    oAlbedo = cLooks[uPass].albedo;
    oRough = cLooks[uPass].rough;
    oMaskHeight = vec4(cLooks[uPass].mask, cLooks[uPass].height);
    oPlacedExtra = vec4(cPlacement, cLooks[uPass].extra.xy, 1);
#ifdef LIGHT
    oLight = vec4(cLooks[uPass].extra.zw, 0, 1);
#endif
}
