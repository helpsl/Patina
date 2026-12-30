// A generator's own expression at the texel (Here): its body is written from the material's graph.
#include "read.glsl"
#ifdef REPEAT
#include "repeat.glsl"
#endif
#include "noise.glsl"
#include "image.glsl"
#include "nodes.glsl"
#include "keep.glsl"
float expression_() { return KeepNodes(); }
