// How the shared shaders read the bake in WebGL2: from textures, by the texel's number as in Vulkan's buffers. Vulkan's
// own: src/gpu/shaders/part.h, common.glsl and read.glsl.
struct PartData {
    uint width, height2, split, samples, maskOn, noiseCount;
    uvec2 seed;
    float texel, wide[3], tile;
    uint tilePixels, tileMargin, tileImages, tileFacing;
    float stockTurn[9], stockFrom[3], stockAt[3], stockScale;
};
uniform PartData P;
uniform highp sampler2D tPosition;     // and the texel's chart (-1: none)
uniform highp sampler2D tNormal;       // and its metres a texel
uniform highp sampler2D tUv;           // and how far outside its face it is, in texels
uniform highp sampler2DArray tMaps;    // those that are read
uniform highp sampler2D tCharts;       // each chart's density and its turn in the atlas

ivec2 PlaceOf(uint i) { return ivec2(i % P.width, i / P.width); }
vec3 PositionOf(uint i) { return texelFetch(tPosition, PlaceOf(i), 0).xyz; }
vec3 NormalOf(uint i) { return texelFetch(tNormal, PlaceOf(i), 0).xyz; }
int ChartOf(uint i) { return int(texelFetch(tPosition, PlaceOf(i), 0).w); }
bool InsideFace(uint i) { return ChartOf(i) >= 0 && texelFetch(tUv, PlaceOf(i), 0).z < kInside; }
uint AtlasWidth() { return P.width; }
uint AtlasHeight() { return P.height2; }
float TexelSize() { return P.texel; }
uint TilePixels() { return P.tilePixels; }
uint TileMargin() { return P.tileMargin; }
uint TileImages() { return P.tileImages; }

// A list too long for a uniform: a texture this many across (drawing.hpp).
#define kListWidth 2048u
ivec2 ListAt(uint i) { return ivec2(i % kListWidth, i / kListWidth); }
float ChartScale(int chart) { return texelFetch(tCharts, ListAt(uint(chart)), 0).x; }
float ChartAngle(int chart) { return texelFetch(tCharts, ListAt(uint(chart)), 0).y; }
