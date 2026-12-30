#pragma once

// The images a host gives a material (Look::images), as its expressions sample them.

#include "material_impl.hpp"
#include "shared_shaders.hpp"

#include <vector>

namespace patina::detail {

// All the material names, in its order, in words as gpu/shaders/image.glsl reads them (none: it names none).
std::vector<uint32_t> ImageWords(const Material::Impl& m, const Look& look);

namespace shared {
struct Images {
    const uint32_t* words;
    uint32_t ImageWord(uint32_t i) const { return words[i]; }
#include "gpu/shaders/image.glsl"
};
} // namespace shared

} // namespace patina::detail
