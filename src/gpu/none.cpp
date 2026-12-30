// Built without Vulkan: every bake is the CPU's.

#include "gpu.hpp"

namespace patina::gpu {

std::optional<Textures> Bake(const PartInput&, std::string&) { return std::nullopt; }
void UseDevice(bool) { }
void SetPace(double, double) { }
void ReleaseMemory() { }
void Close() { }
uint32_t BakesAtOnce() { return 1; }
void FailNext(Failure, bool) { }
void DispatchGroups(uint32_t) { }
uint64_t BakesDone() { return 0; }

} // namespace patina::gpu
