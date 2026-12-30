// patina.h over the C++ API: one part's bake, from the part alone (its mesh,
// pose, look, contacts, focus and weather), so a host bakes a part the same way
// whichever side runs it.

#include <patina/bake.hpp>
#include <patina/growth.hpp>
#include <patina/patina.h>
#include <patina/stages.hpp>

#include "bake_inputs.hpp"
#include "detail.hpp"
#ifdef PATINA_WEBGL2
#include "gl/gl_bake.hpp"
#endif
#include "gpu/gpu.hpp"
#include "json.hpp"
#include "stages_impl.hpp"
#include "material_impl.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace patina;

struct PatinaBaked {
    std::vector<float> uvs;
    std::vector<uint32_t> copiedFrom, indices;
    Textures textures;
    double mmPerTexel = 0;
};

namespace patina {
Textures BakeAnywhere(const Mesh& mesh, const Atlas& atlas, const Look& look, const BakeOptions& options, bool normals);
}

namespace {

using Box = PointCloud::Box;

bool Finite(const double* v, int n) {
    return std::all_of(v, v + n, [](double x) { return std::isfinite(x); });
}

// What a part can't be baked from, whatever its mesh: no key for it either.
void CheckPart(const PatinaPartDesc& d) {
    if (!d.smart)
        throw std::runtime_error("no smart block");
    if (d.mode < PATINA_POSED || d.mode > PATINA_SPLIT)
        throw std::runtime_error("unknown bake mode " + std::to_string(d.mode));
    if (!Finite(d.pose.rotation, 9) || !Finite(d.pose.translation, 3) || !std::isfinite(d.pose.scale) || !(d.pose.scale > 0))
        throw std::runtime_error("a pose needs numbers, its scale over 0");
    if (d.contactCount && !d.contacts)
        throw std::runtime_error("contacts counted but not given");
    for (uint32_t i = 0; i < d.contactCount; ++i)
        if (!Finite(d.contacts[i].centre, 3) || !std::isfinite(d.contacts[i].radius) || !std::isfinite(d.contacts[i].strength))
            throw std::runtime_error("a contact that is not numbers");
    if ((d.focus && !Finite(d.focus, 3)) || (d.weathering && !Finite(d.weathering, 9)))
        throw std::runtime_error("a focus or weathering that is not numbers");
}

Mesh ToMesh(const PatinaMeshDesc& d) {
    if (!d.positions || !d.indices || !d.indexCount || d.indexCount % 3 != 0)
        throw std::runtime_error("a mesh needs positions and a triangle list");
    if (!d.faces || !d.faceCount)
        throw std::runtime_error("a mesh needs its faces");
    if (!std::all_of(d.positions, d.positions + 3 * size_t(d.vertexCount), [](float x) { return std::isfinite(x); }))
        throw std::runtime_error("a mesh with a position that is not a number");
    Mesh m;
    m.vertices.resize(d.vertexCount);
    for (uint32_t i = 0; i < d.vertexCount; ++i) {
        Vertex& v = m.vertices[i];
        std::memcpy(v.position, d.positions + 3 * i, sizeof v.position);
        if (d.normals)
            std::memcpy(v.normal, d.normals + 3 * i, sizeof v.normal);
        if (d.uvs)
            std::memcpy(v.uv, d.uvs + 2 * i, sizeof v.uv);
    }
    m.indices.assign(d.indices, d.indices + d.indexCount);
    for (uint32_t i : m.indices)
        if (i >= d.vertexCount)
            throw std::runtime_error("an index past the vertices");
    for (uint32_t f = 0; f < d.faceCount; ++f) {
        const uint32_t first = d.faces[2 * f], count = d.faces[2 * f + 1];
        if (first > d.indexCount || count > d.indexCount - first)
            throw std::runtime_error("a face past the indices");
        m.faces.push_back({first, count});
    }
    return m;
}

Vec3 ToVec(const double* v) { return {float(v[0]), float(v[1]), float(v[2])}; }

Pose ToPose(const PatinaPose& p) {
    Pose pose;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            pose.r[r][c] = float(p.rotation[3 * r + c]);
    pose.scale = float(p.scale);
    pose.t = ToVec(p.translation);
    return pose;
}

Box BoundsOf(const Mesh& mesh, const Pose& pose) {
    Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    for (const Vertex& v : mesh.vertices) {
        const Vec3 p = pose.point(v.position);
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    return {lo, hi};
}

Box Grow(const Box& b, float by) {
    return {{b.lo.x - by, b.lo.y - by, b.lo.z - by}, {b.hi.x + by, b.hi.y + by, b.hi.z + by}};
}

// Where a part's surface is sampled: all of it, or round the focus if it is big.
Box Sampled(const Box& whole, const Vec3* focus) {
    Box bounds = Grow(whole, 0.035f);
    const float focusReach = 2.5f;
    if (focus && !(bounds.hi.x - bounds.lo.x < 2 * focusReach && bounds.hi.y - bounds.lo.y < 2 * focusReach &&
                   bounds.hi.z - bounds.lo.z < 2 * focusReach)) {
        bounds.lo = {std::max(bounds.lo.x, focus->x - focusReach), std::max(bounds.lo.y, focus->y - focusReach),
                     std::max(bounds.lo.z, focus->z - focusReach)};
        bounds.hi = {std::min(bounds.hi.x, focus->x + focusReach), std::min(bounds.hi.y, focus->y + focusReach),
                     std::min(bounds.hi.z, focus->z + focusReach)};
    }
    return bounds;
}

bool Meets(const Box& a, const Box& b) {
    return !(a.hi.x < b.lo.x || a.lo.x > b.hi.x || a.hi.y < b.lo.y || a.lo.y > b.hi.y || a.hi.z < b.lo.z ||
             a.lo.z > b.hi.z);
}

std::string BuiltinText(const std::string& name);
std::string FileContents(const std::string& path);

// Materials read from files, kept (a host bakes many parts with one).
const Material& FileMaterial(const std::string& path) {
    static detail::Mutex mutex;
    // (by what the file says now: an edited one is read again, and the key, which
    // has the file's contents, names a bake made from them)
    static std::map<std::string, std::unique_ptr<Material>> loaded;
    const std::string contents = FileContents(path);
    const detail::Locked lock(mutex);
    auto& m = loaded[path + '\n' + contents];
    if (!m)
        m = std::make_unique<Material>(Material::Load(path));
    return *m;
}

// What a material written in the smart block itself is called.
std::string InlineName(const json::Value& material) {
    const json::Value* n = material.get("name");
    return n && n->type == json::Value::String && !n->s.empty() ? n->s : "material";
}

// The smart block, as the offline bake read it.
struct Spec {
    Look look;
    std::string name, path;   // the material's; path: the file it is read from ("": a built-in, or in the block)
    std::string text;         // that of one in the block itself ("": none)
    std::shared_ptr<const Material> own = {};   // it
    double texel = 0.00125;
    bool focus = false, normals = false, height = false;
    std::string grown;        // the material's text with its growths ("": it has none)
    GrowthLook growth;        // of one baked by itself
};

// What grows on a part: a built-in sub-flow's name, or the JSON of one, or of a file.
std::string GrowthText(const json::Value& v, const char* materialDir) {
    if (v.type == json::Value::Object)
        return json::write(v);
    if (v.type != json::Value::String)
        throw std::runtime_error("\"growth\": a name or a definition expected");
    for (size_t i = 0; i < detail::kBuiltinSubflowCount; ++i)
        if (v.s == detail::kBuiltinSubflows[i].name)
            return v.s;
    return FileContents((std::filesystem::path(materialDir ? materialDir : ".") / v.s).lexically_normal().string());
}
// The block's material as the plain stages it stands for, with what the block says grows on it and what it is in ("" if it
// is as plain as it was written).
std::string Grown(const json::Value& block, const std::string& material, const char* materialDir, GrowthLook* look = nullptr, bool* grows = nullptr) {
    const json::Value *growths = block.get("growths"), *alone = block.get("growth"), *conditions = block.get("conditions");
    if (growths && growths->type != json::Value::Array)
        throw std::runtime_error("\"growths\": a list expected");
    std::vector<GrowthRequest> requests;
    const auto add = [&](const json::Value& v) {
        if (v.type == json::Value::String)
            return requests.push_back({GrowthText(v, materialDir), ""});
        const json::Value* g = v.get("growth");
        if (!g)
            throw std::runtime_error("a growth: its name, or {\"growth\": name, ...its parameters} expected");
        json::Value settings = json::Value::object();
        for (const auto& [key, x] : v.o)
            if (key != "growth")
                settings.set(key, x);
        requests.push_back({GrowthText(*g, materialDir), json::write(settings)});
    };
    for (size_t i = 0; growths && i < growths->a.size(); ++i)
        add(growths->a[i]);
    if (alone)
        add(*alone);
    if (requests.empty()) {
        if (material.find("\"stages\"") == std::string::npos)
            return {};
        const MaterialChain c = MaterialChain::Parse(material);
        const bool plain = c.conditions.empty() && std::none_of(c.stages.begin(), c.stages.end(), [](const Stage& s) {
            return std::holds_alternative<stage::Subflow>(s.does) || std::holds_alternative<stage::Growth>(s.does);
        });
        if (plain && (!conditions || WithGrowths(material, {}, json::write(*conditions)) == WithGrowths(material, {}, "")))
            return {};
    }
    if (grows)
        *grows = true;
    return WithGrowths(material, requests, conditions ? json::write(*conditions) : std::string(), alone, look);
}

Spec ParseSpec(const std::string& text, const char* materialDir) {
    const json::Value block = json::parse(text);
    if (block.type != json::Value::Object)
        throw std::runtime_error("the smart block is not an object");
    Spec spec;
    std::string name = "worn_paint";
    const json::Value* given = block.get("material");
    if (given && given->type == json::Value::String)
        name = given->s;
    if (given && given->type == json::Value::Object) {
        spec.text = json::write(*given);
        spec.own = std::make_shared<const Material>(Material::Parse(spec.text));
        name = InlineName(*given);
        spec.look.material = spec.own.get();
    } else
        spec.look.material = Material::Builtin(name);
    spec.name = name;
    if (!spec.look.material) {
        spec.path = (std::filesystem::path(materialDir ? materialDir : ".") / name).lexically_normal().string();
        spec.look.material = &FileMaterial(spec.path);
    }
    for (const auto& [key, value] : block.o) {
        if (key == "material" || key == "growths" || key == "growth" || key == "conditions")
            continue;
        if (key == "texel") {
            if (value.type != json::Value::Number || !std::isfinite(value.n) || !(value.n > 0))
                throw std::runtime_error(name + ": \"texel\" is metres, over 0");
            spec.texel = value.n;
            continue;
        }
        if (key == "detail") {
            spec.look.detail = value.type == json::Value::Bool ? value.b : value.n != 0;
            continue;
        }
        if (key == "focus" || key == "normals" || key == "height") {
            (key == "focus" ? spec.focus : key == "normals" ? spec.normals : spec.height) = value.type == json::Value::Bool ? value.b : value.n != 0;
            continue;
        }
        std::vector<double>& v = spec.look.params[key];
        if (value.type == json::Value::Array)
            for (const json::Value& x : value.a) {
                if (x.type != json::Value::Number)
                    throw std::runtime_error(name + ": \"" + key + "\" is not a number or a colour");
                v.push_back(x.n);
            }
        else if (value.type == json::Value::Number)
            v.push_back(value.n);
        else
            throw std::runtime_error(name + ": \"" + key + "\" is not a number or a colour");
    }
    bool grows = false;
    spec.grown = Grown(block, spec.own ? spec.text : !spec.path.empty() ? FileContents(spec.path) : BuiltinText(spec.name), materialDir, &spec.growth, &grows);
    if (!spec.grown.empty()) {
        spec.own = std::make_shared<const Material>(Material::Parse(spec.grown));
        spec.look.material = spec.own.get();
        spec.look.detail = spec.look.detail && !grows;   // (none with a growth: the renderer would draw it over it)
    }
    return spec;
}

// ---- keys -------------------------------------------------------------------

using detail::Sha256;

// What a bake makes from what it reads: bump it whenever that changes (the
// look, the layout, an encoding), so every part keyed before is baked again.
// A version, not the code's own hash: a key must be the same on every
// platform and build (a scene's wear baked on a desktop is a headset's too),
// and a rebuild that changes nothing must not bake everything again.
// bake 2 (2026-12-09): per-candidate scratch / fleck / drop streams, built-in materials' text keyed,
// the intrinsic seed from the mesh and material, the wear split's placement rule
// bake 3 (2026-12-09): the wear split everywhere (the intrinsic and placement bakes as fixed in a8fdeba:
// part-frame flow, no normal-only variant, no empty mask), one version for the full rebake
// bake 4 (2026-12-09): the surface sums a bucket of texels at a time in float SIMD lanes (that stage 1.6-3.3x
// faster on 6 cores; the low bits differ, and a cell counted twice through a shared hash key now counts once)
// bake 5 (2026-12-29): the whole bake in float with the shaders' own text, so the CPU and Vulkan give the same bytes; the
// fill reads halves on the CPU too; tape_wrap's shades by rand()
constexpr const char* kBakeVersion = "patina bake 6";

// A name's hash, the same on every platform (std::hash isn't): the look's seeds.
uint64_t NameHash(const std::string& name) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : name)
        h = (h ^ c) * 1099511628211ull;
    return h;
}

// A built-in material's JSON ("" if there is none of that name).
std::string BuiltinText(const std::string& name) {
    for (size_t i = 0; i < detail::kBuiltinMaterialCount; ++i)
        if (name == detail::kBuiltinMaterials[i].name)
            return detail::kBuiltinMaterials[i].json;
    return {};
}

std::string FileContents(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error(path + ": can't be read");
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

template <class T>
void AddArray(Sha256& sha, const T* data, size_t count) {
    sha.add(data != nullptr);
    if (data)
        sha.add(data, count * sizeof(T));
}

void AddPose(Sha256& sha, const PatinaPose& p) {
    sha.add(p.rotation);
    sha.add(p.scale);
    sha.add(p.translation);
}

// The mesh as given, hashed.
std::string MeshKey(const PatinaMeshDesc& m) {
    Sha256 sha;
    sha.add(m.vertexCount);
    AddArray(sha, m.positions, 3 * size_t(m.vertexCount));
    AddArray(sha, m.normals, 3 * size_t(m.vertexCount));
    AddArray(sha, m.uvs, 2 * size_t(m.vertexCount));
    sha.add(m.indexCount);
    AddArray(sha, m.indices, m.indexCount);
    sha.add(m.faceCount);
    AddArray(sha, m.faces, 2 * size_t(m.faceCount));
    return sha.hex();
}

// The wear split's marks in the part's own frame (p = R (s q) + t: a point's R^T (p - t), a
// direction's R^T d), rounded (1e-7 m, 1e-9) so copies placed alike key and bake alike. In double, as the host gives
// them: a mark is found from where the part is before anything is in float, so far from the origin it is as exact as near.
struct PartFrame {
    double rt[9];   // R^T, row-major
    double t[3];
    static double Round(double v, double q) {
        const double r = std::nearbyint(v / q) * q;
        return r == 0 ? 0.0 : r;   // (+0, not -0)
    }
    explicit PartFrame(const PatinaPose& p) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                rt[3 * r + c] = p.rotation[3 * c + r];
        for (int k = 0; k < 3; ++k)
            t[k] = p.translation[k];
    }
    using Three = std::array<double, 3>;
    Three direction(const double* d) const {
        const Three v = {rt[0] * d[0] + rt[1] * d[1] + rt[2] * d[2], rt[3] * d[0] + rt[4] * d[1] + rt[5] * d[2],
                                       rt[6] * d[0] + rt[7] * d[1] + rt[8] * d[2]};
        const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        return l > 0 ? Three{Round(v[0] / l, 1e-9), Round(v[1] / l, 1e-9), Round(v[2] / l, 1e-9)} : Three{0, 0, 1};
    }
    Three point(const double* p) const {
        const double d[3] = {p[0] - t[0], p[1] - t[1], p[2] - t[2]};
        return {Round(rt[0] * d[0] + rt[1] * d[1] + rt[2] * d[2], 1e-7), Round(rt[3] * d[0] + rt[4] * d[1] + rt[5] * d[2], 1e-7),
                Round(rt[6] * d[0] + rt[7] * d[1] + rt[8] * d[2], 1e-7)};
    }
    std::array<double, 9> turn() const {
        std::array<double, 9> out;
        for (int i = 0; i < 9; ++i)
            out[i] = Round(rt[i], 1e-9);
        return out;
    }
};

// What a material's generators read of the placement: the weather (up, rain, sun), a body-frame vector.
struct Reads {
    bool weather = false, vector = false;
    explicit Reads(const Material& material) {
        for (const auto& g : material.impl().generators) {
            weather = weather || g.direction == "up" || g.direction == "rain" || g.direction == "sun" ||
                      (g.type == "flow" && g.direction.empty());
            vector = vector || (g.direction == "vector" && !g.partFrame);
        }
    }
};

// What Bake reads: the part, its look, where it is, and the contacts over it.
// The mesh enters only as its key and its bounds where the part is posed
// (KeyOf), so a host can keep those (patina_mesh_summary) and not the mesh.
std::string KeyOf(const PatinaPartDesc& d, const std::string& meshKey, const Box& whole);

std::string Key(const PatinaPartDesc& d) {
    return KeyOf(d, MeshKey(d.mesh), BoundsOf(ToMesh(d.mesh), ToPose(d.pose)));
}

// The bake's version, the material and what the smart block says of it.
void AddLook(Sha256& sha, const Spec& spec) {
    sha.add(std::string(kBakeVersion));
    sha.add(spec.name);
    if (!spec.grown.empty())   // (only then: other parts' keys stay as they were)
        sha.add(std::string("growths")), sha.add(spec.grown);
    else if (spec.own)
        sha.add(std::string("inline")), sha.add(spec.text);
    else if (!spec.path.empty())
        sha.add(FileContents(spec.path));
    else
        sha.add(BuiltinText(spec.name));   // (a built-in changed changes its bakes)
    for (const auto& [key, values] : spec.look.params) {
        sha.add(key);
        sha.add(values);
    }
    if (spec.look.detail)   // only when asked for: other parts' keys stay as they were
        sha.add(std::string("detail"));
    if (spec.height)
        sha.add(std::string("height"));
}

std::string KeyOf(const PatinaPartDesc& d, const std::string& meshKey, const Box& whole) {
    CheckPart(d);
    const Spec spec = ParseSpec(d.smart, d.materialDir);
    detail::ParamsOf(spec.look.material->impl(), spec.look);   // (throws for a parameter the material hasn't got)

    Sha256 sha;
    sha.add(std::string("patina part 3"));
    AddLook(sha, spec);
    sha.add(spec.texel);
    sha.add(spec.focus);
    sha.add(d.normals || spec.normals);
    if (d.mode == PATINA_INTRINSIC) {
        // the intrinsic bake: the same for every identical part (no name, turn, place, weather, focus, contacts)
        sha.add(std::string("intrinsic"));
        sha.add(d.pose.scale);
        sha.add(meshKey);
        return sha.hex();
    }
    if (d.mode == PATINA_SPLIT) {
        // the split: the intrinsic bake's inputs, and the placement as the part sees it (only what the
        // material reads: the weather turned into the part, a body-frame vector's turn, the contacts)
        sha.add(std::string("split"));
        sha.add(d.pose.scale);
        sha.add(meshKey);
        const PartFrame frame(d.pose);
        const Reads reads(*spec.look.material);
        if (reads.weather) {
            static const double kUp[9] = {0, 1, 0, 0, 1, 0, 0, 1, 0};
            const double* w = d.weathering ? d.weathering : kUp;
            for (int k = 0; k < 3; ++k) {
                for (const double v : frame.direction(w + 3 * k))
                    sha.add(v);
            }
        }
        if (reads.vector)
            for (double v : frame.turn())
                sha.add(v);
        const float slack = 0.001f;
        for (uint32_t i = 0; i < d.contactCount; ++i) {
            const PatinaContact& c = d.contacts[i];
            const Vec3 centre = ToVec(c.centre);
            if (!Meets(Grow(whole, float(c.radius) + slack), {centre, centre}))
                continue;
            for (const double v : frame.point(c.centre))
                sha.add(v);
            sha.add(c.radius), sha.add(c.strength);
        }
        return sha.hex();
    }
    sha.add(std::string(d.name ? d.name : ""));
    AddArray(sha, d.weathering, 9);
    AddArray(sha, d.focus, 3);
    AddPose(sha, d.pose);
    sha.add(meshKey);

    const float slack = 0.001f;   // for points and texels kept as floats
    for (uint32_t i = 0; i < d.contactCount; ++i) {
        const PatinaContact& c = d.contacts[i];
        const Vec3 centre = ToVec(c.centre);
        if (Meets(Grow(whole, float(c.radius) + slack), {centre, centre}))
            sha.add(c);
    }
    return sha.hex();
}

// ---- bakes ------------------------------------------------------------------

// On the graphics card, or else here. `unlaid`: the part's mesh before its layout.
Textures BakeEither(const gpu::PartInput& in, const Mesh& unlaid, const Reach& enclosed) {
    std::string why;
    if (std::optional<Textures> baked = gpu::Bake(in, why))
        return std::move(*baked);
    static detail::Mutex one;   // (a part takes every core, and a big one gigabytes)
    const detail::Locked lock(one);
    detail::StageTimer timer{in.name};
    const std::vector<Box> near = {in.near}, rays = {Grow(BoundsOf(unlaid, in.pose), in.reach)};
    PointCloud cloud(enclosed.radius);
    cloud.add(unlaid, in.pose, enclosed.spacing, in.nearSeed, &near);
    cloud.build();
    timer.lap("pointcloud");
    BakeOptions options = in.options;
    Occluders occluders;
    if (in.reach > 0) {
        occluders.add(unlaid, in.pose, &rays);
        occluders.build();
        options.occluders = &occluders;
    }
    timer.lap("occluders");
    Textures baked = patina::Bake(in.mesh, in.atlas, in.pose, in.look, cloud, in.contacts, options);
    if (baked.why.empty() && !std::strcmp(baked.by, "cpu"))
        baked.why = why;
    return baked;
}

PatinaBaked* Bake(const PatinaPartDesc& d) {
    CheckPart(d);
    const std::string name = d.name ? d.name : "";
    Spec spec = ParseSpec(d.smart, d.materialDir);
    // the seed: the name's; the intrinsic bake's its mesh and smart block's (every identical part the same)
    // (only what the key reads: the mesh, the material's name; a param tweaked doesn't redraw the pattern)
    const bool own = d.mode == PATINA_INTRINSIC || d.mode == PATINA_SPLIT;   // in its own frame
    const std::string seedOf = own ? MeshKey(d.mesh) + "|" + spec.name : name;
    spec.look.seed = static_cast<uint32_t>(NameHash(seedOf));
    if (own)
        spec.focus = false;
    const PartFrame frame(d.pose);

    const Mesh unlaid = ToMesh(d.mesh);
    Mesh part = unlaid;
    // (intrinsic: in the part's own frame, its scale kept)
    PatinaPose local{};
    local.rotation[0] = local.rotation[4] = local.rotation[8] = 1.0;
    local.scale = d.pose.scale;
    const Pose pose = ToPose(own ? local : d.pose);

    Vec3 focusPoint;
    const Vec3* focus = nullptr;
    if (d.focus && !own) {
        focusPoint = ToVec(d.focus);
        focus = &focusPoint;
    }
    Weathering weathering;
    if (d.mode == PATINA_POSED && d.weathering) {
        weathering.up = ToVec(d.weathering);
        weathering.rain = ToVec(d.weathering + 3);
        weathering.sun = ToVec(d.weathering + 6);
    } else if (d.mode == PATINA_SPLIT) {
        static const double kUp[9] = {0, 1, 0, 0, 1, 0, 0, 1, 0};
        const double* w = d.weathering ? d.weathering : kUp;
        weathering.up = ToVec(frame.direction(w).data()), weathering.rain = ToVec(frame.direction(w + 3).data());
        weathering.sun = ToVec(frame.direction(w + 6).data());
    }

    detail::StageTimer timer{name};
    const Box whole = BoundsOf(unlaid, pose);
    const Box bounds = Sampled(whole, focus);

    const Atlas atlas = LayOut(part, pose, pose.scale / float(spec.texel), {.focus = spec.focus ? focus : nullptr});
    timer.lap(std::format("layout {} tris", unlaid.indices.size() / 3));

    // The part is all that is round it: its own points say how enclosed each
    // texel is, its own triangles stop the exposure rays.
    const Reach enclosed = EnclosureReach(1 / atlas.texelsPerUnit * pose.scale);
    const std::vector<Box> near = {Grow(bounds, enclosed.radius)};
    const float reach = spec.look.material->reach();
    const std::vector<Box> clip = {bounds};
    std::vector<Contact> contacts;
    for (uint32_t i = 0; i < (d.mode == PATINA_INTRINSIC ? 0u : d.contactCount); ++i) {   // (intrinsic: none)
        const PatinaContact& c = d.contacts[i];
        const Vec3 at = ToVec(d.mode == PATINA_SPLIT ? frame.point(c.centre).data() : c.centre);
        contacts.push_back({at, float(c.radius), float(c.strength)});
    }
    BakeOptions options{.clip = &clip, .weathering = weathering,
                        .neutral = d.mode == PATINA_INTRINSIC, .split = d.mode == PATINA_SPLIT, .height = spec.height, .name = name.c_str()};
    if (own)
        std::ranges::transform(frame.turn(), options.bodyTurn.begin(), [](double v) { return float(v); });
    else
        std::copy(&pose.r[0][0], &pose.r[0][0] + 9, options.partTurn.begin());

    auto out = std::make_unique<PatinaBaked>();
    out->textures = BakeEither({.name = name.c_str(), .mesh = part, .atlas = atlas, .pose = pose, .look = spec.look, .clip = bounds, .near = near[0],
                                .nearSeed = 0x9000 ^ NameHash(seedOf), .reach = reach, .normals = d.normals || spec.normals, .contacts = contacts,
                                .options = options}, unlaid, enclosed);
    if (!(d.normals || spec.normals)) {
        out->textures.normal = {}, out->textures.variantNormal = {};
        // (a variant that differed only in its normals: none)
        if (out->textures.variantAlbedo.rgba == out->textures.albedo.rgba && out->textures.variantPbr.rgba == out->textures.pbr.rgba)
            if (out->textures.variantExtra.rgba == out->textures.extra.rgba && out->textures.variantHeight.values == out->textures.height.values)
                out->textures.variantAlbedo = {}, out->textures.variantPbr = {}, out->textures.variantExtra = {}, out->textures.variantHeight = {};
    }
    out->uvs.reserve(2 * part.vertices.size());
    for (const Vertex& v : part.vertices)
        out->uvs.push_back(v.uv[0]), out->uvs.push_back(v.uv[1]);
    out->copiedFrom = atlas.copiedFrom;
    out->indices = part.indices;
    out->mmPerTexel = 1000.0 / atlas.texelsPerUnit * pose.scale;
    return out.release();
}

void Report(char* error, uint32_t size, const char* text) {
    if (error && size > 0)
        std::snprintf(error, size, "%s", text);
}

char* Copied(const std::string& s) {
    char* out = static_cast<char*>(std::malloc(s.size() + 1));
    if (out)
        std::memcpy(out, s.c_str(), s.size() + 1);
    return out;
}

// A type of stage, as JSON.
json::Value TypeValue(const StageType& t) {
    json::Value v = json::Value::object();
    v.set("type", t.type), v.set("makes", t.makes), v.set("description", t.description);
    json::Value& list = v.set("properties", json::Value::array());
    for (const StageType::Property& p : t.properties) {
        json::Value& q = list.push(json::Value::object());
        q.set("name", p.name), q.set("kind", p.kind), q.set("description", p.description), q.set("needed", p.needed);
        if (!p.standard.empty())
            q.set("default", json::parse(p.standard));
        if (p.limited)
            q.set("least", double(std::strtod(std::format("{}", p.least).c_str(), nullptr))),
                q.set("most", double(std::strtod(std::format("{}", p.most).c_str(), nullptr)));
        if (!p.choices.empty()) {
            json::Value& c = q.set("choices", json::Value::array());
            for (const std::string& s : p.choices)
                c.push(s);
        }
    }
    return v;
}

// A text made of a material: a built-in's name, a file's, or its JSON itself.
char* OfMaterial(const char* material, const char* dir, char* error, uint32_t errorSize, std::string (*make)(const MaterialChain&)) {
    try {
        const std::string given = material ? material : "";
        const size_t first = given.find_first_not_of(" \t\r\n");
        std::string grown;
        if (first != std::string::npos && given[first] == '{')
            if (const json::Value block = json::parse(given); block.get("growths") || block.get("growth")) {
                const json::Value* m = block.get("material");   // (a smart block)
                const std::string name = m && m->type == json::Value::String ? m->s : "worn_paint";
                const std::string text = m && m->type == json::Value::Object ? json::write(*m)
                                         : !BuiltinText(name).empty()       ? BuiltinText(name)
                                                                      : FileContents((std::filesystem::path(dir ? dir : ".") / name).string());
                grown = Grown(block, text, dir);
            }
        const MaterialChain chain = !grown.empty()                                      ? MaterialChain::Parse(grown)
                                    : first != std::string::npos && given[first] == '{' ? MaterialChain::Parse(given)
                                    : !BuiltinText(given).empty()                     ? MaterialChain::Builtin(given)
                                                                  : MaterialChain::Load((std::filesystem::path(dir ? dir : ".") / given).string());
        chain.compile();   // (its expressions too)
        return Copied(make(chain));
    } catch (const std::exception& e) {
        Report(error, errorSize, e.what());
    } catch (...) {
        Report(error, errorSize, "unknown error");
    }
    return nullptr;
}

} // namespace

extern "C" {

PatinaBaked* patina_bake_repeating(const char* smart, const char* materialDir, double metres, uint32_t pixels, char* error, uint32_t errorSize) {
    try {
        Spec spec = ParseSpec(smart ? smart : "{}", materialDir);
        spec.look.seed = static_cast<uint32_t>(NameHash("tile|" + spec.name));
        auto out = std::make_unique<PatinaBaked>();
        out->textures = BakeRepeating(spec.look, float(metres), pixels, spec.normals, spec.height);
        if (!spec.normals)
            out->textures.normal = {};
        out->mmPerTexel = 1000.0 * metres / pixels;
        return out.release();
    } catch (const std::exception& e) {
        Report(error, errorSize, e.what());
    } catch (...) {
        Report(error, errorSize, "unknown error");
    }
    return nullptr;
}

int patina_repeating_key(const char* smart, const char* materialDir, double metres, uint32_t pixels, char key[65], char* error, uint32_t errorSize) {
    if (!key) {
        Report(error, errorSize, "no key");
        return 0;
    }
    try {
        const Spec spec = ParseSpec(smart ? smart : "{}", materialDir);
        detail::ParamsOf(spec.look.material->impl(), spec.look);
        Sha256 sha;
        sha.add(std::string("patina tile 1"));
        AddLook(sha, spec);
        sha.add(spec.normals);
        sha.add(metres);
        sha.add(double(pixels));
        std::strcpy(key, sha.hex().c_str());
        return 1;
    } catch (const std::exception& e) {
        Report(error, errorSize, e.what());
    } catch (...) {
        Report(error, errorSize, "unknown error");
    }
    return 0;
}

PatinaBaked* patina_bake_part(const PatinaPartDesc* part, char* error, uint32_t errorSize) {
    if (!part) {
        Report(error, errorSize, "no part");
        return nullptr;
    }
    try {
        return Bake(*part);
    } catch (const std::exception& e) {
        Report(error, errorSize, e.what());
    } catch (...) {
        Report(error, errorSize, "unknown error");
    }
    return nullptr;
}

void patina_baked_free(PatinaBaked* baked) { delete baked; }
const char* patina_baked_by(const PatinaBaked* baked) { return baked ? baked->textures.by : ""; }
const char* patina_baked_why(const PatinaBaked* baked) { return baked ? baked->textures.why.c_str() : ""; }

uint32_t patina_bakes_at_once(void) { return gpu::BakesAtOnce(); }
void patina_use_device(int use) { gpu::UseDevice(use != 0); }
void patina_card_pace(double submissionMs, double idleMs) { gpu::SetPace(submissionMs * 1e6, idleMs * 1e6); }
void patina_release_memory(void) { gpu::ReleaseMemory(); }
void patina_shutdown(void) { gpu::Close(); }

int patina_use_webgl2(PatinaGlProc proc, char* error, uint32_t errorSize) {
#ifdef PATINA_WEBGL2
    const std::string why = gl::Use(proc);
#else
    const std::string why = proc ? "built without WebGL2" : "";
#endif
    if (!why.empty())
        Report(error, errorSize, why.c_str());
    return why.empty();
}

int patina_part_key(const PatinaPartDesc* part, char key[65], char* error, uint32_t errorSize) {
    if (!part || !key) {
        Report(error, errorSize, "no part");
        return 0;
    }
    try {
        const std::string hex = Key(*part);
        std::memcpy(key, hex.c_str(), 65);
        return 1;
    } catch (const std::exception& e) {
        Report(error, errorSize, e.what());
    } catch (...) {
        Report(error, errorSize, "unknown error");
    }
    return 0;
}

int patina_mesh_summary(const PatinaMeshDesc* mesh, const PatinaPose* pose, PatinaMeshSummary* out, char* error,
                        uint32_t errorSize) {
    if (!mesh || !pose || !out) {
        Report(error, errorSize, "no mesh");
        return 0;
    }
    try {
        const std::string hex = MeshKey(*mesh);
        const Box b = BoundsOf(ToMesh(*mesh), ToPose(*pose));
        std::memcpy(out->meshKey, hex.c_str(), 65);
        out->lo[0] = b.lo.x, out->lo[1] = b.lo.y, out->lo[2] = b.lo.z;
        out->hi[0] = b.hi.x, out->hi[1] = b.hi.y, out->hi[2] = b.hi.z;
        out->pose = *pose;
        return 1;
    } catch (const std::exception& e) {
        Report(error, errorSize, e.what());
    } catch (...) {
        Report(error, errorSize, "unknown error");
    }
    return 0;
}

int patina_part_key_summarised(const PatinaPartDesc* part, const PatinaMeshSummary* summary, char key[65], char* error,
                               uint32_t errorSize) {
    if (!part || !summary || !key) {
        Report(error, errorSize, "no part");
        return 0;
    }
    if (std::memcmp(&summary->pose, &part->pose, sizeof part->pose) != 0) {
        Report(error, errorSize, "the summary is of the mesh posed elsewhere");
        return 0;
    }
    try {
        const Box whole{ToVec(summary->lo), ToVec(summary->hi)};
        const std::string hex = KeyOf(*part, std::string(summary->meshKey), whole);
        std::memcpy(key, hex.c_str(), 65);
        return 1;
    } catch (const std::exception& e) {
        Report(error, errorSize, e.what());
    } catch (...) {
        Report(error, errorSize, "unknown error");
    }
    return 0;
}

uint32_t patina_baked_vertex_count(const PatinaBaked* b) { return b ? static_cast<uint32_t>(b->uvs.size() / 2) : 0; }

const float* patina_baked_uvs(const PatinaBaked* b) { return b ? b->uvs.data() : nullptr; }

const uint32_t* patina_baked_copied_from(const PatinaBaked* b, uint32_t* count) {
    if (count)
        *count = b ? static_cast<uint32_t>(b->copiedFrom.size()) : 0;
    return b ? b->copiedFrom.data() : nullptr;
}

const uint32_t* patina_baked_indices(const PatinaBaked* b, uint32_t* count) {
    if (count)
        *count = b ? static_cast<uint32_t>(b->indices.size()) : 0;
    return b ? b->indices.data() : nullptr;
}

PatinaImage patina_baked_image(const PatinaBaked* b, int kind) {
    PatinaImage out{0, 0, nullptr};
    if (!b)
        return out;
    const Image* image = kind == PATINA_ALBEDO             ? &b->textures.albedo
                         : kind == PATINA_PBR              ? &b->textures.pbr
                         : kind == PATINA_NORMAL           ? &b->textures.normal
                         : kind == PATINA_MASKS            ? &b->textures.masks
                         : kind == PATINA_VARIANT_ALBEDO   ? &b->textures.variantAlbedo
                         : kind == PATINA_VARIANT_PBR      ? &b->textures.variantPbr
                         : kind == PATINA_VARIANT_NORMAL   ? &b->textures.variantNormal
                         : kind == PATINA_PLACEMENT_MASK   ? &b->textures.placementMask
                         : kind == PATINA_FILM             ? &b->textures.extra
                         : kind == PATINA_VARIANT_FILM     ? &b->textures.variantExtra
                                                           : nullptr;
    if (image && !image->rgba.empty())
        out = {image->width, image->height, image->rgba.data()};
    return out;
}

const uint16_t* patina_baked_height(const PatinaBaked* b, int variant, uint32_t* width, uint32_t* height, double* least, double* most) {
    const HeightImage none, &image = !b ? none : variant ? b->textures.variantHeight : b->textures.height;
    if (width)
        *width = image.width;
    if (height)
        *height = image.height;
    if (least)
        *least = image.least;
    if (most)
        *most = image.most;
    return image.values.empty() ? nullptr : image.values.data();
}

double patina_baked_mm_per_texel(const PatinaBaked* b) { return b ? b->mmPerTexel : 0; }

int patina_smart_block(const char* materialJson, char* block, uint32_t blockSize, char* material, uint32_t materialSize) {
    if (!materialJson)
        return 0;
    try {
        const json::Value m = json::parse(materialJson);
        const json::Value* b = m.type == json::Value::Object ? m.get("smart") : nullptr;
        if (!b && m.type == json::Value::Object)
            b = m.get("wear");
        if (!b || b->type != json::Value::Object)
            return 0;
        const std::string text = json::write(*b);
        const json::Value* n = b->get("material");
        const std::string name = n && n->type == json::Value::String   ? n->s
                                 : n && n->type == json::Value::Object ? InlineName(*n)
                                                                       : "worn_paint";
        if (!block || text.size() + 1 > blockSize || !material || name.size() + 1 > materialSize)
            return 0;
        std::memcpy(block, text.c_str(), text.size() + 1);
        std::memcpy(material, name.c_str(), name.size() + 1);
        return 1;
    } catch (...) {
        return 0;
    }
}

int patina_flat_look(const char* smart, const char* materialDir, double rgb[3], double* roughness, double* metalness) {
    if (!smart)
        return 0;
    try {
        const Spec spec = ParseSpec(smart, materialDir);
        auto value = [&](const Material::Param& p) {
            const auto it = spec.look.params.find(p.name);
            return it != spec.look.params.end() && it->second.size() == p.value.size() ? it->second : p.value;
        };
        double rgbOut[3] = {0.5, 0.5, 0.5}, rough = 0.5, metal = 0;
        bool colour = false;
        for (const Material::Param& p : spec.look.material->params()) {
            const std::vector<double> v = value(p);
            if (!colour && v.size() == 3) {
                rgbOut[0] = v[0], rgbOut[1] = v[1], rgbOut[2] = v[2];
                metal = p.name == "metal" ? 1 : 0;
                colour = true;
            } else if (p.name == "roughness" && v.size() == 1) {
                rough = v[0];
            }
        }
        if (rgb)
            rgb[0] = rgbOut[0], rgb[1] = rgbOut[1], rgb[2] = rgbOut[2];
        if (roughness)
            *roughness = rough;
        if (metalness)
            *metalness = metal;
        return 1;
    } catch (...) {
        return 0;
    }
}

int patina_film_look(const char* smart, const char* materialDir, PatinaFilmLook* out) {
    if (!smart || !out)
        return 0;
    try {
        const FilmLook f = GetFilmLook(ParseSpec(smart, materialDir).look);
        *out = {f.index, f.least, f.most};
        return f.on;
    } catch (...) {
        return 0;
    }
}

int patina_growth_look(const char* smart, const char* materialDir, PatinaGrowthLook* out) {
    if (!smart || !out)
        return 0;
    try {
        if (!json::parse(smart).get("growth"))
            return 0;
        const Spec spec = ParseSpec(smart, materialDir);
        *out = {spec.growth.amount, spec.growth.soft, spec.growth.thickest};
        return 1;
    } catch (...) {
        return 0;
    }
}

char* patina_subflows(const char* material, char* error, uint32_t errorSize) {
    try {
        MaterialChain own;
        if (material && *material)
            own = MaterialChain::Parse(material);
        json::Value out = json::Value::object();
        json::Value& conditions = out.set("conditions", json::Value::array());
        for (const Condition& c : Conditions()) {
            json::Value& v = conditions.push(json::Value::object());
            v.set("name", c.name), v.set("description", c.description), v.set("default", c.standard), v.set("least", c.least), v.set("most", c.most);
        }
        json::Value& list = out.set("subflows", json::Value::array());
        for (const SubflowType& f : SubflowTypes(&own)) {
            json::Value& v = list.push(TypeValue(f.type));
            json::Value& outputs = v.set("outputs", json::Value::array());
            for (const std::string& o : f.outputs)
                outputs.push(o);
            v.set("growth", f.growth), v.set("builtin", f.builtin), v.set("definition", json::parse(f.definition));
        }
        return Copied(json::write(out));
    } catch (const std::exception& e) {
        Report(error, errorSize, e.what());
        return nullptr;
    }
}

const char* patina_catalogue(void) { return detail::kCatalogue; }
uint32_t patina_builtin_count(void) { return static_cast<uint32_t>(Material::Builtins().size()); }

const char* patina_builtin_name(uint32_t index) {
    static const std::vector<std::string> names = Material::Builtins();
    return index < names.size() ? names[index].c_str() : nullptr;
}

int patina_mask_look(const char* smart, const char* materialDir, PatinaMaskLook* out) {
    if (!smart || !out)
        return 0;
    try {
        const Spec spec = ParseSpec(smart, materialDir);
        const MaskLook k = GetMaskLook(spec.look);
        if (!k.on)
            return 0;
        *out = {};
        for (int i = 0; i < 3; ++i)
            out->albedo[i] = k.albedo[i], out->weight[i] = k.weight[i];
        out->roughness = k.roughness;
        out->metalness = k.metalness;
        out->noiseMax = k.noiseMax;
        return 1;
    } catch (...) {
    }
    return 0;
}

int patina_detail_look(const char* smart, const char* materialDir, PatinaDetailLook* out) {
    if (!smart || !out)
        return 0;
    try {
        const Spec spec = ParseSpec(smart, materialDir);
        if (!spec.look.detail)
            return 0;
        const DetailLook d = GetDetailLook(spec.look);
        if (d.fine.on) {
            *out = {};
            out->fine = 1;
            for (int i = 0; i < 3; ++i)
                out->fineBrush[i] = d.fine.brush[i];
            for (int i = 0; i < 2; ++i) {
                out->fineGrain[i] = d.fine.grain[i];
                out->fineRoughness[i] = d.fine.roughness[i];
                out->fineAlbedo[i] = d.fine.albedo[i];
            }
            for (int i = 0; i < 5; ++i)
                out->fineScratches[i] = d.fine.scratches[i];
            for (int i = 0; i < 4; ++i)
                out->fineScratch[i] = d.fine.scratch[i];
            out->fineAnisotropy = d.fine.anisotropy;
            out->fineScratchFilm = d.fine.scratchFilm;
            return 1;
        }
        if (d.layers.empty() || d.layers.size() > 2)
            return 0;
        *out = {};
        out->layerCount = static_cast<uint32_t>(d.layers.size());
        for (size_t k = 0; k < d.layers.size(); ++k) {
            for (int i = 0; i < 3; ++i)
                out->albedo[k][i] = d.layers[k].albedo[i];
            out->roughness[k] = d.layers[k].roughness;
            out->metalness[k] = d.layers[k].metalness;
            out->film[k] = d.layers[k].film;
            out->filmThickness[k] = d.layers[k].filmThickness;
        }
        out->noiseCount = static_cast<uint32_t>(std::min<size_t>(d.noise.size(), 4));
        for (uint32_t g = 0; g < out->noiseCount; ++g)
            for (int i = 0; i < 3; ++i)
                out->noise[g][i] = d.noise[g][i];
        return 1;
    } catch (...) {
        return 0;
    }
}

uint8_t* patina_detail_noise(const PatinaDetailLook* look, uint32_t size, double tile) {
    if (!look || (look->noiseCount == 0 && !look->fine) || size == 0 || size > 8192 || !(tile > 0))
        return nullptr;
    try {
        DetailLook d;
        if (look->fine) {
            d.fine.on = true;
            for (int i = 0; i < 3; ++i)
                d.fine.brush[i] = look->fineBrush[i];
            for (int i = 0; i < 2; ++i)
                d.fine.grain[i] = look->fineGrain[i];
            for (int i = 0; i < 5; ++i)
                d.fine.scratches[i] = look->fineScratches[i];
            const Image image = FineDetail(d, size, tile);
            auto* out = static_cast<uint8_t*>(std::malloc(image.rgba.size()));
            if (out)
                std::memcpy(out, image.rgba.data(), image.rgba.size());
            return out;
        }
        for (uint32_t g = 0; g < look->noiseCount && g < 4; ++g)
            d.noise.push_back({look->noise[g][0], look->noise[g][1], look->noise[g][2]});
        const Image image = DetailNoise(d, size, tile);
        if (image.rgba.size() != size_t(size) * size * 4)
            return nullptr;
        auto* out = static_cast<uint8_t*>(std::malloc(image.rgba.size()));
        if (out)
            std::memcpy(out, image.rgba.data(), image.rgba.size());
        return out;
    } catch (...) {
        return nullptr;
    }
}

void patina_free(void* p) { std::free(p); }

char* patina_stage_types(void) {
    try {
        json::Value out = json::Value::array();
        for (const StageType& t : StageTypes())
            out.push(TypeValue(t));
        return Copied(json::write(out));
    } catch (...) {
        return nullptr;
    }
}
char* patina_material_stages(const char* material, const char* materialDir, char* error, uint32_t errorSize) {
    return OfMaterial(material, materialDir, error, errorSize, [](const MaterialChain& c) { return c.json(); });
}
char* patina_material_graph(const char* material, const char* materialDir, char* error, uint32_t errorSize) {
    return OfMaterial(material, materialDir, error, errorSize, [](const MaterialChain& c) { return c.graph().json(); });
}

} // extern "C"

// (repeating.cpp's bake)
Textures patina::BakeAnywhere(const Mesh& mesh, const Atlas& atlas, const Look& look, const BakeOptions& options, bool normals) {
    const Pose pose;
    const Box bounds = BoundsOf(mesh, pose);
    const std::vector<Box> clip = {bounds};
    const Reach enclosed = EnclosureReach(1 / atlas.texelsPerUnit);
    BakeOptions with = options;
    with.clip = &clip;
    return BakeEither({.name = options.name, .mesh = mesh, .atlas = atlas, .pose = pose, .look = look, .clip = bounds, .near = Grow(bounds, enclosed.radius),
                       .nearSeed = 0x9000, .reach = look.material->reach(), .normals = normals, .contacts = {}, .options = with}, mesh, enclosed);
}
