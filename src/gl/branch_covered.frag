// What the pieces added up, as a map.
//@ branch_covered.glsl
uniform highp sampler2D tSum;
layout(location = 0) out float oMap;
void main() { oMap = Covered(uint(texelFetch(tSum, ivec2(gl_FragCoord.xy), 0).x)); }
