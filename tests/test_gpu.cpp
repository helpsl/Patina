// The graphics card's bakes against the CPU's, for every built-in material in each mode; the same bytes each time, alone
// or several at once; and each way it can fail leaves the part to the CPU. 77: no device to test.
//   patina_gpu_tests [gpu-bvh] [folder of materials]

#include "gpu/gpu.hpp"

#include <patina/patina.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::fprintf(stderr, "CHECK FAILED: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            ++g_failures;                                                           \
        }                                                                           \
    } while (0)

void Use(const char* device) {
#ifdef _WIN32
    _putenv_s("PATINA_DEVICE", device);
#else
    setenv("PATINA_DEVICE", device, 1);
#endif
}

// A block with a smaller one standing on it (edges, a crease, one face near another), 0.2 m across.
struct Part {
    std::vector<float> positions, normals, uvs;
    std::vector<uint32_t> indices, faces;
    void box(std::array<float, 3> lo, std::array<float, 3> hi) {
        for (int axis = 0; axis < 3; ++axis)
            for (int sign = 0; sign < 2; ++sign) {
                const int u = (axis + 1) % 3, v = (axis + 2) % 3;
                const uint32_t base = uint32_t(positions.size() / 3);
                for (int k = 0; k < 4; ++k) {
                    float p[3], n[3] = {0, 0, 0};
                    p[axis] = sign ? hi[axis] : lo[axis];
                    p[u] = k == 1 || k == 2 ? hi[u] : lo[u];
                    p[v] = k >= 2 ? hi[v] : lo[v];
                    n[axis] = sign ? 1.f : -1.f;
                    positions.insert(positions.end(), p, p + 3);
                    normals.insert(normals.end(), n, n + 3);
                    uvs.insert(uvs.end(), {p[u] - lo[u], p[v] - lo[v]});
                }
                faces.insert(faces.end(), {uint32_t(indices.size()), 6});
                const uint32_t b = sign ? 1 : 2, c = sign ? 2 : 1;
                indices.insert(indices.end(), {base, base + b, base + c, base, base + (sign ? 2 : 3), base + (sign ? 3 : 2)});
            }
    }
    Part() {
        box({0, 0, 0}, {0.2f, 0.12f, 0.06f});
        box({0.05f, 0.03f, 0.06f}, {0.11f, 0.08f, 0.1f});
    }
};

struct Baked {
    std::unique_ptr<PatinaBaked, void (*)(PatinaBaked*)> baked{nullptr, patina_baked_free};
    std::string error;
    PatinaImage image(int kind) const { return patina_baked_image(baked.get(), kind); }
};
Baked Bake(const std::string& smart, const std::string& dir, int mode, const char* name = "gpu_test") {
    static const Part part;
    static const PatinaContact contact{{0.15, 0.1, 0.05}, 0.05, 0.9};
    PatinaPartDesc d{};
    d.name = name;
    d.mesh = {part.positions.data(), part.normals.data(), part.uvs.data(), uint32_t(part.positions.size() / 3),
              part.indices.data(), uint32_t(part.indices.size()), part.faces.data(), uint32_t(part.faces.size() / 2)};
    for (int i = 0; i < 9; i += 4)
        d.pose.rotation[i] = 1;
    d.pose.scale = 1;
    d.smart = smart.c_str();
    d.materialDir = dir.c_str();
    d.mode = mode;
    d.contacts = &contact, d.contactCount = 1;
    char error[512] = "";
    Baked out;
    out.baked.reset(patina_bake_part(&d, error, sizeof error));
    out.error = error;
    return out;
}

bool Same(const Baked& a, const Baked& b) {
    for (int kind = PATINA_ALBEDO; kind <= PATINA_PLACEMENT_MASK; ++kind) {
        const PatinaImage x = a.image(kind), y = b.image(kind);
        if (x.width != y.width || x.height != y.height || !x.rgba != !y.rgba ||
            (x.rgba && !std::equal(x.rgba, x.rgba + size_t(x.width) * x.height * 4, y.rgba)))
            return false;
    }
    return true;
}

// Nearly every texel within 1 of 255; a few hundredths of a thousandth may fall the other side of a border (a grain's, a layer's).
void Compare(const std::string& name, int mode, const Baked& cpu, const Baked& gpu) {
    for (int kind = PATINA_ALBEDO; kind <= PATINA_PLACEMENT_MASK; ++kind) {
        const PatinaImage a = cpu.image(kind), b = gpu.image(kind);
        CHECK(a.width == b.width && a.height == b.height && !a.rgba == !b.rgba);
        if (!a.rgba || !b.rgba || a.width != b.width || a.height != b.height)
            continue;
        const size_t n = size_t(a.width) * a.height;
        size_t over = 0;
        int worst = 0;
        for (size_t i = 0; i < n; ++i) {
            int d = 0;
            for (int c = 0; c < 4; ++c)
                d = std::max(d, std::abs(int(a.rgba[4 * i + c]) - int(b.rgba[4 * i + c])));
            worst = std::max(worst, d);
            over += d > 1;
        }
        if (over * 5000 > n) {
            std::fprintf(stderr, "%s, mode %d, image %d: %zu of %zu texels differ by more than 1, by up to %d\n", name.c_str(), mode, kind,
                         over, n, worst);
            ++g_failures;
        }
    }
}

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
            Compare(name, mode, cpu, gpu);
            ++compared;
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
    CHECK(!Same(first, cpu));   // (or the checks below tell nothing)
    const Baked otherCpu = Bake(paint, "", PATINA_SPLIT, "another");
    Use(device.c_str());
    const Baked other = Bake(paint, "", PATINA_SPLIT, "another");
    CHECK(!Same(other, otherCpu));
    for (const Failure f : {Failure::NoDevice, Failure::Lost, Failure::Slow, Failure::Memory}) {
        patina::gpu::FailNext(f);
        Use(device.c_str());
        CHECK(!Bake(paint, "", PATINA_SPLIT).baked);
        patina::gpu::FailNext(f);
        Use("");
        CHECK(Same(cpu, Bake(paint, "", PATINA_SPLIT)));
        const Baked next = Bake(paint, "", PATINA_SPLIT);
        // (no device: not looked for again; the part that failed it by itself: the CPU's from then on, and no other)
        CHECK(Same(f == Failure::Memory ? first : cpu, next));
        CHECK(Same(f == Failure::NoDevice ? otherCpu : other, Bake(paint, "", PATINA_SPLIT, "another")));
    }
    // Lost with several at work: each is the device's all the same, tried again alone; as often as it happens.
    patina::gpu::FailNext(Failure::None);
    for (int round = 0; round < 8; ++round) {
        patina::gpu::FailNext(Failure::LostTogether, false);
        std::vector<Baked> beside(3);
        std::vector<std::thread> threads;
        for (Baked& b : beside)
            threads.emplace_back([&] { b = Bake(paint, "", PATINA_SPLIT); });
        for (std::thread& t : threads)
            t.join();
        for (const Baked& b : beside)
            CHECK(b.baked && Same(first, b));
    }
    // Parts that each lose it by themselves: the device is given up only where no bake is done between them.
    for (const bool between : {true, false}) {
        patina::gpu::FailNext(Failure::None);
        for (int k = 0; k < 7; ++k) {
            patina::gpu::FailNext(Failure::Lost, false);
            CHECK(Bake(paint, "", PATINA_SPLIT, ("loses" + std::to_string(k)).c_str()).baked);
            if (between)
                CHECK(Same(other, Bake(paint, "", PATINA_SPLIT, "another")));
        }
        CHECK(Same(between ? other : otherCpu, Bake(paint, "", PATINA_SPLIT, "another")));
    }
    patina::gpu::FailNext(Failure::None);
    patina_shutdown();
    Use(device.c_str());
    CHECK(Same(first, Bake(paint, "", PATINA_SPLIT)));   // (opened again)
    patina_shutdown();
    // Told to keep to the CPU: it does, but for a PATINA_DEVICE that says otherwise.
    patina_use_device(0);
    CHECK(Same(first, Bake(paint, "", PATINA_SPLIT)));
    Use("");
    CHECK(patina_bakes_at_once() == 1);
    CHECK(Same(cpu, Bake(paint, "", PATINA_SPLIT)));
    patina_use_device(1);
    CHECK(Same(first, Bake(paint, "", PATINA_SPLIT)));
    patina_shutdown();

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All %zu bakes agree (each material in three modes)\n", compared);
    return 0;
}
