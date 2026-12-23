#pragma once

// Images as binary PAM (P7, RGB_ALPHA): no dependencies, and most viewers and
// converters read them.

#include "mesh.hpp"

#include <string>

namespace patina {

bool WritePam(const Image& image, const std::string& path);

} // namespace patina
