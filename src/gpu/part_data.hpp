#pragma once

// What the shaders are told (shaders/part.h), as C++.

#include "../generators.hpp"

#include <cstdint>
#include <cstring>
#include <type_traits>

namespace patina::gpu {

using uint = uint32_t;
using vec3 = Vec3;
#include "shaders/part.h"

static_assert(sizeof(detail::shared::BranchKind) == 14 * 4 && sizeof(detail::shared::FleckKind) == 7 * 4
              && sizeof(detail::shared::FlowKind) == 8 * 4 && sizeof(TexelPoint) == 16
              && sizeof(detail::shared::Drop) == 40);

// What must be so for a pass to run (condition.comp).
enum Condition { Always = -1, Reached = IF_REACHED, Differs = IF_DIFFERS, Placed = IF_PLACED, kConditions };

// What a dispatch is told (common.glsl): a shader's own parameters between the part and its first group.
struct Push {
    uint64_t part = 0;
    char parameters[84] = {};
    uint32_t firstGroup = 0;
};
static_assert(sizeof(Push) == 96);

template <class T>
Push PushOf(uint64_t part, const T& parameters) {
    static_assert(sizeof(T) <= sizeof(Push::parameters) && std::is_trivially_copyable_v<T>);
    Push out;
    out.part = part;
    std::memcpy(out.parameters, &parameters, sizeof(T));
    return out;
}

} // namespace patina::gpu
