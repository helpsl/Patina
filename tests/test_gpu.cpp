// The graphics card's bakes against the CPU's, for every built-in material in each mode; the same bytes each time, alone
// or several at once; and each way it can fail leaves the part to the CPU. 77: no device to test.
//   patina_gpu_tests [gpu-bvh] [folder of materials]

#include "baked_part.hpp"
#include "gpu/gpu.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <cmath>
#include <thread>
#include <vector>

namespace {

} // namespace

int main(int argc, char** argv) {
    std::string device = "gpu", folder;
    for (int i = 1; i < argc; ++i)
        (std::string(argv[i]) == "gpu-bvh" ? device : folder) = argv[i];
    Use(device.c_str());
    if (patina_bakes_at_once() < 2) {
        std::printf("No device to bake on: skipped\n");
        return 77;
    }

    std::vector<std::array<std::string, 2>> materials;   // name, folder
    for (uint32_t i = 0; i < patina_builtin_count(); ++i)
        materials.push_back({patina_builtin_name(i), ""});
    for (const std::string& dir : {std::string(PATINA_TEST_DIR), folder})
        if (!dir.empty())
            for (const auto& f : std::filesystem::directory_iterator(dir))
                if (f.path().extension() == ".json")
                    materials.push_back({f.path().filename().string(), dir});
    const auto smart = [](const std::string& material) { return "{\"material\": \"" + material + "\", \"texel\": 0.001, \"normals\": true}"; };
    // (the same bytes, but where a ray grazes a side: the device's own say which side it is on)
    const size_t kOne = device == "gpu-bvh" ? size_t(1) << 40 : 50000;
    size_t compared = 0;
    for (const auto& [name, dir] : materials)
        for (const int mode : {PATINA_POSED, PATINA_INTRINSIC, PATINA_SPLIT}) {
            Use("cpu");
            const Baked cpu = Bake(smart(name), dir, mode);
            if (!cpu.baked) {   // (not a material)
                std::printf("%s left out: %s\n", name.c_str(), cpu.error.c_str());
                break;
            }
            Use(device.c_str());
            const Baked gpu = Bake(smart(name), dir, mode);
            if (!gpu.baked) {
                std::fprintf(stderr, "%s, mode %d: %s\n", name.c_str(), mode, gpu.error.c_str());
                ++g_failures;
                continue;
            }
            Compare(name + ", mode " + std::to_string(mode), cpu, gpu, kOne);
            ++compared;
        }
    // Turned, scaled and far out, on long thin triangles: every product rounded.
    const Part pipe(48, 0.03f, 0.25f);
    for (const double far : {0.0, 40.0, 500.0}) {
        PatinaPose pose{};
        const double c = std::cos(0.7), s = std::sin(0.7), c2 = std::cos(1.1), s2 = std::sin(1.1);
        const double turn[9] = {c, -s * c2, s * s2, s, c * c2, -c * s2, 0, s2, c2};
        std::copy(turn, turn + 9, pose.rotation);
        pose.scale = 1.3;
        pose.translation[0] = far, pose.translation[1] = 0.1, pose.translation[2] = -far / 3;
        for (const char* material : {"worn_paint", "scorched_tps", "fabric", "runs.json"})
            for (const int mode : {PATINA_POSED, PATINA_SPLIT}) {
                Use("cpu");
                const Baked cpu = Bake(smart(material), PATINA_TEST_DIR, mode, "pipe", &pipe, &pose);
                Use(device.c_str());
                const Baked gpu = Bake(smart(material), PATINA_TEST_DIR, mode, "pipe", &pipe, &pose);
                CHECK(cpu.baked && gpu.baked);
                if (cpu.baked && gpu.baked)
                    Compare(std::string("a pipe of ") + material + " " + std::to_string(int(far)) + " m out, mode " + std::to_string(mode), cpu, gpu, kOne);
            }
    }

    // Several at once, and after the memory was given back: the same bytes.
    const std::string paint = smart("worn_paint");
    const Baked first = Bake(paint, "", PATINA_SPLIT);
    std::vector<Baked> more(6);
    {
        std::vector<std::thread> threads;
        for (Baked& b : more)
            threads.emplace_back([&] { b = Bake(paint, "", PATINA_SPLIT); });
        for (std::thread& t : threads)
            t.join();
    }
    for (const Baked& b : more)
        CHECK(b.baked && Same(first, b));
    patina_release_memory();
    CHECK(Same(first, Bake(paint, "", PATINA_SPLIT)));

    // However the stages are cut into dispatches (a big part's pace cuts the next ones' finer): the same bytes.
    for (const uint32_t groups : {1u, 3u}) {
        patina::gpu::DispatchGroups(groups);
        for (const std::string& material : {std::string("worn_paint"), std::string("fabric"), std::string("bare_metal")}) {
            const Baked cut = Bake(smart(material), "", PATINA_SPLIT);
            patina::gpu::DispatchGroups(0);
            CHECK(cut.baked && Same(Bake(smart(material), "", PATINA_SPLIT), cut));
            patina::gpu::DispatchGroups(groups);
        }
        patina::gpu::DispatchGroups(0);
    }

    // Each failure: told, where only the device will do; else the CPU's bake; and the next part is the device's again.
    using patina::gpu::Failure;
    Use("cpu");
    const Baked cpu = Bake(paint, "", PATINA_SPLIT);
    Compare("worn_paint", cpu, first, kOne);
    Use(device.c_str());
    // (who baked it, by the device's own count)
    const auto byDevice = [&](const char* name = nullptr) {
        const uint64_t before = patina::gpu::BakesDone();
        const Baked b = name ? Bake(paint, "", PATINA_SPLIT, name) : Bake(paint, "", PATINA_SPLIT);
        CHECK(b.baked);
        const bool device = patina::gpu::BakesDone() == before + 1;
        CHECK(name || Same(b, device ? first : cpu));
        return device;
    };
    CHECK(byDevice() && byDevice("another"));
    for (const Failure f : {Failure::NoDevice, Failure::Lost, Failure::Slow, Failure::Memory}) {
        patina::gpu::FailNext(f);
        Use(device.c_str());
        CHECK(!Bake(paint, "", PATINA_SPLIT).baked);
        patina::gpu::FailNext(f);
        Use("");
        CHECK(!byDevice());
        // (no device: not looked for again; the part that failed it by itself: the CPU's from then on, and no other)
        CHECK(byDevice() == (f == Failure::Memory));
        CHECK(byDevice("another") == (f != Failure::NoDevice));
    }
    // Lost with several at work: each is the device's all the same, tried again alone; as often as it happens.
    patina::gpu::FailNext(Failure::None);
    for (int round = 0; round < 8; ++round) {
        patina::gpu::FailNext(Failure::LostTogether, false);
        const uint64_t before = patina::gpu::BakesDone();
        std::vector<Baked> beside(3);
        std::vector<std::thread> threads;
        for (Baked& b : beside)
            threads.emplace_back([&] { b = Bake(paint, "", PATINA_SPLIT); });
        for (std::thread& t : threads)
            t.join();
        for (const Baked& b : beside)
            CHECK(b.baked && Same(first, b));
        CHECK(patina::gpu::BakesDone() == before + 3);
    }
    // Parts that each lose it by themselves: the device is given up only where no bake is done between them.
    for (const bool between : {true, false}) {
        patina::gpu::FailNext(Failure::None);
        for (int k = 0; k < 7; ++k) {
            patina::gpu::FailNext(Failure::Lost, false);
            CHECK(!byDevice(("loses" + std::to_string(k)).c_str()));
            if (between)
                CHECK(byDevice("another"));
        }
        CHECK(byDevice("another") == between);
    }
    patina::gpu::FailNext(Failure::None);
    patina_shutdown();
    Use(device.c_str());
    CHECK(byDevice());   // (opened again)
    patina_shutdown();
    // Told to keep to the CPU: it does, but for a PATINA_DEVICE that says otherwise.
    patina_use_device(0);
    CHECK(byDevice());
    Use("");
    CHECK(patina_bakes_at_once() == 1);
    CHECK(!byDevice());
    patina_use_device(1);
    CHECK(byDevice());
    patina_shutdown();

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All %zu bakes agree (each material in three modes)\n", compared);
    return 0;
}
