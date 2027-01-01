// What the shaders know of the part being baked: read by both GLSL (common.glsl) and C++ (part_data.hpp), scalar
// layout. Addresses are into the bake's buffers.
struct PartData {
    // the mesh as laid out: 8 floats a vertex (position, normal, atlas UV), its face UVs, 3 indices a triangle,
    // and each triangle's chart (0xffffffff: none)
    uint64_t vertices, faceUV, indices, triChart;
    uint64_t chartScale;      // float a chart: its density
    uint64_t chartTexel;      // float: metres a texel
    uint64_t chartAngle;      // float: its turn in the atlas
    uint64_t tris;            // TriData a triangle
    uint64_t position, normal, uv, dist, chart;   // the texels' measures (surface.hpp)
    uint64_t uniforms;        // what the material's expressions make of its parameters alone: float
    uint64_t noises;          // NoiseCall each of its fbm()'s
    uint64_t images;          // the host's (image.glsl): uint
    uint64_t contacts;        // ContactMark each
    uint64_t height, vHeight;
    uint64_t albedo16, rough16, vAlbedo16, vRough16;   // what the fill reads: four halves
    uint64_t extra16, vExtra16;   // likewise: material.glsl's extra (0: nothing of it is wanted)
    uint64_t placement;       // float a texel
    uint64_t outAlbedo, outRough, outMask, outNormal, outVAlbedo, outVRough, outVNormal, outPlacement, outExtra, outVExtra;   // 8-bit, read back
    uint64_t flags;           // FlagData, read back
    uint64_t maps[32];        // the material's scalar maps, and what they are with the placement neutral (0: 0 everywhere)
    uint64_t neutral[32];
    uint64_t seed;            // the part's, mixed
    float poseR[9], poseT[3], poseScale;
    float texel;             // metres a texel, at the finest charts
    float wide[3];           // how much of what is measured round a texel is really so near (bands.glsl)
    float stockTurn[9], stockFrom[3], stockAt[3], stockScale;
    uint width, height2, triCount, mapCount;
    uint contactCount;
    uint split, samples, hasHeight, maskOn;
    uint placedMaps;          // a bit each map that reads the placement
    uint noiseCount;
    float tile;               // a texture that repeats (repeat.glsl): metres (0: none)
    uint tilePixels, tileMargin, tileImages;   // its texels, those round it, and how many times over it is drawn on, along each side
    uint tileFacing;
};
// A triangle ready to be found by texels.
struct TriData {
    float t[6], p[9], n[9];
    int x0, y0, x1, y1;       // the texels it may reach (x1 < x0: none)
    uint chart;
};
// One fbm() of a material, or noise() of its stock (stretch -1).
struct NoiseCall {
    float frequency, scale[3];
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
// A mark of a hand.
struct ContactMark {
    vec3 centre;
    float radius, strength;
};
// A texel by bucket (hash.comp): a value of its own (a float's bits), or its number.
struct TexelPoint {
    vec3 at;
    uint what;
};
// ---- What each shader is told (common.glsl's PARAMETERS): 84 bytes at most. Those that end in `ends` are of points hashed by
// cell: each bucket's end, its start the end of the one before; with them 1 / cell and the buckets' mask.
// Numbers are as wide as what is done with them asks: 32 bits where they are added or compared as the CPU's are, or are
// written by several at once (atomics have no fewer); halves for what is only averaged; 8 bits for what is read back.
struct NoParameters { uint none; };
// The material: of each texel's points (bands.glsl) those from..to - 1, in the order they are added up. Between the dispatches
// what they come to is kept at `looks`: `stride` vec4s a texel, and at `placements` a float, from `firstTexel` on (looks 0: all in one).
struct MaterialParameters { uint64_t looks, placements; uint from, to, firstTexel, stride; };
struct ClearParameters { uint64_t to; uint words, value; };
// What a pass may hang on: a texel is reached by the placement (the variant's normals do), a texel's variant differs (its
// images do), the placement mask has something in it (what is made of it does).
#define IF_REACHED 0
#define IF_DIFFERS 1
#define IF_PLACED 2
struct ConditionParameters {
    uint64_t dispatches;
    uint when;                // one of these
    uint count;
};
struct ScanParameters {
    uint64_t values;          // uint each
    uint64_t sums;            // uint a block of 512 (0: from nothing)
    uint count;
};
struct SoupParameters { uint64_t corners; };
struct BinParameters {
    uint64_t ends;            // uint a tile: how many; then where its run is, moving from its start to its end
    uint64_t list;            // uint: the triangles, tile by tile
    uint across;              // tiles
};
struct RasterParameters { uint64_t ends, list; uint across; };   // (as bin.comp left them)
struct PointsParameters {
    uint64_t first;           // uint a triangle: how many; then the first, and the total after the last
    uint64_t points, normals; // vec3 each
    uint64_t stream;
    uint64_t box;             // float[6]: they are kept in it
    float perArea;            // points a square metre
    uint count;
};
struct HashParameters {
    uint64_t ends, points, normals;      // of all of them: vec3 each
    uint64_t pointsOut, normalsOut;      // by bucket: vec3 (or TexelPoint) each; vec3 (0: not wanted)
    uint64_t values;                     // float a texel (0: its number)
    float perCell;
    uint count, mask;
};
struct NeighboursParameters {
    uint64_t ends, points, normals;
    uint64_t first, second;   // float a texel (second 0: not wanted)
    float perCell, radius;
    uint mask;
};
struct FacingParameters { uint64_t map; vec3 way; uint side; };   // side: 1 less the cosine's size
struct ContactParameters { uint64_t map; };
struct ExposureParameters {
    uint64_t open;            // float a texel
    uint64_t scene;           // RAYS: an acceleration structure; else occluders.hpp's nodes (0: nothing)
    uint64_t triangles;       // no RAYS: the nodes' triangles
    uint64_t ways;            // vec3 a ray
    float lift, reach;        // how far off the surface they start, and how far they look
    uint rays, around;        // around: the ways are round the texel's normal, else in the scene
};
struct SourceParameters { uint64_t values; uint neutral; };      // neutral, here and below: the maps with the placement neutral
struct BlurParameters {
    uint64_t ends, points, normals;      // TexelPoint, vec3
    uint64_t values, blurred;            // float a texel
    float perCell, radius;
    uint mask, many;          // many: each point is for a square of texels
};
struct BlurPointsParameters {
    uint64_t source;          // float a texel
    uint64_t points, normals; // vec3 a texel: a square's in the place of its first (1e30: none)
    uint64_t values;          // float
    int side, shift;          // BlurSquares
    float reach;
};
struct GutterParameters {
    uint64_t rings;           // uint a texel: the ring that set it and 1 (0: not yet)
    uint64_t first, second;   // the maps, float a texel (second 0: none)
    uint ring;                // 0: which texels are set to begin with
};
struct ScratchParameters {
    uint64_t covers;          // uint a texel, cleared: how much of it they cover, by their depth, in 1024ths
    uint64_t stream;
    float sweep, width;       // (width: metres)
    uint count, neutral;
};
struct FleckParameters { uint64_t covers, kind; uint neutral; };                            // covers: uint a texel, cleared, in 1024ths; FleckKind
// The flow's texels by cell: one hash for the nearest and for trails, one for pools (each for up to `radius`).
struct TexelHash {
    uint64_t ends, points;    // TexelPoint, with their numbers
    float perCell, radius;
    uint mask, unused;
};
struct FlowStartParameters {
    uint64_t kind;            // FlowKind
    uint64_t starts;          // uint a texel: how many drops start on it; then how many before it, and all of them after the last
    uint neutral;
};
struct FlowStepParameters {
    uint64_t kind, starts;    // FlowStartParameters'
    uint64_t grids;           // TexelHash, twice
    uint64_t water;           // uint64_t a texel, twice: what passed and what it left, in 2^-20 (added up by many at once)
    uint64_t scene, triangles;           // as ExposureParameters'
    uint64_t drops;           // Drop a slot
    uint slots;               // drops at a time, a slot each
    uint first;               // the first slot's drop, of all
    uint from, to;            // which of their steps (to 0: all of them, and of every slots'th drop after it too)
};
struct DriedParameters { uint64_t water, passed, left; };       // FlowStepParameters' water; float a texel each
struct NormalParameters {
    uint64_t heights;         // float a texel
    uint64_t bytes, halves;   // the normals: 8 bits, and four halves for the fill
    uint64_t other;           // the look's without the placement, to tell whether this one differs (0: this is it)
};
struct PyramidParameters {
    uint64_t source, smaller;
    uint64_t covers;          // uint a texel of the source (0: covered where there is a chart)
    uint64_t smallerCovers;   // of the smaller (0: written already)
    uint width, height;       // the source's
};
struct FillParameters {
    uint64_t smaller, covers; // pyramid.comp's, one after the other
    uint64_t bytes;
    uint srgb;
};
struct HalfParameters {
    uint64_t image;           // float a half texel
    uint64_t charts;          // int
    uint64_t rings;           // uint: the step that set it and 1 (0: not yet)
    uint ring;                // 1 to 8
};
struct HalfBytesParameters {
    uint64_t image, rings;    // HalfParameters'
    uint64_t smaller, covers; // pyramid.comp's of it: float, uint
    uint64_t bytes;
    uint width, height;
};
// The branches' (branch_*.comp): strokes `first` and the `count` after it; stroke j of tree s is number s + trees * j.
struct BranchParameters {
    uint64_t kind;            // BranchKind
    uint64_t stream;          // of their draws
    uint64_t steps;           // uint a stroke: how many are drawn
    uint64_t lines;           // float a texel: how early this level's get there, their lines alone
    uint64_t reached;         // float a texel: how early, all that are drawn
    uint64_t covers;          // uint a texel: how much of it they cover, in 1024ths (added up by many at once)
    uint64_t flaws, speeds;   // float a texel: how imperfect, and how fast it grows there (0: sound; as fast everywhere)
    uint trees, first, count;
    uint neutral;             // the maps with the placement neutral
};
struct CoveredParameters { uint64_t covers; uint most; };      // what is added up of pieces, in 1024ths; then a float each in its place, none over `most`
