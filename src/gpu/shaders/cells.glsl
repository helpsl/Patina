// Points hashed by the cell they lie in, and what the atlas's texels are measured by: for the shaders of both APIs.
const float kInside = 1e-3f;   // a texel this near its face, in texels, is on it
const int kGutter = 4;
SHARED ivec3 CellOf(vec3 p, float perCell) { return ivec3(floor(p * perCell)); }
SHARED uint Bucket(ivec3 c, uint mask) { return BucketOf(c.x, c.y, c.z, mask); }
