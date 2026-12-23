#include <patina/pam.hpp>

#include <fstream>

namespace patina {

bool WritePam(const Image& image, const std::string& path) {
    std::ofstream f(path, std::ios::binary);
    f << "P7\nWIDTH " << image.width << "\nHEIGHT " << image.height
      << "\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n";
    f.write(reinterpret_cast<const char*>(image.rgba.data()), static_cast<std::streamsize>(image.rgba.size()));
    return static_cast<bool>(f);
}

} // namespace patina
