#pragma once

// A part's bake, stage by stage, into a Recording: the same steps as bake.cpp's.

#include "prepared.hpp"
#include "recording.hpp"

#include <string>
#include <vector>

namespace patina::gpu {

// The images as the CPU will read them (size 0: not made).
struct Outputs {
    Recording::Output flags, albedo, rough, mask, normal, extra, height;
    Recording::Output vAlbedo, vRough, vNormal, vExtra, vHeight, placement;   // the variant's, and the placement mask, half as wide
    uint32_t halfWidth = 0, halfHeight = 0;
};

class Recorder {
public:
    Recorder(Recording& recording, Device& device, const PartInput& in, const Prepared& prepared);

    // `uploadBytes`: what the dry run found it uploads (0: this is it).
    Outputs record(uint64_t uploadBytes);

private:
    using Generator = Material::Impl::Generator;

    // Points (or texels) hashed by cell: `ends` as in part.h.
    struct Cloud {
        uint64_t ends = 0, points = 0, normals = 0;
        uint32_t mask = 0;
        float perCell = 0;
    };
    // An image to be halved: of a number a texel, or of four halves.
    struct Halved {
        uint64_t image;
        uint32_t width, height;
        bool oneNumber = false;
        uint64_t rings = 0;   // which texels are set (0: those of a chart)
    };
    // The part's data as one shader reads it: with what its own expressions read.
    struct PartCopy {
        void* written;
        uint64_t uniforms, noises;
        uint32_t noiseCount;
    };

    // ---- The part
    void uploadPart();
    void allocateMaps();
    Outputs allocateOutputs();
    void describePart();
    // Its place; what is there is written once everything's place is known (writePartCopies).
    uint64_t partFor(const Shader& shader);
    void writePartCopies() const;

    // ---- Shared by the stages
    template <class T>
    Push with(const T& parameters) const { return PushOf(partAddress, parameters); }
    template <class T>
    Push with(const Shader& shader, const T& parameters) { return PushOf(partFor(shader), parameters); }
    void everyTexel(const std::string& stage, const Spirv& shader, const Push& push, Condition when = Always, double firstItems = kFirstDispatchItems) {
        recording.dispatchTexels(stage, shader, push, width, height, when, firstItems);
    }
    void clear(uint64_t address, uint64_t words) { recording.clear(partAddress, address, words); }
    // Each number becomes the sum of those before it.
    void sumBefore(const std::string& stage, uint64_t address, uint32_t count);
    void sortByCell(const std::string& stage, const std::string& sumStage, const Spirv& counting, const Spirv& sorting, const HashParameters& by);
    // Two maps' texels just outside their faces, from those inside (second 0: one map).
    void gutter(uint64_t first, uint64_t second);

    // ---- What is measured of the solid (surface.cpp)
    void measure();
    void findTexels();
    // Points over the part, `spacing` apart, in cells of `radius` (PointCloud::add and build).
    Cloud cloud(float spacing, float radius, uint64_t seed, const PointCloud::Box& box);

    // ---- The generators' stages (plan.hpp)
    void generate();
    void draw(const Generator& gen, const Prepared::Generator& stage);
    void prepareRays();
    void buildStructure(const VkAccelerationStructureGeometryKHR& geometry, uint32_t count, VkAccelerationStructureTypeKHR type, uint64_t* reference);
    // The texels inside their faces in cells of `radius`, with a value each (0: their numbers); or what is in their places,
    // `each` texels to one.
    Cloud texelGrid(float radius, uint64_t values, bool withNormals) { return gridOf(data.position, data.normal, 1, radius, values, withNormals); }
    Cloud gridOf(uint64_t points, uint64_t normals, float each, float radius, uint64_t values, bool withNormals);
    // What pieces cover of each texel, added up at `covers`, becomes a map in its place: to `most` 1024ths.
    void keepCover(const char* stage, uint64_t covers, uint32_t most);
    // `neutral`: over the maps with the placement neutral.
    void scratches(const Generator& gen, const Prepared::Generator& stage, uint64_t to, bool neutral);
    void flecks(const Generator& gen, const Prepared::Generator& stage, uint64_t to, bool neutral, bool undirected);
    void blur(const Generator& gen, const Prepared::Generator& stage, uint64_t to, bool neutral);
    void branches(const Prepared::Generator& stage, uint64_t reached, uint64_t covers, bool neutral);
    void flow(const Generator& gen, const Prepared::Generator& stage, uint64_t wet, uint64_t deposit, bool neutral);
    void facing(const Generator& gen, uint64_t to);
    void exposure(const Generator& gen, uint64_t to);

    // ---- The look: the material, the fill and the 8 bits
    void shade(Outputs& out);
    void material();
    void allocateLook(Outputs& out);
    void allocatePyramid();
    void halveRepeatedly(const Halved& from, bool markCovered, Condition when);
    void fill(uint64_t image, const Recording::Output& to, bool srgb, Condition when);
    // `other`: the images to tell it apart from (0: none).
    void normals(uint64_t heights, const Recording::Output& to, uint64_t other, Condition when);
    // The passes on this condition that follow run only if it is so.
    void only(Condition when);
    void finishVariant(const Outputs& out);
    void finishPlacementMask(const Outputs& out);

    Recording& recording;
    Device& device;
    const PartInput& in;
    const Prepared& prepared;
    const uint32_t width, height;   // the atlas
    const uint64_t texels;
    const float texel;              // metres, at the finest charts
    const std::string ofTexel;      // its size, about: in the name of a stage whose texels take as long as they are large

    PartData data{};
    uint64_t partAddress = 0;       // where shaders with no expression of their own find it
    std::vector<PartCopy> partCopies;
    uint64_t rayScene = 0, rayTris = 0;
    uint64_t normal16 = 0;
    uint64_t pyramid = 0, pyramidCovers = 0;   // an image's smaller ones, one after the other, and which of their texels are covered
    bool coversMarked = false;
};

} // namespace patina::gpu
