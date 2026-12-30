// What the pieces added up, as a map.
//@ covered.glsl
uniform highp sampler2D tSum;
uniform uint uMostCover;
layout(location = 0) out float oMap;
void main() { oMap = Covered(uint(texelFetch(tSum, ivec2(gl_FragCoord.xy), 0).x), uMostCover); }
