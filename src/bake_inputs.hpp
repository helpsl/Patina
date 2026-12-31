#pragma once

// What a bake works out before its first texel, the same for the CPU's (bake.cpp) and the GPU's (gpu/gpu_bake.cpp).

#include <patina/bake.hpp>

#include "generators.hpp"
#include "material_impl.hpp"

#include <vector>

namespace patina::detail {

const Material::Impl& MaterialOf(const Look& look);
// The material's parameters, as the look overrides them.
std::vector<Val> ParamsOf(const Material::Impl& m, const Look& look);
// Where the part is in its stock (m.stock >= 0).
StockFrame StockOf(const Material::Impl& m, const std::vector<Val>& params, const Pose& pose);
// Toward what a generator looks, in the bake's frame (not normalised).
Vec3 DirectionOf(const Material::Impl::Generator& g, const BakeOptions& options);
// A `branches` generator's, `once`: the parameters.
BranchOptions BranchOptionsOf(const Material::Impl::Generator& g, const BakeOptions& options, const ExprContext& once);

// Bakes a mesh whose UVs are the atlas's already, with nothing round it: on whichever device bakes parts.
Textures BakeLaidOut(const Mesh& mesh, const Atlas& atlas, const Look& look, const BakeOptions& options, bool normals);

// Takes the light let through out of the image it shares with a film or a growth until then (material.glsl's extra).
void SeparateTransmission(Textures& textures, bool hasFilmOrGrowth);

} // namespace patina::detail
