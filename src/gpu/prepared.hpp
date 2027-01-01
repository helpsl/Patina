#pragma once

// What the CPU works out of a part before its upload: the same for the dry run and the real one.

#include "../bake_inputs.hpp"
#include "device.hpp"
#include "spirv_graph.hpp"

#include <patina/occluders.hpp>

#include <cstdint>
#include <vector>

namespace patina::gpu {

struct Prepared {
    const Material::Impl& material;
    std::vector<detail::Val> params;

    std::vector<uint32_t> triChart;      // each triangle's (0xffffffff: none)
    std::vector<float> chartScale, chartTexel, chartAngle;
    uint64_t tileTrianglePairs = 0;      // at most so many (bin.comp)
    std::vector<float> triArea;          // square metres
    std::vector<float> contacts;         // ContactMark each
    std::vector<uint32_t> images;        // the host's (images.hpp)
    std::vector<Occluders::Node> nodes;   // for a device with no rays, if the material needs them
    std::vector<Occluders::Tri> tris;

    bool split = false, masked = false, hasHeight = false, extra = false;
    GraphOptions graph;
    Shader look;                         // the material's lets and layers

    struct Generator {
        Shader shader;                   // its expression's
        Shader stops, drawn;             // branches: the operations after the first (branch_tree.glsl)
        Shader flaws, speeds;            // and what the surface is like, if it says (source.comp)
        bool read = true;                // anything reads what it draws (else there is no more of it here)
        bool placed = false;             // it reads the part's placement itself
        bool readsPlacement = false;     // it, or a map it reads: with the placement neutral its map is another
        detail::BranchOptions branches;
        float amount = 0;
        int map = 0;                     // the first it draws
    };
    std::vector<Generator> generators;   // as the material's
    int maps = 5;
    uint32_t readMaps = 0;               // a bit each map that is read: the others aren't drawn
    uint32_t placedMaps = 0;             // and each of those that reads the placement
};

Prepared Prepare(const Device& device, const PartInput& in);

} // namespace patina::gpu
