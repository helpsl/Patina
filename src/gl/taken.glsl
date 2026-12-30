// What branches ask of those drawn before them (branch_walk.glsl).
uniform highp sampler2D tSettled, tLines;
float Taken(uint i) { return max(texelFetch(tSettled, PlaceOf(i), 0).x, texelFetch(tLines, PlaceOf(i), 0).x); }
