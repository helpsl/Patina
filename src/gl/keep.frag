// What later stages read of a band of the material: the colours as halves, for the fill, and the height.
uniform highp sampler2D tAlbedo, tRough, tMaskHeight;
uniform int uFirstRow;
layout(location = 0) out vec4 oAlbedo;
layout(location = 1) out vec4 oRough;
layout(location = 2) out float oHeight;
vec4 Halves(vec4 v) { return vec4(ToHalf(v.x), ToHalf(v.y), ToHalf(v.z), ToHalf(v.w)); }
void main() {
    ivec2 at = ivec2(gl_FragCoord.xy) - ivec2(0, uFirstRow);
    oAlbedo = Halves(texelFetch(tAlbedo, at, 0));
    oRough = Halves(texelFetch(tRough, at, 0));
    oHeight = texelFetch(tMaskHeight, at, 0).w;
}
