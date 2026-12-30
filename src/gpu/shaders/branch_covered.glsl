// A sum of what branch_piece.glsl's pieces cover of a texel, as how often it is covered, to twice.
SHARED float Covered(uint sum) { return float(sum < 2048u ? sum : 2048u) * (1.0f / 1024.0f); }
