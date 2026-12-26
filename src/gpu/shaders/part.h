// What the shaders know of the part being baked: read by both GLSL (common.glsl) and C++ (gpu_bake.cpp), scalar
// layout. Addresses are into the bake's buffers.
struct PartData {
    // the mesh as laid out: 8 floats a vertex (position, normal, atlas UV), its face UVs, 3 indices a triangle,
    // and each triangle's chart (0xffffffff: none)
    uint64_t vertices, faceUV, indices, triChart;
    uint64_t chartScale;      // float a chart: its density
    uint64_t chartTexel;      // float: metres a texel
    uint64_t chartAngle;      // double
    uint64_t tris;            // TriData a triangle
    uint64_t position, normal, uv, dist, chart;   // the texels' measures (surface.hpp)
    uint64_t uniforms, uniformsD;   // what the material's expressions make of its parameters alone: float, double
    uint64_t noises;          // NoiseCall each of its fbm()'s
    uint64_t contacts;        // double[5]: centre, radius, strength
    uint64_t height, vHeight;
    uint64_t albedo16, rough16, vAlbedo16, vRough16;   // what the fill reads: four halves
    uint64_t placement;       // float a texel
    uint64_t outAlbedo, outRough, outMask, outNormal, outVAlbedo, outVRough, outVNormal, outPlacement;   // 8-bit, read back
    uint64_t flags;           // FlagData, read back
    uint64_t maps[32];        // the material's scalar maps, and what they are with the placement neutral (0: 0 everywhere)
    uint64_t neutral[32];
    uint64_t seed;            // the part's, mixed
    double poseR[9], poseT[3], poseScale;
    double stockTurn[9], stockFrom[3], stockAt[3], stockScale;
    double texel;             // metres a texel, at the finest charts
    uint width, height2, triCount, mapCount;
    uint contactCount;
    uint split, samples, hasHeight, wantNormal, maskOn;
    uint placedMaps;          // a bit each map that reads the placement
    uint noiseCount;
};
// A triangle ready to be found by texels.
struct TriData {
    double t[6], p[9], n[9];
    int x0, y0, x1, y1;       // the texels it may reach (x1 < x0: none)
    uint chart, pad;
};
// One fbm() of a material.
struct NoiseCall {
    double frequency, scale[3];
    uint64_t salt;
    float octaves, stretch;   // (the largest of the scales)
};
// Read by the CPU with the images.
struct FlagData {
    uint variant;             // a texel's variant differs in 8 bits (1 colours, 2 normals)
    uint placement;           // the placement mask has something in it
    uint reached;             // some texel is reached by the placement
    uint placed8;             // and it shows at half the texels, in 8 bits
};
