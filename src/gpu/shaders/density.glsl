// The generator's own expression at a texel (its parameters have `neutral`). Over expr.glsl.
#include "density_here.glsl"
float Density(uint idx) {
    Here(idx);
    cNeutral = push.by.neutral != 0;
    return DensityHere();
}
