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
    std::string by() const { return patina_baked_backend(baked.get()); }
    std::string why() const { return patina_baked_fallback_reason(baked.get()); }
};
// What pictures.json names: a badge with a soft edge, and a weave to repeat.
struct Pictures {
    std::vector<uint8_t> badge, weave;
    PatinaInputImage images[2];
    Pictures() {
        for (int y = 0; y < 23; ++y)
            for (int x = 0; x < 37; ++x) {
                const float out = std::hypot((x - 18) / 18.0f, (y - 11) / 11.0f);
                badge.insert(badge.end(), {uint8_t(7 * x), uint8_t(11 * y), uint8_t(x * y % 256), uint8_t(255 * std::clamp(3 - 3 * out, 0.0f, 1.0f))});
            }
        for (int i = 0; i < 16 * 12; ++i)
            weave.insert(weave.end(), {uint8_t(i * 37 % 256), uint8_t(i % 16 < 8 ? 220 : 40), uint8_t(i / 16 * 20), 255});
        images[0] = {"badge", {37, 23, badge.data()}}, images[1] = {"weave", {16, 12, weave.data()}};
    }
};
// Beside PatinaBakeMode's: as a texture that repeats, facing y; and those that face x and z, with an up aslant.
constexpr int kTile = 3, kTileX = 4, kTileZ = 5;
// One of the three, for a list of materials to have them all in turn.
inline int TileInTurn(size_t i) { return kTile + int(i % 3); }
inline Baked Bake(const std::string& smart, const std::string& dir, int mode, const char* name = "gpu_test",
                  const Part* other = nullptr, const PatinaPose* pose = nullptr) {
    static const Part block;
    static const Pictures pictures;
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
    if (mode >= kTile) {
        char error[512] = "";
        Baked out;
        static const double up[3] = {0, 0.6, 0.8};
        const PatinaTileDesc tile{smart.c_str(), dir.c_str(), 0.21, 240, mode == kTile ? PATINA_FACING_Y : mode == kTileX ? PATINA_FACING_X : PATINA_FACING_Z,
                                  mode == kTile ? nullptr : up, pictures.images, 2};
        out.baked.reset(patina_bake_repeating(&tile, error, sizeof error));
        out.error = error;
        return out;
    }
    d.mode = mode;
    d.contacts = &contact, d.contactCount = 1;
    d.images = pictures.images, d.imageCount = 2;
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

// A film over a metal, chipped where a renderer would cut it, more of it where the part is placed.
inline const char* const kFilmChips = R"json({"name": "film_chips", "params": {"least": 40}, "film": {"index": 1.9, "least": "$least", "most": 300},
  "generators": [{"type": "facing", "name": "above", "direction": "up"}],
  "let": {"rough": "fbm(90, 3, 4)", "chips": "smooth(0.5, 0.6, convex + rough - 0.4)"},
  "layers": [{"name": "metal", "albedo": "vec(0.6, 0.55, 0.5)", "roughness": 0.35, "metalness": 1, "film": "0.4 + 0.6 * clamp01(above)", "filmThickness": "mix($least, 300, rough)", "height": "0.0004 * rough"},
    {"name": "chips", "albedo": {"to": "vec(0.1, 0.1, 0.1)", "mask": "chips"}, "roughness": {"to": 0.8, "mask": "chips"}, "film": {"to": 0.2, "mask": "chips"}, "height": {"to": "below - 0.0003", "mask": "chips"}}],
  "detail": {"noise": [{"frequency": 700, "octaves": 3, "amount": 0.5}],
    "layers": [{"layer": "chips", "field": "convex + rough - 0.4", "bakedMask": 0, "at": 0.55, "albedo": "vec(0.1, 0.1, 0.1)", "roughness": 0.8, "metalness": 1, "film": 0.2, "filmThickness": "$least + 10"}]}})json";

// What to bake: a material's name, where its file is, and what else its smart block says.
struct Case {
    std::string name, dir, more;
    bool normals = true;
    std::string smart() const { return "{\"material\": " + (name[0] == '{' ? name : "\"" + name + "\"") + ", \"texel\": 0.001, \"normals\": " + (normals ? "true" : "false") + more + "}"; }
    std::string what() const { return (name[0] == '{' ? name.substr(10, name.find('"', 10) - 10) : name) + more + (normals ? "" : ", no normals"); }
};
// (one that says so itself)
inline bool CantRepeat(const Baked& b) { return !b.baked && b.error.find("can't repeat") != std::string::npos; }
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
    // The heights too; and a film beside a runtime detail: chips that let one of its own through, and a fine one.
    out.push_back({"worn_paint", "", ", \"height\": true"});
    out.push_back({"bare_metal", "", ", \"height\": true", false});
    out.push_back({kFilmChips, "", ", \"height\": true, \"detail\": true"});
    out.push_back({kFilmChips, "", ""});
    if (all.find("\"chipped_paint\"") != std::string::npos)
        out.push_back({"titanium_heat", "", ", \"detail\": true"});
    // The light let through: with nothing else in its image, beside a film, and through a growth.
    out.push_back({"worn_paint", "", ", \"transmission\": true, \"height\": true"});
    out.push_back({kFilmChips, "", ", \"transmission\": true"});
    if (all.find("\"frost\"") != std::string::npos)
        out.push_back({"used_glass", "", ", \"transmission\": true, \"growths\": [{\"growth\": \"frost\", \"amount\": 0.6}]"});
    // Sub-flows, one in another, and growths where a mask says, two of one kind.
    if (all.find("\"chipped_paint\"") != std::string::npos)
        out.push_back({std::string(kFlows), "", ""});
    // Blurs far wider than a texel (blur_points.glsl).
    out.push_back({"old_bare", "", ", \"texel\": 0.001"});
    return out;
}

struct Heights {
    uint32_t width, height;
    double least, most;
    const uint16_t* values;
    Heights(const Baked& of, int variant) : values(patina_baked_height(of.baked.get(), variant, &width, &height, &least, &most)) { }
    double at(size_t i) const { return least + values[i] / 65535.0 * (most - least); }
};
inline bool Same(const Baked& a, const Baked& b) {
    for (int kind = PATINA_ALBEDO; kind <= PATINA_VARIANT_TRANSMISSION; ++kind) {
        const PatinaImage x = a.image(kind), y = b.image(kind);
        if (x.width != y.width || x.height != y.height || !x.rgba != !y.rgba ||
            (x.rgba && !std::equal(x.rgba, x.rgba + size_t(x.width) * x.height * 4, y.rgba)))
            return false;
    }
    for (int variant = 0; variant < 2; ++variant) {
        const Heights x(a, variant), y(b, variant);
        if (x.width != y.width || x.height != y.height || x.least != y.least || x.most != y.most || !x.values != !y.values ||
            (x.values && !std::equal(x.values, x.values + size_t(x.width) * x.height, y.values)))
            return false;
    }
    return true;
}

// The same images, but for 1 texel in `one` that may differ by 1 of 255, and 1 in 5 of those by more (the other side of a
// border: a grain's, a layer's). `oneMask`: how many debug values may differ, which can be lines far finer than a texel;
// `oneMaskFar`: 1 in 5 of these by more (`one` if not given).
inline void Compare(const std::string& what, const Baked& cpu, const Baked& other, size_t one, size_t oneMask = 0, size_t oneMaskFar = 0) {
    for (int kind = PATINA_ALBEDO; kind <= PATINA_VARIANT_TRANSMISSION; ++kind) {
        const PatinaImage a = cpu.image(kind), b = other.image(kind);
        CHECK(a.width == b.width && a.height == b.height && !a.rgba == !b.rgba);
        if (!a.rgba || !b.rgba || a.width != b.width || a.height != b.height)
            continue;
        const size_t n = size_t(a.width) * a.height;
        size_t any = 0, over = 0;
        int worst = 0;
        // (a flat normal is 127.5, which the least rounding makes 127 or 128)
        const bool flatTies = oneMask && (kind == PATINA_NORMAL || kind == PATINA_VARIANT_NORMAL);
        for (size_t i = 0; i < n; ++i) {
            int d = 0;
            for (int c = 0; c < 4; ++c) {
                const int ours = a.rgba[4 * i + c], theirs = b.rgba[4 * i + c];
                if (!(flatTies && ours + theirs == 255 && std::abs(ours - theirs) == 1))
                    d = std::max(d, std::abs(ours - theirs));
            }
            worst = std::max(worst, d);
            // (what no face covers is filled in flat squares, each from one value: one that differs counts once)
            const auto as = [&](size_t j) { return std::equal(a.rgba + 4 * i, a.rgba + 4 * i + 4, a.rgba + 4 * j) && std::equal(b.rgba + 4 * i, b.rgba + 4 * i + 4, b.rgba + 4 * j); };
            if (d > 0 && ((i % a.width && as(i - 1)) || (i >= a.width && as(i - a.width))))
                continue;
            any += d > 0, over += d > 1;
        }
        const size_t allowed = kind == PATINA_MASKS && oneMask ? oneMask : one;
        const size_t far = kind == PATINA_MASKS && oneMaskFar ? oneMaskFar : one;
        if (any * allowed > n || over * far * 5 > n) {
            std::fprintf(stderr, "%s, image %d: %zu of %zu texels differ, %zu by more than 1, by up to %d\n", what.c_str(), kind, any, n,
                         over, worst);
            ++g_failures;
        }
    }
    // (heights: as many by a 255th of their range, or a micrometre if that is more)
    for (int variant = 0; variant < 2; ++variant) {
        const Heights a(cpu, variant), b(other, variant);
        CHECK(a.width == b.width && a.height == b.height && !a.values == !b.values);
        if (!a.values || !b.values || a.width != b.width || a.height != b.height)
            continue;
        const size_t n = size_t(a.width) * a.height;
        size_t over = 0;
        double worst = 0;
        for (size_t i = 0; i < n; ++i) {
            const double d = std::abs(a.at(i) - b.at(i));
            worst = std::max(worst, d), over += d > std::max(1e-6, (a.most - a.least) / 255);
        }
        if (over * one * 5 > n) {
            std::fprintf(stderr, "%s, heights %d: %zu of %zu texels differ, by up to %g m\n", what.c_str(), variant, over, n, worst);
            ++g_failures;
        }
    }
}
