#pragma once

// A material's expressions as a compute shader: the shaders that work them out (material.comp, source.comp, ...)
// are compiled with a stand-in for them, whose body is written here at run time -- no shader compiler needed then.

#include "../material_impl.hpp"

#include <cstdint>
#include <vector>

namespace patina::gpu {

struct Noise {
    double frequency, scale[3];
    uint64_t salt;
    float octaves, stretch;
};

struct Shader {
    std::vector<uint32_t> code;      // the same for a material and its options, whatever its parameters' values
    std::vector<double> uniforms;    // what the expressions make of the parameters alone: read by the code, by number
    std::vector<Noise> noises;       // and its fbm()'s (shaders/part.h's NoiseCall)
};

struct GraphOptions {
    bool detailed = false, fine = false;   // the runtime detail layer's, the fine detail's (bake.cpp)
    bool masked = false;                   // the placement mask left to the renderer
    bool height = false;                   // the height is wanted
};

// A generator's expression, in place of `expression_`. Throws std::runtime_error on what it can't write.
Shader WriteExpression(const uint32_t* shader, size_t words, const detail::Expr& expr, const std::vector<detail::Val>& params);
// The material's lets and layers, in place of `material_`.
Shader WriteMaterial(const uint32_t* shader, size_t words, const Material::Impl& material, const GraphOptions& options,
                     const std::vector<detail::Val>& params);

} // namespace patina::gpu
