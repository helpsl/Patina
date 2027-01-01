// Points hashed by cell (cells.glsl), from lists: the buckets' ends, and by bucket where each point is and its normal.
uniform highp usampler2D tEnds;
uniform highp sampler2D tPoints;
uniform highp sampler2D tPointNormals;
uniform float uPerCell, uRadius;
uniform uint uMask;
uint BucketFrom(uint b) { return b == 0u ? 0u : texelFetch(tEnds, ListAt(b - 1u), 0).x; }
uint BucketTo(uint b) { return texelFetch(tEnds, ListAt(b), 0).x; }
vec4 TexelAt(uint i) { return texelFetch(tPoints, ListAt(i), 0); }
vec3 PointAt(uint i) { return TexelAt(i).xyz; }
vec3 PointNormalAt(uint i) { return texelFetch(tPointNormals, ListAt(i), 0).xyz; }
uniform highp sampler2D tValues;
float ValueBy(float texel) { return texelFetch(tValues, PlaceOf(uint(texel)), 0).x; }
uniform bool uMany;   // (a blur: each point is for a square of texels)
bool ForMany() { return uMany; }
