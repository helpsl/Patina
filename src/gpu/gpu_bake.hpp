#pragma once

#include "device.hpp"

#include <memory>

namespace patina::gpu {

// The part baked on the device, or a GpuError: what to do about one is gpu_policy.cpp's.
Textures BakeOn(const std::shared_ptr<Device>& device, const PartInput& in);

} // namespace patina::gpu
