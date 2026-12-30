// A generator's expression at a texel: its body is written at run time.
uniform bool uNeutral;   // the maps with the placement neutral
float Density(uint idx) {
    Here(idx);
    cNeutral = uNeutral;
    return DensityHere();
}
