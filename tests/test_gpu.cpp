// The graphics card's bakes against the CPU's, for every built-in material in each mode; the same bytes each time, alone
// or several at once; and each way it can fail leaves the part to the CPU. 77: no device to test.
//   patina_gpu_tests [gpu-bvh] [folder of materials] [share shares]   (a share: some of the materials; the first has the rest)

#include "baked_part.hpp"
#include "gpu/gpu.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <chrono>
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
    size_t share = 0, shares = 1;
    for (int i = 1; i < argc; ++i) {
        if (i + 1 < argc && std::isdigit(static_cast<unsigned char>(argv[i][0]))) {
            share = std::strtoul(argv[i], nullptr, 10), shares = std::max(1ul, std::strtoul(argv[i + 1], nullptr, 10));
            break;
        }
        (std::string(argv[i]) == "gpu-bvh" ? device : folder) = argv[i];
    }
    Use(device.c_str());
    if (patina_bakes_at_once() < 2) {
        std::printf("No device to bake on: skipped\n");
        return 77;
    }

    std::vector<Case> cases = BuiltinCases();
    for (const std::string& dir : {std::string(PATINA_TEST_DIR), folder})
        if (!dir.empty())
            for (const auto& f : std::filesystem::directory_iterator(dir))
                if (f.path().extension() == ".json")
                    cases.push_back({f.path().filename().string(), dir, ""});
    std::sort(cases.begin(), cases.end(), [](const Case& a, const Case& b) { return a.what() < b.what(); });
    std::vector<Case> own;
    for (size_t i = share; i < cases.size(); i += shares)
        own.push_back(cases[i]);
    const auto smart = [](const std::string& material) { return Case{material, "", ""}.smart(); };
    // (the same bytes, but where a ray grazes a side: the device's own say which side it is on)
    const size_t kOne = device == "gpu-bvh" ? size_t(1) << 40 : 50000;
    size_t compared = 0;
    size_t turn = share;
    for (const Case& c : own) {
        const int tile = TileInTurn(turn++);
        for (const int mode : {int(PATINA_POSED), int(PATINA_INTRINSIC), int(PATINA_SPLIT), tile}) {
            Use("cpu");
            const Baked cpu = Bake(c.smart(), c.dir, mode);
            if (mode == tile && CantRepeat(cpu))
                continue;
            if (!cpu.baked) {   // (not a material)
                std::printf("%s left out: %s\n", c.what().c_str(), cpu.error.c_str());
                break;
            }
            Use(device.c_str());
            const Baked gpu = Bake(c.smart(), c.dir, mode);
            if (!gpu.baked) {
                std::fprintf(stderr, "%s, mode %d: %s\n", c.what().c_str(), mode, gpu.error.c_str());
                ++g_failures;
                continue;
            }
            Compare(c.what() + ", mode " + std::to_string(mode), cpu, gpu, kOne);
            ++compared;
        }
    }
    if (share) {
        patina_shutdown();   // (or the driver's own threads can still be at work when the process ends)
        std::printf(g_failures ? "" : "All %zu bakes agree (share %zu of %zu)\n", compared, share, shares);
        return g_failures ? 1 : 0;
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
    // Nor what the host's pace cuts it into, in however many submissions, with others beside it and the pace changed meanwhile.
    for (const double submission : {0.05, 1.0}) {
        for (const std::string& material : {std::string("worn_paint"), std::string("fabric"), std::string("bare_metal")}) {
            const Baked whole = Bake(smart(material), "", PATINA_SPLIT);
            patina_set_gpu_pace(submission, 0.1);
            Baked cut[3];
            {
                std::vector<std::thread> threads;
                for (Baked& b : cut)
                    threads.emplace_back([&] { b = Bake(smart(material), "", PATINA_SPLIT); });
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                patina_set_gpu_pace(0, 0);
                patina_set_gpu_pace(submission, 0);
                for (std::thread& t : threads)
                    t.join();
            }
            patina_set_gpu_pace(0, 0);
            for (const Baked& b : cut)
                CHECK(b.baked && b.by() == "vulkan" && Same(whole, b));
        }
    }

    // A stage whose dispatches take long to start, as coarse texels near an edge make the material's: no bake much slower than the
    // first for what was learned of them. (The card told of as if it had such starts.)
    const std::string coarse = Case{"old_paint", "", ", \"texel\": 0.004"}.smart();
    {
        patina::gpu::WaveStarts(10e6);
        double firstNs = 0;
        for (int k = 0; k < 5; ++k) {
            CHECK(Bake(coarse, "", 0).baked);
            if (!k)
                firstNs = patina::gpu::LastBake();
            if (!(patina::gpu::LastBake() < 1.5 * firstNs))
                std::fprintf(stderr, "bake %d: %.0f ms, the first %.0f\n", k + 1, patina::gpu::LastBake() * 1e-6, firstNs * 1e-6), ++g_failures;
        }
        patina::gpu::WaveStarts(0);
    }
    // The longest submission is told, and forgotten when asked to.
    CHECK(patina_longest_gpu_submission(1) > 0 && patina_longest_gpu_submission(0) == 0);
    // At a pace, a part over the host's memory is the CPU's; at full speed, and with no limit, the device's.
    Use("");
    patina_set_gpu_memory(1);
    CHECK(Bake(paint, "", PATINA_SPLIT).by() == "vulkan");
    patina_set_gpu_pace(4, 0.1);
    const Baked over = Bake(paint, "", PATINA_SPLIT);
    CHECK(over.by() == "cpu" && over.why().find("the host allows") != std::string::npos);
    patina_set_gpu_memory(0);
    CHECK(Same(first, Bake(paint, "", PATINA_SPLIT)));
    patina_set_gpu_pace(0, 0);
    // Larger and smaller parts by turns, in the blocks there are: the same bytes.
    for (const char* texel : {"0.004", "0.001", "0.002", "0.001", "0.004"}) {
        const std::string one = Case{"worn_paint", "", std::string(", \"texel\": ") + texel}.smart();
        const Baked kept = Bake(one, "", PATINA_SPLIT);
        patina_release_memory();
        CHECK(kept.by() == "vulkan" && Same(kept, Bake(one, "", PATINA_SPLIT)));
    }
    Use(device.c_str());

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
    // One given up while others are at work: only that one is the CPU's. The device goes on with them, and with the next.
    for (int round = 0; round < 4; ++round) {
        patina::gpu::FailNext(Failure::None);
        CHECK(byDevice("another"));
        patina::gpu::FailNext(Failure::Slow, false);
        const uint64_t before = patina::gpu::BakesDone();
        std::vector<Baked> beside(3);
        std::vector<std::thread> threads;
        for (size_t i = 0; i < beside.size(); ++i)
            threads.emplace_back([&, i] { beside[i] = Bake(paint, "", PATINA_SPLIT, ("beside" + std::to_string(i)).c_str()); });
        for (std::thread& t : threads)
            t.join();
        int given = 0;
        for (const Baked& b : beside) {
            CHECK(b.baked);
            if (b.by() == "vulkan")
                continue;
            ++given;
            CHECK(b.why().find("a bake not done in") != std::string::npos);
        }
        CHECK(given == 1 && patina::gpu::BakesDone() == before + 2);
        CHECK(byDevice("another"));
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
    // One that failed by itself has another try some bakes later, each time more, and after the third is the CPU's for good.
    patina::gpu::FailNext(Failure::None);
    for (const int rest : {16, 32, 70}) {
        patina::gpu::FailNext(Failure::Slow, false);
        CHECK(!byDevice());
        for (int k = 0; k < rest; ++k)
            CHECK((k + 1 < rest || !byDevice()) && byDevice("another"));
    }
    const Baked barred = Bake(paint, "", PATINA_SPLIT);
    CHECK(barred.by() == "cpu" && barred.why().find("a bake not done in") != std::string::npos);
    patina::gpu::FailNext(Failure::None);
    const Baked again = Bake(paint, "", PATINA_SPLIT);
    CHECK(again.by() == "vulkan" && again.why().empty());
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
