#pragma once

// What the tests of the bakes elsewhere than on the CPU share: a part, its bake, and whether two are the same.

#include <patina/patina.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

inline int g_failures = 0;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::fprintf(stderr, "CHECK FAILED: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            ++g_failures;                                                           \
        }                                                                           \
    } while (0)

inline void Use(const char* device) {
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
    // A cylinder's side, of `sides` long thin triangles in pairs, sharing their corners.
    Part(uint32_t sides, float radius, float height) {
        for (uint32_t k = 0; k <= sides; ++k)
            for (int end = 0; end < 2; ++end) {
                const float turn = 6.2831853f * float(k) / float(sides), c = std::cos(turn), s = std::sin(turn);
                positions.insert(positions.end(), {radius * c, radius * s, end * height});
                normals.insert(normals.end(), {c, s, 0});
                uvs.insert(uvs.end(), {radius * turn, end * height});
            }
        for (uint32_t k = 0; k < 2 * sides; k += 2)
            indices.insert(indices.end(), {k, k + 2, k + 3, k, k + 3, k + 1});
        faces = {0, uint32_t(indices.size())};
    }
};

struct Baked {
    std::unique_ptr<PatinaBaked, void (*)(PatinaBaked*)> baked{nullptr, patina_baked_free};
    std::string error;
    PatinaImage image(int kind) const { return patina_baked_image(baked.get(), kind); }
    std::string by() const { return patina_baked_by(baked.get()); }
    std::string why() const { return patina_baked_why(baked.get()); }
};
inline Baked Bake(const std::string& smart, const std::string& dir, int mode, const char* name = "gpu_test",
                  const Part* other = nullptr, const PatinaPose* pose = nullptr) {
    static const Part block;
    const Part& part = other ? *other : block;
    static const PatinaContact contact{{0.15, 0.1, 0.05}, 0.05, 0.9};
    PatinaPartDesc d{};
    d.name = name;
    d.mesh = {part.positions.data(), part.normals.data(), part.uvs.data(), uint32_t(part.positions.size() / 3),
              part.indices.data(), uint32_t(part.indices.size()), part.faces.data(), uint32_t(part.faces.size() / 2)};
    for (int i = 0; i < 9; i += 4)
        d.pose.rotation[i] = 1;
    d.pose.scale = 1;
    if (pose)
        d.pose = *pose;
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

// A material of sub-flows (chipped_paint has an edge_wear in it), and growths over it where two of them say.
inline const char* const kFlows = R"({"name": "flows", "conditions": {"wetness": 0.6, "humidity": 0.9, "light": 0.6, "airTemperature": 14, "surfaceTemperature": 14, "days": 1500},
  "stages": [{"type": "tops", "name": "up"}, {"type": "corners", "name": "in"}, {"type": "runs", "name": "wetted"},
    {"type": "layer", "name": "metal", "albedo": "1 * vec(0.5, 0.5, 0.5) * 1", "roughness": 0.4, "metalness": 1},
    {"type": "chipped_paint", "name": "coat", "where": "0.6 * wetted_left", "paint": [0.1, 0.2, 0.3]},
    {"type": "moss", "name": "above", "where": "up"},
    {"type": "limescale", "name": "marks", "where": "wetted"},
    {"type": "moss", "name": "inside", "where": "(1 - up) * in", "seed": 3, "wetness": "0.3 + 0.7 * wetted", "colour": [0.3, 0.1, 0.02]}]})";

// What to bake: a material's name, where its file is, and what else its smart block says.
struct Case {
    std::string name, dir, more;
    bool normals = true;
    std::string smart() const { return "{\"material\": " + (name[0] == '{' ? name : "\"" + name + "\"") + ", \"texel\": 0.001, \"normals\": " + (normals ? "true" : "false") + more + "}"; }
    std::string what() const { return (name[0] == '{' ? "flows" : name) + more + (normals ? "" : ", no normals"); }
};
// Every built-in, and every growth: baked in, and by itself.
inline std::vector<Case> BuiltinCases() {
    std::vector<Case> out;
    for (uint32_t i = 0; i < patina_builtin_count(); ++i)
        out.push_back({patina_builtin_name(i), "", ""});
    // Texels so large that what is measured round them is wider, and they are judged in bands (bands.glsl); at several points too.
    out.push_back({"worn_paint", "", ", \"texel\": 0.03"});
    out.push_back({R"json({"name": "sampled", "samples": 2, "let": {"cut": "smooth(0.45, 0.55, 0.6 * convex + 0.4 * broadConvex + 0.5 * fbm(400, 3, 1))", "low": "smooth(0.05, 0.3, occlusion + crease)"},
        "layers": [{"albedo": "vec(0.5, 0.4 * (1 - low), 0.3)", "roughness": "0.4 + 0.5 * cut", "metalness": "cut", "height": "0.0002 * cut"}]})json", "", ", \"texel\": 0.006"});
    char* const text = patina_subflows("", nullptr, 0);
    const std::string all = text ? text : "";
    patina_free(text);
    for (const char* growth : {"mould", "frost", "limescale", "moss", "lichen", "dust"}) {
        if (all.find("\"" + std::string(growth) + "\"") == std::string::npos)
            continue;   // (built without the library)
        const std::string one = "{\"growth\": \"" + std::string(growth) + "\", \"amount\": 0.6}";
        out.push_back({"worn_paint", "", ", \"growths\": [" + one + "]"});
        out.push_back({"bare_metal", "", ", \"growth\": " + one});
        out.push_back({"bare_metal", "", ", \"growth\": " + one, false});   // (it reads the heights under it all the same)
    }
    // Sub-flows, one in another, and growths where a mask says, two of one kind.
    if (all.find("\"chipped_paint\"") != std::string::npos)
        out.push_back({std::string(kFlows), "", ""});
    return out;
}

inline bool Same(const Baked& a, const Baked& b) {
    for (int kind = PATINA_ALBEDO; kind <= PATINA_VARIANT_FILM; ++kind) {
        const PatinaImage x = a.image(kind), y = b.image(kind);
        if (x.width != y.width || x.height != y.height || !x.rgba != !y.rgba ||
            (x.rgba && !std::equal(x.rgba, x.rgba + size_t(x.width) * x.height * 4, y.rgba)))
            return false;
    }
    return true;
}

// The same images, but for 1 texel in `one` that may differ by 1 of 255, and 1 in 5 of those by more (the other side of a
// border: a grain's, a layer's). `oneMask`: the same for the debug values, which can be lines far finer than a texel.
inline void Compare(const std::string& what, const Baked& cpu, const Baked& other, size_t one, size_t oneMask = 0) {
    for (int kind = PATINA_ALBEDO; kind <= PATINA_VARIANT_FILM; ++kind) {
        const PatinaImage a = cpu.image(kind), b = other.image(kind);
        CHECK(a.width == b.width && a.height == b.height && !a.rgba == !b.rgba);
        if (!a.rgba || !b.rgba || a.width != b.width || a.height != b.height)
            continue;
        const size_t n = size_t(a.width) * a.height;
        size_t any = 0, over = 0;
        int worst = 0;
        for (size_t i = 0; i < n; ++i) {
            int d = 0;
            for (int c = 0; c < 4; ++c)
                d = std::max(d, std::abs(int(a.rgba[4 * i + c]) - int(b.rgba[4 * i + c])));
            worst = std::max(worst, d);
            // (what no face covers is filled in flat squares, each from one value: one that differs counts once)
            const auto as = [&](size_t j) { return std::equal(a.rgba + 4 * i, a.rgba + 4 * i + 4, a.rgba + 4 * j) && std::equal(b.rgba + 4 * i, b.rgba + 4 * i + 4, b.rgba + 4 * j); };
            if (d > 0 && ((i % a.width && as(i - 1)) || (i >= a.width && as(i - a.width))))
                continue;
            any += d > 0, over += d > 1;
        }
        const size_t allowed = kind == PATINA_MASKS && oneMask ? oneMask : one;
        if (any * allowed > n || over * one * 5 > n) {
            std::fprintf(stderr, "%s, image %d: %zu of %zu texels differ, %zu by more than 1, by up to %d\n", what.c_str(), kind, any, n,
                         over, worst);
            ++g_failures;
        }
    }
}
