// A plugin with Patina in it (CMakeLists.txt).

#include "baked_part.hpp"

#ifdef _WIN32
#define EXPORTED __declspec(dllexport)
#else
#define EXPORTED __attribute__((visibility("default")))
#endif

// How many things are wrong.
extern "C" EXPORTED int plugin_check() {
    char error[512] = "";
    char* const text = patina_subflows("", error, sizeof error);
    CHECK(text && std::string(text).find("\"frost\"") != std::string::npos);
    patina_free(text);

    // (granite's grains are kept thread by thread, which code not made for a shared library gets wrong)
    Use("cpu");
    for (const char* material : {"worn_paint", "granite"}) {
        const Baked baked = Bake(Case{material, "", ", \"texel\": 0.004"}.smart(), "", PATINA_POSED);
        if (!baked.baked)
            std::fprintf(stderr, "%s: %s\n", material, baked.error.c_str());
        CHECK(baked.baked && baked.image(PATINA_ALBEDO).rgba);
    }
    return g_failures;
}
