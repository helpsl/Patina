// Where a bake's time goes on this machine: the same parts on the CPU, in WebGL2 (Linux) and on Vulkan, and what each
// stage of them takes.
//   patina_bench [-texel METRES] [-rounds N] [-pace MS IDLE_MS] [-egl LIBRARY] [material ...]
// A part's time is all of patina_bake_part, its layout with it. The backends take turns, so that what else the machine does
// falls on each alike. The stages are of a bake of their own after that, as WebGL2's are waited for one by one there.
// -pace: patina_set_gpu_pace's, and then how long Vulkan's longest submission was.

#include "baked_part.hpp"
#include "gpu/gpu.hpp"

#ifdef PATINA_BENCH_WEBGL2
#include "gl_context.hpp"
#endif

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <thread>

namespace {

struct Options {
    double texel = 0.0005;
    int rounds = 7;
    double pace = 0, idle = 0;
    [[maybe_unused]] const char* egl = "libEGL.so.1";
    std::vector<std::string> materials;
};

bool IsSoftware(const std::string& renderer) {
    for (const char* name : {"llvmpipe", "softpipe", "swrast", "SwiftShader"})
        if (renderer.find(name) != std::string::npos)
            return true;
    return false;
}

#ifdef PATINA_BENCH_WEBGL2
// The first context on a real card, else any; what draws in it (nothing: there is none).
std::string OpenBestContext(const char* library) {
    const auto renderer = [] { return std::string(reinterpret_cast<const char* (*)(unsigned)>(Proc("glGetString"))(0x1F01)); };
    for (int card = 0; card < 16; ++card)
        if (OpenContext(library, card) && !IsSoftware(renderer()))
            return renderer();
    return OpenContext(library) ? renderer() : "";
}
#endif

#ifdef _WIN32
int Copy(int file) { return _dup(file); }
void PutIn(int file, int place) { _dup2(file, place), _close(file); }
int NumberOf(std::FILE* file) { return _fileno(file); }
void TimeStages(bool on) { _putenv_s("PATINA_STAGE_TIMES", on ? "1" : ""); }
#else
int Copy(int file) { return dup(file); }
void PutIn(int file, int place) { dup2(file, place), close(file); }
int NumberOf(std::FILE* file) { return fileno(file); }
void TimeStages(bool on) { setenv("PATINA_STAGE_TIMES", on ? "1" : "", 1); }
#endif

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

// What a bake says of its stages (PATINA_STAGE_TIMES).
std::vector<std::pair<double, std::string>> StagesOnce(Backend& backend, const std::string& smart) {
    const auto path = std::filesystem::temp_directory_path() / ("patina_bench_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::FILE* const to = std::fopen(path.string().c_str(), "w");
    if (!to)
        return {};
    std::fflush(stderr);
    const int own = Copy(NumberOf(stderr));
    PutIn(Copy(NumberOf(to)), NumberOf(stderr));
    TimeStages(true);
    TimeOf(backend, smart);
    TimeStages(false);
    std::fflush(stderr);
    PutIn(own, NumberOf(stderr));
    std::fclose(to);
    std::ifstream in(path);
    std::vector<std::pair<double, std::string>> out;
    const std::string start = "patina stage bench ";
    for (std::string line; std::getline(in, line);) {
        const size_t last = line.rfind(' ');
        if (!line.starts_with(start) || last < start.size())
            continue;
        const std::string stage = line.substr(start.size(), last - start.size());
        if (stage != "webgl2" && stage != "gpu:run")   // (all of the card's stages together)
            if (const auto same = std::find_if(out.begin(), out.end(), [&](const auto& o) { return o.second == stage; }); same != out.end())
                same->first += std::atof(line.c_str() + last);
            else
                out.push_back({std::atof(line.c_str() + last), stage});
    }
    in.close();
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return out;
}

// The middle of each stage's times over some bakes, the longest first: one bake's are any the machine was at just then.
std::vector<std::pair<double, std::string>> StagesOf(Backend& backend, const std::string& smart, int bakes) {
    std::map<std::string, std::vector<double>> times;
    for (int k = 0; k < bakes; ++k)
        for (const auto& [ms, stage] : StagesOnce(backend, smart))
            times[stage].push_back(ms);
    std::vector<std::pair<double, std::string>> out;
    for (auto& [stage, ms] : times) {
        ms.resize(static_cast<size_t>(bakes));   // (not in a bake: no time)
        std::sort(ms.begin(), ms.end());
        out.push_back({ms[ms.size() / 2], stage});
    }
    std::sort(out.rbegin(), out.rend());
    return out;
}

void PrintStages(Backend& backend, const std::string& smart, int bakes) {
    const auto stages = StagesOf(backend, smart, bakes);
    double all = 0, rest = 0;
    for (const auto& [ms, stage] : stages)
        all += ms;
    std::printf("  %s, by stage:", backend.name.c_str());
    for (size_t i = 0; i < stages.size(); ++i)
        if (i < 14 && stages[i].first > 0.01 * all)
            std::printf("%s %s %.1f", i ? "," : "", stages[i].second.c_str(), stages[i].first);
        else
            rest += stages[i].first;
    std::printf("; the rest %.1f\n", rest);
}

// Whether there is such a material.
bool Compare(const std::string& material, const Options& options, std::vector<Backend> backends) {
    char more[64];
    std::snprintf(more, sizeof more, ", \"texel\": %g", options.texel);
    const std::string smart = Case{material, "", more}.smart();
    const Baked sized = BakeBy({"cpu", ""}, smart);
    if (!sized.baked) {
        std::printf("\n%s: %s\n", material.c_str(), sized.error.c_str());
        return false;
    }
    const PatinaImage image = sized.image(PATINA_ALBEDO);
    std::printf("\n%s, %u x %u\n", material.c_str(), image.width, image.height);
    for (Backend& b : backends) {
        b.first = TimeOf(b, smart);
        for (int k = 0; k < 2 && b.failed.empty(); ++k)   // (Vulkan's dispatches are cut by what the last bakes took)
            TimeOf(b, smart);
    }
    patina_longest_gpu_submission(1);
    for (int round = 0; round < options.rounds; ++round)
        for (Backend& b : backends)
            if (b.failed.empty())
                b.ms.push_back(TimeOf(b, smart));
    const double longest = patina_longest_gpu_submission(1);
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
            PrintStages(b, smart, options.rounds);
    if (longest > 0)
        std::printf("  vulkan's longest submission: %.1f ms\n", longest);
    std::fflush(stdout);
    return true;
}

int Usage() {
    std::fprintf(stderr, "patina_bench [-texel METRES] [-rounds N] [-pace MS IDLE_MS] [-egl LIBRARY] [material ...]\n");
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
        else if (a == "-pace" && i + 1 < argc)
            options.pace = std::atof(value), options.idle = std::atof(argv[++i]);
        else if (a == "-egl")
            options.egl = value;
        else
            return Usage();
    }
    if (options.materials.empty())
        options.materials = {"worn_paint", "anodised", "plastic", "scorched_tps", "old_bare"};

    std::printf("Patina %s\n", PATINA_BENCH_VERSION);
    std::vector<Backend> backends = {{"cpu", std::to_string(std::thread::hardware_concurrency()) + " threads"}};
    std::string why;
#ifdef PATINA_BENCH_WEBGL2
    char error[300] = "";
    if (const std::string renderer = OpenBestContext(options.egl); renderer.empty())
        std::printf("webgl2: no OpenGL ES 3 context from %s\n", options.egl);
    else if (!patina_use_webgl2(Proc, error, sizeof error))
        std::printf("webgl2: %s\n", error);
    else
        backends.push_back({"webgl2", renderer + (IsSoftware(renderer) ? " (NOT A CARD: its times say nothing of one)" : "")});
#else
    std::printf("webgl2: not in this tool on this system\n");
#endif
    if (const std::string card = patina::gpu::DeviceName(why); card.empty())
        std::printf("vulkan: %s\n", why.c_str());
    else
        backends.push_back({"vulkan", card + (IsSoftware(card) ? " (NOT A CARD: its times say nothing of one)" : "")});
    for (const Backend& b : backends)
        std::printf("%s: %s\n", b.name.c_str(), b.on.c_str());
    if (options.pace > 0) {
        patina_set_gpu_pace(options.pace, options.idle);
        std::printf("Vulkan at a pace of %g ms, %g ms idle\n", options.pace, options.idle);
    }
    bool all = true;
    for (const std::string& material : options.materials)
        all = Compare(material, options, backends) && all;
    patina_use_webgl2(nullptr, nullptr, 0);
    patina_shutdown();
    return all ? 0 : 1;
}
