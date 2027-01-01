// Built without Vulkan: every bake is the CPU's.

#include "gpu.hpp"

namespace patina::gpu {

std::optional<Textures> Bake(const PartInput&, std::string&) { return std::nullopt; }
void UseDevice(bool) { }
void SetPace(double, double) { }
void SetMostMemory(uint64_t) { }
double LongestSubmission(bool) { return 0; }
void ReleaseMemory() { }
void Close() { }
uint32_t BakesAtOnce() { return 1; }
void FailNext(Failure, bool) { }
void DispatchGroups(uint32_t) { }
void WaveStarts(double) { }
double LastBake() { return 0; }
uint64_t BakesDone() { return 0; }
std::string DeviceName(std::string& why) { return why = "built without Vulkan", std::string(); }

} // namespace patina::gpu
