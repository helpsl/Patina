// Built without Vulkan: every bake is the CPU's.

#include "gpu.hpp"

namespace patina::gpu {

std::optional<Textures> Bake(const PartInput&) { return std::nullopt; }
void UseDevice(bool) { }
void ReleaseMemory() { }
void Close() { }
uint32_t BakesAtOnce() { return 1; }
void FailNext(Failure) { }

} // namespace patina::gpu
