#pragma once

// What a bake reads, hashed: a host bakes again exactly when a key changes.

#include "part_desc.hpp"
#include "smart_block.hpp"

#include <cstdint>
#include <string>

namespace patina::detail {

// For the look's seeds: the same on every platform (std::hash isn't).
uint64_t NameHash(const std::string& name);

// The mesh as given.
std::string MeshKey(const PatinaMeshDesc& mesh);

std::string PartKey(const PatinaPartDesc& part);
// The same without the mesh, which counts only by its key and its bounds where the part is posed (patina_mesh_summary).
std::string PartKeyWith(const PatinaPartDesc& part, const std::string& meshKey, const Box& posedBounds);

std::string RepeatingKey(const SmartBlock& smart, const PatinaTileDesc& tile, const RepeatingTile& square);

} // namespace patina::detail
