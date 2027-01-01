#pragma once

// An OpenGL ES 3 context without a window, for the test of the WebGL2 bakes and the benchmark.

#include <dlfcn.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

inline void* s_egl = nullptr;
inline void* (*s_getProc)(const char*) = nullptr;
inline void* Proc(const char* name) { return s_getProc(name); }

template <class F>
F Egl(const char* name) {
    void* p = dlsym(s_egl, name);
    return reinterpret_cast<F>(p ? p : s_getProc(name));
}

// Its library; `card`: on the nth card EGL knows (EGL_EXT_platform_device), else on whichever the library takes.
inline bool OpenContext(const char* library, int card = -1) {
    s_egl = dlopen(library, RTLD_NOW);
    if (!s_egl)
        return false;
    s_getProc = reinterpret_cast<void* (*)(const char*)>(dlsym(s_egl, "eglGetProcAddress"));
    if (!s_getProc)
        return false;
    const auto platform = Egl<void* (*)(unsigned, void*, const intptr_t*)>("eglGetPlatformDisplay");
    const auto initialize = Egl<unsigned (*)(void*, int*, int*)>("eglInitialize");
    int major = 0, minor = 0;
    void* display = nullptr;
    if (card >= 0) {
        const auto devices = Egl<unsigned (*)(int, void**, int*)>("eglQueryDevicesEXT");
        void* found[16] = {};
        int n = 0;
        if (!platform || !devices || !devices(16, found, &n) || card >= n)
            return false;
        display = platform(0x313F, found[card], nullptr);
        if (!display || !initialize(display, &major, &minor))
            return false;
    } else if (display = platform ? platform(0x31DD, nullptr, nullptr) : nullptr; !display || !initialize(display, &major, &minor)) {   // (surfaceless, else the default display)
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
