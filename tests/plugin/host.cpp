// A program that loads a plugin and calls it, on its own thread and on another.

#include <cstdio>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

int main(int argc, char** argv) {
    if (argc < 2)
        return 2;
#ifdef _WIN32
    const HMODULE plugin = LoadLibraryA(argv[1]);
    if (!plugin) {
        std::fprintf(stderr, "%s: error %lu\n", argv[1], GetLastError());
        return 1;
    }
    const auto check = reinterpret_cast<int (*)()>(GetProcAddress(plugin, "plugin_check"));
#else
    void* const plugin = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!plugin) {
        std::fprintf(stderr, "%s\n", dlerror());
        return 1;
    }
    const auto check = reinterpret_cast<int (*)()>(dlsym(plugin, "plugin_check"));
#endif
    if (!check)
        return 1;
    int failures = check();
    std::thread([&] { failures += check(); }).join();
    std::printf("%s\n", failures ? "failed" : "the plugin loads, lists the sub-flows and bakes");
    return failures != 0;
}
