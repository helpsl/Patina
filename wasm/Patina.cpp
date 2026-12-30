// Patina as a WebAssembly module: patina.h's functions, those that take structs as plain arguments, and the browser's WebGL2
// for patina_use_webgl2, whose functions are imported ("gl"). Patina.mjs calls it.

#include <patina/patina.h>

#include "gl/context.hpp"
#include "gl/gl_bake.hpp"

#include <cstring>

#define X(R, name, ...) __attribute__((import_module("gl"), import_name(#name))) R Import##name(__VA_ARGS__);
extern "C" {
PATINA_GL(X)
}
#undef X

namespace {

void* GlProc(const char* name) {
#define X(R, fn, ...)                 \
    if (!std::strcmp(name, "gl" #fn)) \
        return reinterpret_cast<void*>(&Import##fn);
    PATINA_GL(X)
#undef X
    return nullptr;
}

} // namespace

#define EXPORT(name) __attribute__((export_name(#name)))

extern "C" {

// What a thread's variables ask to have destroyed when it ends: this one doesn't.
__attribute__((weak)) int __cxa_thread_atexit(void (*)(void*), void*, void*) { return 0; }

EXPORT(use_webgl2) int UseWebGL2(int use, char* error, uint32_t errorSize) { return patina_use_webgl2(use ? &GlProc : nullptr, error, errorSize); }
EXPORT(webgl2_bakes) double WebGL2Bakes() { return static_cast<double>(patina::gl::Bakes()); }

// `place`: the pose (rotation, scale, translation: 13), then the weather's up, rain and sun (9); `contacts`: 5 each (centre,
// radius, strength); doubles.
EXPORT(bake) PatinaBaked* BakePart(const char* name, const float* positions, const float* normals, const float* uvs, uint32_t vertexCount,
                                   const uint32_t* indices, uint32_t indexCount, const uint32_t* faces, uint32_t faceCount, const double* place,
                                   const double* contacts, uint32_t contactCount, const char* smart, int mode, const PatinaInputImage* images, uint32_t imageCount,
                                   char* error, uint32_t errorSize) {
    PatinaPartDesc d{};
    d.name = name;
    d.mesh = {positions, normals, uvs, vertexCount, indices, indexCount, faces, faceCount};
    std::memcpy(d.pose.rotation, place, sizeof d.pose.rotation);
    d.pose.scale = place[9];
    std::memcpy(d.pose.translation, place + 10, sizeof d.pose.translation);
    d.weathering = place + 13;
    static_assert(sizeof(PatinaContact) == 5 * sizeof(double));
    d.contacts = reinterpret_cast<const PatinaContact*>(contacts);
    d.contactCount = contactCount;
    d.smart = smart;
    d.materialDir = "";
    d.mode = mode;
    d.images = images, d.imageCount = imageCount;
    return patina_bake_part(&d, error, errorSize);
}
// `up`: 3 numbers, or null.
EXPORT(bake_repeating) PatinaBaked* BakeRepeating(const char* smart, double metres, uint32_t pixels, int facing, const double* up, const PatinaInputImage* images, uint32_t imageCount,
                                                       char* error, uint32_t errorSize) {
    const PatinaTileDesc tile{smart, "", metres, pixels, facing, up, images, imageCount};
    return patina_bake_repeating(&tile, error, errorSize);
}
// Its width, its height and where its texels are.
EXPORT(baked_image) void BakedImage(const PatinaBaked* baked, int kind, uint32_t out[3]) {
    const PatinaImage i = patina_baked_image(baked, kind);
    out[0] = i.width, out[1] = i.height, out[2] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(i.rgba));
}

// Likewise its heights: and the least and the most of them.
EXPORT(baked_height) void BakedHeight(const PatinaBaked* baked, int variant, uint32_t out[3], double range[2]) {
    const uint16_t* at = patina_baked_height(baked, variant, &out[0], &out[1], &range[0], &range[1]);
    out[2] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(at));
}

} // extern "C"
