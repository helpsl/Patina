// What a blur is of, at each texel (blur_points.glsl).
uniform highp sampler2D tValues;
float SourceAt(uint i) { return texelFetch(tValues, PlaceOf(i), 0).x; }
