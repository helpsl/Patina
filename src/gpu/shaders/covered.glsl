// A sum of what piece.glsl's pieces cover of a texel, as how often it is covered, to `most` 1024ths.
SHARED float Covered(uint sum, uint most) { return float(sum < most ? sum : most) * (1.0f / 1024.0f); }
