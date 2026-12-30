// The bake in WebGL2 against the CPU's, for every built-in material in each mode, on an OpenGL ES 3
// context without a window. 77: no such context.
//   patina_webgl2_tests [libEGL to open [k n]]     (ANGLE's is what browsers use; k n: every nth material from the kth)

#include "baked_part.hpp"
#include "gl/gl_bake.hpp"

#include <dlfcn.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <thread>

namespace {

void* s_egl = nullptr;
void* (*s_getProc)(const char*) = nullptr;
void* Proc(const char* name) { return s_getProc(name); }

template <class F>
F Egl(const char* name) {
    void* p = dlsym(s_egl, name);
    return reinterpret_cast<F>(p ? p : s_getProc(name));
}

bool OpenContext(const char* library) {
    s_egl = dlopen(library, RTLD_NOW);
    if (!s_egl)
        return false;
    s_getProc = reinterpret_cast<void* (*)(const char*)>(dlsym(s_egl, "eglGetProcAddress"));
    if (!s_getProc)
        return false;
    // (surfaceless, else the default display)
    const auto platform = Egl<void* (*)(unsigned, void*, const intptr_t*)>("eglGetPlatformDisplay");
    const auto initialize = Egl<unsigned (*)(void*, int*, int*)>("eglInitialize");
    int major = 0, minor = 0;
    void* display = platform ? platform(0x31DD, nullptr, nullptr) : nullptr;
    if (!display || !initialize(display, &major, &minor)) {
        display = Egl<void* (*)(void*)>("eglGetDisplay")(nullptr);
        if (!display || !initialize(display, &major, &minor))
            return false;
    }
    Egl<unsigned (*)(unsigned)>("eglBindAPI")(0x30A0);
    const int configWanted[] = {0x3040, 0x40, 0x3033, 0, 0x3038}, contextWanted[] = {0x3098, 3, 0x30FB, 0, 0x3038};
    // ANGLE: with a browser's rules (EGL_CONTEXT_WEBGL_COMPATIBILITY_ANGLE), where an extension is asked for first
    const int browserWanted[] = {0x3098, 3, 0x30FB, 0, 0x33AC, 1, 0x3038};
    void* config = nullptr;
    int count = 0;
    Egl<unsigned (*)(void*, const int*, void**, int, int*)>("eglChooseConfig")(display, configWanted, &config, 1, &count);
    const auto create = Egl<void* (*)(void*, void*, void*, const int*)>("eglCreateContext");
    const char* extensions = Egl<const char* (*)(void*, int)>("eglQueryString")(display, 0x3055);
    const bool browser = extensions && std::strstr(extensions, "EGL_ANGLE_create_context_webgl_compatibility");
    void* context = create(display, config, nullptr, browser ? browserWanted : contextWanted);
    if (!context || !Egl<unsigned (*)(void*, void*, void*, void*)>("eglMakeCurrent")(display, nullptr, nullptr, context))
        return false;
    if (browser)
        reinterpret_cast<void (*)(const char*)>(Proc("glRequestExtensionANGLE"))("GL_EXT_color_buffer_float");
    std::printf("%s", browser ? "With WebGL's rules: " : "");
    return true;
}

} // namespace

int main(int argc, char** argv) {
    const char* library = "libEGL.so.1";
    if (argc > 1)
        library = argv[1];
    Use("cpu");
    if (!OpenContext(library)) {
        std::printf("No OpenGL ES 3 context from %s: skipped\n", library);
        return 77;
    }
    std::printf("%s\n", reinterpret_cast<const char* (*)(unsigned)>(Proc("glGetString"))(0x1F02));

    std::vector<Case> cases = BuiltinCases();
    for (const auto& f : std::filesystem::directory_iterator(PATINA_TEST_DIR))
        if (f.path().extension() == ".json")
            cases.push_back({f.path().filename().string(), PATINA_TEST_DIR, ""});
    std::sort(cases.begin(), cases.end(), [](const Case& a, const Case& b) { return a.what() < b.what(); });
    if (argc > 3) {
        std::vector<Case> own;
        for (size_t i = std::strtoul(argv[2], nullptr, 10); i < cases.size(); i += std::max(1ul, std::strtoul(argv[3], nullptr, 10)))
            own.push_back(cases[i]);
        cases = own;
    }
    char error[300] = "";
    uint64_t baked_ = 0;
    size_t turn = argc > 3 ? std::strtoul(argv[2], nullptr, 10) : 0;
    for (const Case& c : cases) {
        const int tile = TileInTurn(turn++);
        for (const int mode : {int(PATINA_POSED), int(PATINA_INTRINSIC), int(PATINA_SPLIT), tile})
            for (const char* detail : {"false", "true"}) {
                const std::string smart = Case{c.name, "", c.more + ", \"detail\": " + detail, c.normals}.smart(), &dir = c.dir;
                patina_use_webgl2(nullptr, nullptr, 0);
                const Baked cpu = Bake(smart, dir, mode);
                if (mode == tile && CantRepeat(cpu))
                    continue;
                if (!patina_use_webgl2(Proc, error, sizeof error)) {
                    std::printf("%s: skipped\n", error);
                    return 77;
                }
                const Baked gl = Bake(smart, dir, mode), again = Bake(smart, dir, mode);
                baked_ += 2;
                CHECK(cpu.baked && gl.baked && patina::gl::Bakes() == baked_);   // (not left to the CPU)
                CHECK(patina::gl::Reads() == baked_);   // (read back once each, at the end)
                CHECK(Same(gl, again));
                Compare(c.what() + ", mode " + std::to_string(mode) + ", detail " + detail, cpu, gl, mode == tile ? 300 : 400, mode == tile ? 20 : 40, mode == tile ? 100 : 400);   // (all of a tile can cross fine layers, a few faces of a part do)
            }
    }

    // One that fails part of the way: all of it is the CPU's.
    {
        const std::string smart = "{\"material\": \"worn_paint\", \"texel\": 0.002, \"normals\": true}";
        patina_use_webgl2(nullptr, nullptr, 0);
        const Baked cpu = Bake(smart, "", PATINA_SPLIT);
        static unsigned (*status)(unsigned) = nullptr;
        static int left = 0;
        status = reinterpret_cast<unsigned (*)(unsigned)>(Proc("glCheckFramebufferStatus"));
        const PatinaGlProc failing = [](const char* n) -> void* {
            if (std::strcmp(n, "glCheckFramebufferStatus"))
                return Proc(n);
            return reinterpret_cast<void*>(+[](unsigned target) { return left-- > 0 ? status(target) : 0u; });
        };
        CHECK(patina_use_webgl2(failing, error, sizeof error));
        for (const int at : {0, 3, 9}) {
            left = at;
            const uint64_t before = patina::gl::Bakes();
            CHECK(Same(cpu, Bake(smart, "", PATINA_SPLIT)));
            CHECK(patina::gl::Bakes() == before);
        }
    }

    // Another thread's bakes are the CPU's: the context is this one's.
    const uint64_t before = patina::gl::Bakes();
    std::thread([] { CHECK(Bake("{\"material\": \"worn_paint\"}", "", PATINA_SPLIT).baked); }).join();
    CHECK(patina::gl::Bakes() == before);
    patina_use_webgl2(nullptr, nullptr, 0);

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All %llu bakes in WebGL2 agree\n", static_cast<unsigned long long>(baked_ / 2));
    return 0;
}
