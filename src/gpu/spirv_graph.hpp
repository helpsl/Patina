#pragma once

// A material's expressions as a compute shader: the shaders that work them out (material.comp, source.comp, ...)
// are compiled with a stand-in for them, whose body is written here at run time -- no shader compiler needed then.
// For WebGL2, which takes its shaders as text, the same body as GLSL.

#include "../material_impl.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace patina::gpu {

struct Noise {
    float frequency, scale[3];
    uint64_t salt;
    float octaves, stretch;
};

struct Shader {
    std::vector<uint32_t> code;      // the same for a material and its options, whatever its parameters' values
    std::vector<float> uniforms;    // what the expressions make of the parameters alone: read by the code, by number
    std::vector<Noise> noises;       // and its noises (shaders/part.h's NoiseCall)
    std::vector<int> maps;           // the maps it reads
};

// The same as GLSL ES 3.00: what goes between the braces of `void material_()`. (std::runtime_error: not one WebGL2 can do.)
struct ShaderText {
    std::string body;
    std::vector<float> uniforms;
    std::vector<Noise> noises;
    std::vector<int> maps;
};

struct GraphOptions {
    bool detailed = false, fine = false;   // the runtime detail layer's, the fine detail's (runtime_look.cpp)
    bool masked = false;                   // the placement mask left to the renderer
    bool height = false;                   // the height is wanted
    bool light = false;                    // the light let through is wanted
};

// A generator's expression, in place of `expression_`. Throws std::runtime_error on what it can't write.
Shader WriteExpression(const uint32_t* shader, size_t words, const detail::Expr& expr, const std::vector<detail::Val>& params);
// The material's lets and layers, in place of `material_`.
Shader WriteMaterial(const uint32_t* shader, size_t words, const Material::Impl& material, const GraphOptions& options,
                     const std::vector<detail::Val>& params);
// (what goes between the braces of `float expression_()`)
ShaderText WriteExpressionText(const detail::Expr& expr, const std::vector<detail::Val>& params);
ShaderText WriteMaterialText(const Material::Impl& material, const GraphOptions& options, const std::vector<detail::Val>& params);

} // namespace patina::gpu
