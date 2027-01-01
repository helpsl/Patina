// How long the same parts take on the CPU, in WebGL2 and on Vulkan, on this machine, and which stages take it.
//   patina_bench [-texel METRES] [-rounds N] [-egl LIBRARY] [material ...]
// A part's time is all of patina_bake_part, its layout with it. The backends take turns, so that what else the machine does
// falls on each alike. The stages are of a bake of their own after that, as WebGL2's are waited for one by one there.

#include "baked_part.hpp"
#include "gl/gl_bake.hpp"
#include "gl_context.hpp"
#include "gpu/gpu.hpp"

#include <unistd.h>

#include <chrono>
#include <fstream>
#include <map>
#include <sstream>
#include <thread>

namespace {

struct Options {
    double texel = 0.0005;
    int rounds = 7;
    const char* egl = "libEGL.so.1";
    std::vector<std::string> materials;
};

bool IsSoftware(const std::string& renderer) {
    for (const char* name : {"llvmpipe", "softpipe", "swrast", "SwiftShader"})
        if (renderer.find(name) != std::string::npos)
            return true;
    return false;
}

// The first context on a real card, else any; what draws in it (nothing: there is none).
std::string OpenBestContext(const char* library) {
    const auto renderer = [] { return std::string(reinterpret_cast<const char* (*)(unsigned)>(Proc("glGetString"))(0x1F01)); };
    for (int card = 0; card < 16; ++card)
        if (OpenContext(library, card) && !IsSoftware(renderer()))
            return renderer();
    return OpenContext(library) ? renderer() : "";
}

struct Backend {
    std::string name, on;   // (what patina_baked_backend calls it, and the card)
    double first = 0;
    std::vector<double> ms = {};
    std::string failed = {};
};

// The WebGL2 context is this thread's: another thread's bakes are the CPU's.
Baked BakeBy(const Backend& backend, const std::string& smart) {
    Use(backend.name == "vulkan" ? "gpu" : "cpu");
    if (backend.name != "cpu")
        return Bake(smart, "", PATINA_SPLIT, "bench");
    Baked out;
    std::thread([&] { out = Bake(smart, "", PATINA_SPLIT, "bench"); }).join();
    return out;
}

// Milliseconds; none if something else baked it, or nothing did.
double TimeOf(Backend& backend, const std::string& smart) {
    const auto start = std::chrono::steady_clock::now();
    const Baked baked = BakeBy(backend, smart);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    if (!baked.baked)
        backend.failed = baked.error;
    else if (baked.by() != backend.name)
        backend.failed = "baked by " + baked.by() + " instead" + (baked.why().empty() ? "" : ": " + baked.why());
    return ms;
}

// What a bake says of its stages (PATINA_STAGE_TIMES), the longest first.
std::vector<std::pair<double, std::string>> StagesOf(Backend& backend, const std::string& smart) {
    char path[] = "/tmp/patina_bench_XXXXXX";
    const int to = mkstemp(path), own = dup(2);
    if (to < 0 || own < 0)
        return {};
    std::fflush(stderr);
    dup2(to, 2);
    setenv("PATINA_STAGE_TIMES", "1", 1);
    TimeOf(backend, smart);
    unsetenv("PATINA_STAGE_TIMES");
    std::fflush(stderr);
    dup2(own, 2), close(own), close(to);
    std::ifstream in(path);
    unlink(path);
    std::vector<std::pair<double, std::string>> out;
    const std::string start = "patina stage bench ";
    for (std::string line; std::getline(in, line);) {
        const size_t last = line.rfind(' ');
        if (!line.starts_with(start) || last < start.size())
            continue;
        const std::string stage = line.substr(start.size(), last - start.size());
        if (stage != "webgl2" && stage != "gpu:run")   // (all of the card's stages together)
            out.push_back({std::atof(line.c_str() + last), stage});
    }
    std::sort(out.rbegin(), out.rend());
    return out;
}

void PrintStages(Backend& backend, const std::string& smart) {
    const auto stages = StagesOf(backend, smart);
    double all = 0, rest = 0;
    for (const auto& [ms, stage] : stages)
        all += ms;
    std::printf("  %s, by stage:", backend.name.c_str());
    for (size_t i = 0; i < stages.size(); ++i)
        if (i < 10 && stages[i].first > 0.01 * all)
            std::printf("%s %s %.1f", i ? "," : "", stages[i].second.c_str(), stages[i].first);
        else
            rest += stages[i].first;
    std::printf("; the rest %.1f\n", rest);
}

void Compare(const std::string& material, const Options& options, std::vector<Backend> backends) {
    char more[64];
    std::snprintf(more, sizeof more, ", \"texel\": %g", options.texel);
    const std::string smart = Case{material, "", more}.smart();
    const Baked sized = BakeBy({"cpu", ""}, smart);
    if (!sized.baked) {
        std::printf("\n%s: %s\n", material.c_str(), sized.error.c_str());
        return;
    }
    const PatinaImage image = sized.image(PATINA_ALBEDO);
    std::printf("\n%s, %u x %u\n", material.c_str(), image.width, image.height);
    for (Backend& b : backends) {
        b.first = TimeOf(b, smart);
        for (int k = 0; k < 2 && b.failed.empty(); ++k)   // (Vulkan's dispatches are cut by what the last bakes took)
            TimeOf(b, smart);
    }
    for (int round = 0; round < options.rounds; ++round)
        for (Backend& b : backends)
            if (b.failed.empty())
                b.ms.push_back(TimeOf(b, smart));
    std::printf("  %-8s %10s %10s %10s %14s\n", "", "best, ms", "middle, ms", "first, ms", "times the CPU");
    double cpu = 0;
    for (Backend& b : backends) {
        if (!b.failed.empty()) {
            std::printf("  %-8s %s\n", b.name.c_str(), b.failed.c_str());
            continue;
        }
        std::sort(b.ms.begin(), b.ms.end());
        const double middle = b.ms[b.ms.size() / 2];
        if (b.name == "cpu")
            cpu = middle;
        std::printf("  %-8s %10.1f %10.1f %10.1f %14.2f\n", b.name.c_str(), b.ms[0], middle, b.first, cpu / middle);
    }
    for (Backend& b : backends)
        if (b.failed.empty())
            PrintStages(b, smart);
    std::fflush(stdout);
}

int Usage() {
    std::fprintf(stderr, "patina_bench [-texel METRES] [-rounds N] [-egl LIBRARY] [material ...]\n");
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a[0] != '-') {
            options.materials.push_back(a);
            continue;
        }
        if (i + 1 >= argc)
            return Usage();
        const char* value = argv[++i];
        if (a == "-texel" && std::atof(value) > 0)
            options.texel = std::atof(value);
        else if (a == "-rounds" && std::atoi(value) > 0)
            options.rounds = std::atoi(value);
        else if (a == "-egl")
            options.egl = value;
        else
            return Usage();
    }
    if (options.materials.empty())
        options.materials = {"worn_paint", "anodised", "plastic", "scorched_tps", "old_bare"};

    std::vector<Backend> backends = {{"cpu", std::to_string(std::thread::hardware_concurrency()) + " threads"}};
    char error[300] = "";
    std::string why;
    if (const std::string renderer = OpenBestContext(options.egl); renderer.empty())
        std::printf("webgl2: no OpenGL ES 3 context from %s\n", options.egl);
    else if (!patina_use_webgl2(Proc, error, sizeof error))
        std::printf("webgl2: %s\n", error);
    else
        backends.push_back({"webgl2", renderer + (IsSoftware(renderer) ? " (NOT A CARD: its times say nothing of one)" : "")});
    if (const std::string card = patina::gpu::DeviceName(why); card.empty())
        std::printf("vulkan: %s\n", why.c_str());
    else
        backends.push_back({"vulkan", card + (IsSoftware(card) ? " (NOT A CARD: its times say nothing of one)" : "")});
    for (const Backend& b : backends)
        std::printf("%s: %s\n", b.name.c_str(), b.on.c_str());
    for (const std::string& material : options.materials)
        Compare(material, options, backends);
    patina_use_webgl2(nullptr, nullptr, 0);
    patina_shutdown();
    return 0;
}
