// patina_detail_noise: a material's runtime detail noise as a tiling texture.
//
//   patina_detail_noise "SMART" MATERIAL_DIR OUT.pam [--size n] [--tile metres]
//
// SMART: a smart block asking for the detail layer ("detail": true). The
// texture covers --tile metres (default 0.1) in --size texels (default 1024);
// the renderer tiles it over the part at that size (there: TextureEncoder
// OUT.pam textures NAME --linear).

#include <patina/pam.hpp>
#include <patina/patina.h>
#include <patina/bake.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: patina_detail_noise SMART MATERIAL_DIR OUT.pam [--size n] [--tile metres]\n");
        return 2;
    }
    uint32_t size = 1024;
    double tile = 0.1;
    for (int i = 4; i + 1 < argc; ++i) {
        if (!std::strcmp(argv[i], "--size"))
            size = static_cast<uint32_t>(std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--tile"))
            tile = std::atof(argv[++i]);
    }
    PatinaDetailLook d{};
    if (!patina_detail_look(argv[1], argv[2], &d)) {
        std::fprintf(stderr, "no detail layer for that smart block\n");
        return 1;
    }
    // (as a host makes it: the chips' noise, or the fine detail's texture)
    uint8_t* rgba = patina_detail_noise(&d, size, tile);
    if (!rgba) {
        std::fprintf(stderr, "no texture for that detail\n");
        return 1;
    }
    patina::Image image{size, size, std::vector<uint8_t>(rgba, rgba + size_t(size) * size * 4)};
    patina_free(rgba);
    if (!patina::WritePam(image, argv[3])) {
        std::fprintf(stderr, "can't write %s\n", argv[3]);
        return 1;
    }
    std::printf("%s: %u x %u over %.3f m (%.3f mm a texel)\n", argv[3], size, size, tile, tile * 1000 / size);
    for (uint32_t k = 0; k < d.layerCount; ++k)
        std::printf("layer %u: albedo %.4f %.4f %.4f roughness %.3f metalness %.3f\n", k, d.albedo[k][0], d.albedo[k][1],
                    d.albedo[k][2], d.roughness[k], d.metalness[k]);
    return 0;
}
