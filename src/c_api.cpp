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
#include "material_impl.hpp"
#include "part_desc.hpp"
#include "part_key.hpp"
#include "smart_block.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace patina;
using detail::Box, detail::PartFrame, detail::SmartBlock;
using detail::BoundsOf, detail::Grow, detail::ParseSmartBlock, detail::SmartBlockOf, detail::ToMesh, detail::ToPose, detail::ToVec;

struct PatinaBaked {
    std::vector<float> uvs;
    std::vector<uint32_t> copiedFrom, indices;
    Textures textures;
    double mmPerTexel = 0;
};

namespace {

// ---- bakes ------------------------------------------------------------------

// Of the points that say how enclosed a texel is.
constexpr uint64_t kNearSeed = 0x9000;

// `unlaid`: the part's mesh before its layout.
Textures BakeOnCardOrCpu(const gpu::PartInput& in, const Mesh& unlaid, const Reach& enclosed) {
    std::string whyNotOnCard;
    if (std::optional<Textures> baked = gpu::Bake(in, whyNotOnCard))
        return std::move(*baked);
    static detail::Mutex oneAtATime;   // (a part takes every core, and a big one gigabytes)
    const detail::Locked lock(oneAtATime);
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
    if (baked.fallbackReason.empty() && !std::strcmp(baked.backend, "cpu"))
        baked.fallbackReason = whyNotOnCard;
    return baked;
}

// Where a part's surface is sampled: all of it, or round the focus if it is big.
Box SampledBounds(const Box& whole, const Vec3* focus) {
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

// In the frame the part is baked in.
Weathering WeatheringOf(const PatinaPartDesc& part, const PartFrame& frame) {
    const double* directions = detail::WeatherDirections(part);
    if (part.mode == PATINA_POSED)
        return {.up = ToVec(directions), .rain = ToVec(directions + 3), .sun = ToVec(directions + 6)};
    if (part.mode == PATINA_SPLIT)
        return {.up = ToVec(frame.direction(directions).data()), .rain = ToVec(frame.direction(directions + 3).data()),
                .sun = ToVec(frame.direction(directions + 6).data())};
    return {};
}

// In the frame the part is baked in.
std::vector<Contact> ContactsOf(const PatinaPartDesc& part, const PartFrame& frame) {
    std::vector<Contact> contacts;
    if (part.mode == PATINA_INTRINSIC)
        return contacts;
    for (uint32_t i = 0; i < part.contactCount; ++i) {
        const PatinaContact& c = part.contacts[i];
        const Vec3 centre = ToVec(part.mode == PATINA_SPLIT ? frame.point(c.centre).data() : c.centre);
        contacts.push_back({centre, float(c.radius), float(c.strength)});
    }
    return contacts;
}

// The variant goes too, if only its normals differed.
void DropNormals(Textures& t) {
    t.normal = {}, t.variantNormal = {};
    if (t.variantAlbedo.rgba == t.albedo.rgba && t.variantPbr.rgba == t.pbr.rgba && t.variantFilmOrGrowth.rgba == t.filmOrGrowth.rgba &&
        t.variantTransmission.rgba == t.transmission.rgba &&
        t.variantHeight.values == t.height.values)
        t.variantAlbedo = {}, t.variantPbr = {}, t.variantFilmOrGrowth = {}, t.variantTransmission = {}, t.variantHeight = {};
}

PatinaBaked* BakePart(const PatinaPartDesc& part) {
    detail::CheckPart(part);
    const std::string name = part.name ? part.name : "";
    SmartBlock smart = SmartBlockOf(part);
    const bool normals = part.normals || smart.normals;
    // Baked in its own frame, only its scale kept, and with a seed of its mesh and material, not its name: identical parts
    // come out the same. (Not of the parameters: changing one doesn't redraw the pattern.)
    const bool inOwnFrame = part.mode == PATINA_INTRINSIC || part.mode == PATINA_SPLIT;
    const uint64_t seed = detail::NameHash(inOwnFrame ? detail::MeshKey(part.mesh) + "|" + smart.materialName : name);
    smart.look.seed = static_cast<uint32_t>(seed);
    const PartFrame frame(part.pose);
    PatinaPose unmoved{};
    unmoved.rotation[0] = unmoved.rotation[4] = unmoved.rotation[8] = 1.0;
    unmoved.scale = part.pose.scale;
    const Pose pose = ToPose(inOwnFrame ? unmoved : part.pose);

    std::optional<Vec3> focusPoint;
    if (part.focus && !inOwnFrame)
        focusPoint = ToVec(part.focus);
    const Vec3* focus = focusPoint ? &*focusPoint : nullptr;

    const Mesh unlaid = ToMesh(part.mesh);
    Mesh laidOut = unlaid;
    detail::StageTimer timer{name};
    const Box bounds = SampledBounds(BoundsOf(unlaid, pose), focus);
    const Atlas atlas = LayOut(laidOut, pose, pose.scale / float(smart.texel), {.focus = smart.focus ? focus : nullptr});
    timer.lap(std::format("layout {} tris", unlaid.indices.size() / 3));

    // The part is all that is round it: its own points say how enclosed each
    // texel is, its own triangles stop the exposure rays.
    const Reach enclosed = EnclosureReach(1 / atlas.texelsPerUnit * pose.scale);
    const Box near = Grow(bounds, enclosed.radius);
    const std::vector<Box> clip = {bounds};
    const std::vector<Contact> contacts = ContactsOf(part, frame);
    BakeOptions options{.clip = &clip, .weathering = WeatheringOf(part, frame),
                        .intrinsic = part.mode == PATINA_INTRINSIC, .split = part.mode == PATINA_SPLIT, .height = smart.height, .name = name.c_str()};
    if (inOwnFrame)
        std::ranges::transform(frame.turn(), options.bodyTurn.begin(), [](double v) { return float(v); });
    else
        std::copy(&pose.r[0][0], &pose.r[0][0] + 9, options.partTurn.begin());

    auto out = std::make_unique<PatinaBaked>();
    out->textures = BakeOnCardOrCpu({.name = name.c_str(), .mesh = laidOut, .atlas = atlas, .pose = pose, .look = smart.look, .clip = bounds, .near = near,
                                     .nearSeed = kNearSeed ^ seed, .reach = smart.look.material->reach(), .normals = normals, .contacts = contacts,
                                     .options = options}, unlaid, enclosed);
    if (!normals)
        DropNormals(out->textures);
    out->uvs.reserve(2 * laidOut.vertices.size());
    for (const Vertex& v : laidOut.vertices)
        out->uvs.push_back(v.uv[0]), out->uvs.push_back(v.uv[1]);
    out->copiedFrom = atlas.copiedFrom;
    out->indices = laidOut.indices;
    out->mmPerTexel = 1000.0 / atlas.texelsPerUnit * pose.scale;
    return out.release();
}

// ---- for the C functions ----------------------------------------------------

void Report(char* error, uint32_t size, const char* text) {
    if (error && size > 0)
        std::snprintf(error, size, "%s", text);
}

// What `body` returns; if it throws, 0 or null, with the reason in `error` (if given).
template <class Body>
auto Guarded(char* error, uint32_t errorSize, Body&& body) -> decltype(body()) {
    try {
        return body();
    } catch (const std::exception& e) {
        Report(error, errorSize, e.what());
    } catch (...) {
        Report(error, errorSize, "unknown error");
    }
    return {};
}
template <class Body>
auto Guarded(Body&& body) { return Guarded(nullptr, 0, body); }

// For the host to free (patina_free).
char* Copied(const std::string& s) {
    char* out = static_cast<char*>(std::malloc(s.size() + 1));
    if (out)
        std::memcpy(out, s.c_str(), s.size() + 1);
    return out;
}
uint8_t* Copied(const std::vector<uint8_t>& bytes) {
    auto* out = static_cast<uint8_t*>(std::malloc(bytes.size()));
    if (out)
        std::memcpy(out, bytes.data(), bytes.size());
    return out;
}

RepeatingTile RepeatingTileOf(const PatinaTileDesc* tile) {
    if (!tile)
        throw std::runtime_error("no tile");
    if (tile->facing < PATINA_FACING_X || tile->facing > PATINA_FACING_Z)
        throw std::runtime_error("a tile faces PATINA_FACING_X, _Y or _Z");
    RepeatingTile out{.metres = float(tile->metres), .pixels = tile->pixels, .facing = static_cast<TileFacing>(tile->facing), .up = {}};
    if (const double* up = tile->up) {
        const double length = std::hypot(up[0], up[1], up[2]);
        if (!(length > 0) || !std::isfinite(length))
            throw std::runtime_error("a tile's up that is no direction");
        out.up = Vec3{float(up[0] / length), float(up[1] / length), float(up[2] / length)};
    }
    return out;
}

void CopyKey(char* to, const std::string& hex) { std::memcpy(to, hex.c_str(), 65); }

json::Value StageTypeJson(const StageType& t) {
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

// `material`: as ParseMaterialChain takes it.
char* DescribeMaterial(const char* material, const char* materialDir, char* error, uint32_t errorSize, std::string (*describe)(const MaterialChain&)) {
    return Guarded(error, errorSize, [&] {
        const MaterialChain chain = detail::ParseMaterialChain(material ? material : "", materialDir);
        chain.compile();   // (for the mistakes in its expressions)
        return Copied(describe(chain));
    });
}

} // namespace

extern "C" {

PatinaBaked* patina_bake_repeating(const PatinaTileDesc* tile, char* error, uint32_t errorSize) {
    return Guarded(error, errorSize, [&] {
        const RepeatingTile square = RepeatingTileOf(tile);
        SmartBlock block = SmartBlockOf(*tile);
        block.look.seed = static_cast<uint32_t>(detail::NameHash("tile|" + block.materialName));
        auto out = std::make_unique<PatinaBaked>();
        out->textures = BakeRepeating(block.look, square, block.normals, block.height);
        if (!block.normals)
            out->textures.normal = {};
        out->mmPerTexel = 1000.0 * tile->metres / tile->pixels;
        return out.release();
    });
}

int patina_repeating_key(const PatinaTileDesc* tile, char key[65], char* error, uint32_t errorSize) {
    if (!key) {
        Report(error, errorSize, "no key");
        return 0;
    }
    return Guarded(error, errorSize, [&] {
        const RepeatingTile square = RepeatingTileOf(tile);
        const SmartBlock block = SmartBlockOf(*tile);
        CopyKey(key, detail::RepeatingKey(block, *tile, square));
        return 1;
    });
}

PatinaBaked* patina_bake_part(const PatinaPartDesc* part, char* error, uint32_t errorSize) {
    if (!part) {
        Report(error, errorSize, "no part");
        return nullptr;
    }
    return Guarded(error, errorSize, [&] { return BakePart(*part); });
}

void patina_baked_free(PatinaBaked* baked) { delete baked; }
const char* patina_baked_backend(const PatinaBaked* baked) { return baked ? baked->textures.backend : ""; }
const char* patina_baked_fallback_reason(const PatinaBaked* baked) { return baked ? baked->textures.fallbackReason.c_str() : ""; }

uint32_t patina_bakes_at_once(void) { return gpu::BakesAtOnce(); }
void patina_use_device(int use) { gpu::UseDevice(use != 0); }
void patina_set_gpu_pace(double submissionMs, double idleMs) { gpu::SetPace(submissionMs * 1e6, idleMs * 1e6); }
void patina_set_gpu_memory(uint32_t megabytes) { gpu::SetMostMemory(uint64_t(megabytes) << 20); }
double patina_longest_gpu_submission(int restart) { return gpu::LongestSubmission(restart != 0) * 1e-6; }
void patina_release_memory(void) {
    gpu::ReleaseMemory();
#ifdef PATINA_WEBGL2
    gl::ReleaseMemory();
#endif
}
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
    return Guarded(error, errorSize, [&] {
        CopyKey(key, detail::PartKey(*part));
        return 1;
    });
}

int patina_mesh_summary(const PatinaMeshDesc* mesh, const PatinaPose* pose, PatinaMeshSummary* out, char* error,
                        uint32_t errorSize) {
    if (!mesh || !pose || !out) {
        Report(error, errorSize, "no mesh");
        return 0;
    }
    return Guarded(error, errorSize, [&] {
        const Box b = BoundsOf(ToMesh(*mesh), ToPose(*pose));
        CopyKey(out->meshKey, detail::MeshKey(*mesh));
        out->lo[0] = b.lo.x, out->lo[1] = b.lo.y, out->lo[2] = b.lo.z;
        out->hi[0] = b.hi.x, out->hi[1] = b.hi.y, out->hi[2] = b.hi.z;
        out->pose = *pose;
        return 1;
    });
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
    return Guarded(error, errorSize, [&] {
        const Box posedBounds{ToVec(summary->lo), ToVec(summary->hi)};
        CopyKey(key, detail::PartKeyWith(*part, summary->meshKey, posedBounds));
        return 1;
    });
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
                         : kind == PATINA_FILM             ? &b->textures.filmOrGrowth
                         : kind == PATINA_VARIANT_FILM     ? &b->textures.variantFilmOrGrowth
                         : kind == PATINA_TRANSMISSION     ? &b->textures.transmission
                         : kind == PATINA_VARIANT_TRANSMISSION ? &b->textures.variantTransmission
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
    return Guarded([&] {
        const json::Value m = json::parse(materialJson);
        const json::Value* b = m.type == json::Value::Object ? m.get("smart") : nullptr;
        if (!b && m.type == json::Value::Object)
            b = m.get("wear");
        if (!b || b->type != json::Value::Object)
            return 0;
        const std::string text = json::write(*b);
        const std::string name = detail::MaterialNameOf(*b);
        if (!block || text.size() + 1 > blockSize || !material || name.size() + 1 > materialSize)
            return 0;
        std::memcpy(block, text.c_str(), text.size() + 1);
        std::memcpy(material, name.c_str(), name.size() + 1);
        return 1;
    });
}

int patina_flat_look(const char* smart, const char* materialDir, double rgb[3], double* roughness, double* metalness) {
    if (!smart)
        return 0;
    return Guarded([&] {
        const SmartBlock block = ParseSmartBlock(smart, materialDir);
        auto value = [&](const Material::Param& p) {
            const auto it = block.look.params.find(p.name);
            return it != block.look.params.end() && it->second.size() == p.value.size() ? it->second : p.value;
        };
        double rgbOut[3] = {0.5, 0.5, 0.5}, rough = 0.5, metal = 0;
        bool colour = false;
        for (const Material::Param& p : block.look.material->params()) {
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
    });
}

int patina_film_look(const char* smart, const char* materialDir, PatinaFilmLook* out) {
    if (!smart || !out)
        return 0;
    return Guarded([&] {
        const FilmLook f = GetFilmLook(ParseSmartBlock(smart, materialDir).look);
        *out = {f.index, f.least, f.most};
        return int(f.on);
    });
}

int patina_growth_look(const char* smart, const char* materialDir, PatinaGrowthLook* out) {
    if (!smart || !out)
        return 0;
    return Guarded([&] {
        if (!json::parse(smart).get("growth"))
            return 0;
        const SmartBlock block = ParseSmartBlock(smart, materialDir);
        *out = {block.growthLook.amount, block.growthLook.soft, block.growthLook.thickest};
        return 1;
    });
}

char* patina_subflows(const char* material, char* error, uint32_t errorSize) {
    return Guarded(error, errorSize, [&] {
        MaterialChain own;
        if (material && *material)
            own = detail::ParseWithAllOfLibrary(material);
        json::Value out = json::Value::object();
        json::Value& conditions = out.set("conditions", json::Value::array());
        for (const Condition& c : Conditions()) {
            json::Value& v = conditions.push(json::Value::object());
            v.set("name", c.name), v.set("description", c.description), v.set("default", c.standard), v.set("least", c.least), v.set("most", c.most);
        }
        json::Value& list = out.set("subflows", json::Value::array());
        for (const SubflowType& f : SubflowTypes(&own)) {
            json::Value& v = list.push(StageTypeJson(f.type));
            json::Value& outputs = v.set("outputs", json::Value::array());
            for (const std::string& o : f.outputs)
                outputs.push(o);
            v.set("growth", f.growth), v.set("builtin", f.builtin), v.set("material", f.material), v.set("definition", json::parse(f.definition));
        }
        return Copied(json::write(out));
    });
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
    return Guarded([&] {
        const SmartBlock block = ParseSmartBlock(smart, materialDir);
        const MaskLook k = GetMaskLook(block.look);
        if (!k.on)
            return 0;
        *out = {};
        for (int i = 0; i < 3; ++i)
            out->albedo[i] = k.albedo[i], out->weight[i] = k.weight[i];
        out->roughness = k.roughness;
        out->metalness = k.metalness;
        out->noiseMax = k.noiseMax;
        return 1;
    });
}

int patina_detail_look(const char* smart, const char* materialDir, PatinaDetailLook* out) {
    if (!smart || !out)
        return 0;
    return Guarded([&] {
        const SmartBlock block = ParseSmartBlock(smart, materialDir);
        if (!block.look.detail)
            return 0;
        const DetailLook d = GetDetailLook(block.look);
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
            out->fineScratchTransmission = d.fine.scratchTransmission, out->fineScratchHaze = d.fine.scratchHaze;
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
    });
}

uint8_t* patina_detail_noise(const PatinaDetailLook* look, uint32_t size, double tile) {
    if (!look || (look->noiseCount == 0 && !look->fine) || size == 0 || size > 8192 || !(tile > 0))
        return nullptr;
    return Guarded([&]() -> uint8_t* {
        DetailLook d;
        if (look->fine) {
            d.fine.on = true;
            for (int i = 0; i < 3; ++i)
                d.fine.brush[i] = look->fineBrush[i];
            for (int i = 0; i < 2; ++i)
                d.fine.grain[i] = look->fineGrain[i];
            for (int i = 0; i < 5; ++i)
                d.fine.scratches[i] = look->fineScratches[i];
            return Copied(FineDetail(d, size, tile).rgba);
        }
        for (uint32_t g = 0; g < look->noiseCount && g < 4; ++g)
            d.noise.push_back({look->noise[g][0], look->noise[g][1], look->noise[g][2]});
        const Image image = DetailNoise(d, size, tile);
        if (image.rgba.size() != size_t(size) * size * 4)
            return nullptr;
        return Copied(image.rgba);
    });
}

void patina_free(void* p) { std::free(p); }

char* patina_stage_types(void) {
    return Guarded([&] {
        json::Value out = json::Value::array();
        for (const StageType& t : StageTypes())
            out.push(StageTypeJson(t));
        return Copied(json::write(out));
    });
}
char* patina_material_stages(const char* material, const char* materialDir, char* error, uint32_t errorSize) {
    return DescribeMaterial(material, materialDir, error, errorSize, [](const MaterialChain& c) { return c.json(); });
}
char* patina_material_graph(const char* material, const char* materialDir, char* error, uint32_t errorSize) {
    return DescribeMaterial(material, materialDir, error, errorSize, [](const MaterialChain& c) { return c.graph().json(); });
}

} // extern "C"

Textures patina::detail::BakeLaidOut(const Mesh& mesh, const Atlas& atlas, const Look& look, const BakeOptions& options, bool normals) {
    const Pose pose;
    const Box bounds = BoundsOf(mesh, pose);
    const std::vector<Box> clip = {bounds};
    const Reach enclosed = EnclosureReach(1 / atlas.texelsPerUnit);
    BakeOptions with = options;
    with.clip = &clip;
    return BakeOnCardOrCpu({.name = options.name, .mesh = mesh, .atlas = atlas, .pose = pose, .look = look, .clip = bounds, .near = Grow(bounds, enclosed.radius),
                            .nearSeed = kNearSeed, .reach = look.material->reach(), .normals = normals, .contacts = {}, .options = with}, mesh, enclosed);
}
