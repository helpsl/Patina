#include "part_key.hpp"

#include "bake_inputs.hpp"
#include "generators.hpp"
#include "material_impl.hpp"
#include "sha256.hpp"

namespace patina::detail {

namespace {

// Part of every key: bump it when a bake gives something else from the same input, so that all are baked again. Not a
// hash of the code: a key must be the same on every platform and build.
// 2: a random stream for each scratch, fleck and drop; built-in materials' text in keys; the wear split's placement rule.
// 3: the wear split in every bake.
// 4: surface sums a bucket of texels at a time in float, each point counted once.
// 5: all in float with the shaders' own text: the same bytes on the CPU and Vulkan.
// 6: scratches and flecks cover texels by exact area, scratches with a width in metres; specks finer than a texel spread.
constexpr const char* kBakeVersion = "patina bake 6";

template <class T>
void AddArray(Sha256& sha, const T* data, size_t count) {
    sha.add(data != nullptr);
    if (data)
        sha.add(data, count * sizeof(T));
}

void AddPose(Sha256& sha, const PatinaPose& pose) {
    sha.add(pose.rotation);
    sha.add(pose.scale);
    sha.add(pose.translation);
}

// The bake's version, the material and what the smart block says of it. What was added to blocks later is hashed only where
// it is used, so that other keys stay as they were. Throws for a parameter the material hasn't got.
void AddLook(Sha256& sha, const SmartBlock& smart) {
    ParamsOf(smart.look.material->impl(), smart.look);
    sha.add(std::string(kBakeVersion));
    sha.add(smart.materialName);
    if (!smart.grownText.empty()) {
        sha.add(std::string("growths"));
        sha.add(smart.grownText);
    } else {
        if (!smart.inlineText.empty())
            sha.add(std::string("inline"));
        sha.add(smart.writtenText());
    }
    for (const auto& [key, values] : smart.look.params) {
        sha.add(key);
        sha.add(values);
    }
    for (const auto& [name, image] : smart.look.images) {
        sha.add(std::string("image"));
        sha.add(name);
        sha.add(image.width);
        sha.add(image.height);
        AddArray(sha, image.rgba.data(), image.rgba.size());
    }
    if (smart.look.detail)
        sha.add(std::string("detail"));
    if (smart.height)
        sha.add(std::string("height"));
    if (smart.look.transmission)
        sha.add(std::string("transmission"));
}

// A blur's own version, where it is wider than 12 texels (the others give what they always did).
// 2: from a point for each square of texels (blur_points.glsl).
void AddWideBlurs(Sha256& sha, const Material& material, float texel, const BakeOptions::Tile& tile) {
    for (const auto& g : material.impl().generators)
        if (g.type == GeneratorType::Blur && SquaresOf(BlurRadius(g.radius, texel), texel, tile).side > 1) {
            sha.add(std::string("wide blur 2"));
            return;
        }
}

// What a material's generators read of where the part is.
struct PlacementReads {
    bool weather = false;      // up, rain or sun
    bool bodyVector = false;   // a direction in the body's frame
    explicit PlacementReads(const Material& material) {
        for (const auto& g : material.impl().generators) {
            weather = weather || g.direction == "up" || g.direction == "rain" || g.direction == "sun" ||
                      (g.type == GeneratorType::Flow && g.direction.empty());
            bodyVector = bodyVector || (g.direction == "vector" && !g.partFrame);
        }
    }
};

bool ReachesPart(const PatinaContact& contact, const Box& posedBounds) {
    const float slack = 0.001f;   // for points and texels kept as floats
    const Box reach = Grow(posedBounds, float(contact.radius) + slack);
    const Vec3 c = ToVec(contact.centre);
    return !(reach.hi.x < c.x || reach.lo.x > c.x || reach.hi.y < c.y || reach.lo.y > c.y || reach.hi.z < c.z || reach.lo.z > c.z);
}

// The placement as the part sees it, as far as its material reads it.
void AddPlacementInPart(Sha256& sha, const PatinaPartDesc& part, const Material& material, const Box& posedBounds) {
    const PartFrame frame(part.pose);
    const PlacementReads reads(material);
    if (reads.weather)
        for (int k = 0; k < 3; ++k)
            for (const double v : frame.direction(WeatherDirections(part) + 3 * k))
                sha.add(v);
    if (reads.bodyVector)
        for (const double v : frame.turn())
            sha.add(v);
    for (uint32_t i = 0; i < part.contactCount; ++i) {
        const PatinaContact& contact = part.contacts[i];
        if (!ReachesPart(contact, posedBounds))
            continue;
        for (const double v : frame.point(contact.centre))
            sha.add(v);
        sha.add(contact.radius);
        sha.add(contact.strength);
    }
}

} // namespace

// FNV-1a, but its start lacks a digit of the usual one (14695981039346656037): to correct it would change every seed.
uint64_t NameHash(const std::string& name) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : name)
        h = (h ^ c) * 1099511628211ull;
    return h;
}

std::string MeshKey(const PatinaMeshDesc& mesh) {
    Sha256 sha;
    sha.add(mesh.vertexCount);
    AddArray(sha, mesh.positions, 3 * size_t(mesh.vertexCount));
    AddArray(sha, mesh.normals, 3 * size_t(mesh.vertexCount));
    AddArray(sha, mesh.uvs, 2 * size_t(mesh.vertexCount));
    sha.add(mesh.indexCount);
    AddArray(sha, mesh.indices, mesh.indexCount);
    sha.add(mesh.faceCount);
    AddArray(sha, mesh.faces, 2 * size_t(mesh.faceCount));
    return sha.hex();
}

std::string PartKey(const PatinaPartDesc& part) {
    return PartKeyWith(part, MeshKey(part.mesh), BoundsOf(ToMesh(part.mesh), ToPose(part.pose)));
}

std::string PartKeyWith(const PatinaPartDesc& part, const std::string& meshKey, const Box& posedBounds) {
    CheckPart(part);
    const SmartBlock smart = SmartBlockOf(part);

    Sha256 sha;
    sha.add(std::string("patina part 4"));
    AddLook(sha, smart);
    AddWideBlurs(sha, *smart.look.material, float(smart.texel), {});
    sha.add(smart.texel);
    sha.add(smart.focus);
    sha.add(part.normals || smart.normals);
    if (part.mode == PATINA_INTRINSIC) {
        // (no name, turn, place, weather, focus or contacts: the same for every identical part)
        sha.add(std::string("intrinsic"));
        sha.add(part.pose.scale);
        sha.add(meshKey);
    } else if (part.mode == PATINA_SPLIT) {
        sha.add(std::string("split"));
        sha.add(part.pose.scale);
        sha.add(meshKey);
        AddPlacementInPart(sha, part, *smart.look.material, posedBounds);
    } else {
        sha.add(std::string(part.name ? part.name : ""));
        AddArray(sha, part.weathering, 9);
        AddArray(sha, part.focus, 3);
        AddPose(sha, part.pose);
        sha.add(meshKey);
        for (uint32_t i = 0; i < part.contactCount; ++i)
            if (ReachesPart(part.contacts[i], posedBounds))
                sha.add(part.contacts[i]);
    }
    return sha.hex();
}

std::string RepeatingKey(const SmartBlock& smart, const PatinaTileDesc& tile, const RepeatingTile& square) {
    Sha256 sha;
    sha.add(std::string("patina tile 1"));
    AddLook(sha, smart);
    AddWideBlurs(sha, *smart.look.material, float(tile.metres / tile.pixels), {.metres = float(tile.metres), .pixels = tile.pixels});
    sha.add(smart.normals);
    sha.add(tile.metres);
    sha.add(double(tile.pixels));
    if (square.facing != TileFacing::Y)
        sha.add(std::string(square.facing == TileFacing::X ? "facing x" : "facing z"));
    if (square.up && PlacementReads(*smart.look.material).weather)
        for (const float v : {square.up->x, square.up->y, square.up->z})
            sha.add(double(v));
    return sha.hex();
}

} // namespace patina::detail
