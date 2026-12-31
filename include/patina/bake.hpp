#pragma once

// A part's textures, baked the way a texturing tool bakes them: every face of
// the part gets its own patch of one texture (atlas.hpp), each texel is traced
// back to where it lies on the solid, and what the surface is like there --
// how convex it is round it, how enclosed by the part and its neighbours, how
// near the places hands rest -- drives a smart material (material.hpp). The
// result is an albedo and a metal-rough texture a renderer samples like any
// other.

#include "atlas.hpp"
#include "material.hpp"
#include "mesh.hpp"
#include "occluders.hpp"
#include "pointcloud.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace patina {

// A place hands rest: wear fades out from the centre to the radius (metres).
struct Contact {
    Vec3 centre;
    float radius = 0.05f;
    float strength = 1;
};

// What a part is made of.
struct Look {
    const Material* material = nullptr; // nullptr: the built-in worn_paint
    // overrides of the material's parameters, by name: 1 value or 3 (a colour)
    std::map<std::string, std::vector<double>> params;
    // The images the material names ("images"), by name: RGBA rows top to bottom. One that isn't given is clear all over.
    std::map<std::string, Image> images;
    uint32_t seed = 1;
    // The material's runtime detail layer (if it has one): its chip layers
    // left to the renderer, their fields baked into the pbr texture's R and A.
    bool detail = false;
    // The light the surface lets through is wanted too (Textures.transmission).
    bool transmission = false;
};

// Heights in 16 bits: metres along the normal, least where a value is 0 and most where it is 65535.
struct HeightImage {
    uint32_t width = 0, height = 0;
    std::vector<uint16_t> values;
    float least = 0, most = 0;
};

struct Textures {
    Image albedo; // sRGB
    Image pbr;    // linear: roughness in G, metalness in B (the albedo's size)
    Image masks;  // for looking at: the material's debug values in R, G, B (the albedo's size)
    // Tangent space, x along the UVs' u and y along v, as RGB = n * 0.5 + 0.5
    // (the albedo's size); empty if the material sets no height.
    Image normal;
    // The wear split (BakeOptions.split): the above are the intrinsic bake (the placement neutral;
    // with a placement mask, its noise / noiseMax in the albedo's alpha). The variant: the same with
    // the placement, below the mask (empty if it is the same, 8 bits for 8 bits). The mask: its
    // placement let at half the texels, grey (empty if 0 everywhere).
    Image variantAlbedo, variantPbr, variantNormal;
    Image placementMask;
    // What a material's film or a growth baked by itself adds (empty: neither). A film, as glTF's
    // KHR_materials_iridescence has its textures: R how much of it, G its thickness from the least to the most (FilmLook).
    // A growth: R when it arrives, G how thick it gets, of the most (GrowthLook).
    Image filmOrGrowth, variantFilmOrGrowth;
    // The light it lets through, if asked for (Look.transmission): R straight on, G scattered; what is left of 1 it stops.
    Image transmission, variantTransmission;
    // The heights the normals come from, if asked for (BakeOptions.height) and the material sets any; the variant's in the
    // same range, where there is one.
    HeightImage height, variantHeight;
    // What baked it: "vulkan", "webgl2" or "cpu". By the CPU: why no graphics card did, if one was asked ("" if not).
    const char* backend = "cpu";
    std::string fallbackReason;
};

// The scene's weather, for the materials' exposure generators: directions in
// scene space (normalised by the bake), each toward where it comes from.
struct Weathering {
    Vec3 up{0, 1, 0};   // against gravity
    Vec3 rain{0, 1, 0}; // toward where the rain falls from
    Vec3 sun{0, 1, 0};  // toward the sun
};

// Which way a texture that repeats faces, and so which of the part's axes its u and v run along.
enum class TileFacing { X, Y, Z };   // u and v: z and y, x and z, x and y

struct BakeOptions {
    // With clip, the part's own surface is sampled only inside these boxes (a
    // part too big to bake whole at its finest: texels outside see no edges).
    const std::vector<PointCloud::Box>* clip = nullptr;
    bool masksAsAlbedo = false; // the masks in place of the paint, to see them on the model
    // What the exposure generators' rays can hit (the part and what is round
    // it, within the material's reach: Material::reach); none: nothing.
    const Occluders* occluders = nullptr;
    Weathering weathering;
    // The intrinsic bake (PatinaPartDesc.mode PATINA_INTRINSIC): the generators that read the part's placement (facing and
    // exposure toward up, rain or sun; flow) give 0, so the result is the same however the part is turned.
    bool intrinsic = false;
    // The wear split: both the intrinsic bake and the placement (Textures' variant and mask),
    // from one measure of the surface; the pose is the part's own (identity), the marks turned into it.
    bool split = false;
    // Generator vectors (row-major 3 x 3) into the bake's frame: a body-frame one's (posed: identity;
    // split: the part's turn undone) and a part-frame one's ("frame": "part"; posed: the part's turn).
    std::array<float, 9> bodyTurn{1, 0, 0, 0, 1, 0, 0, 0, 1}, partTurn{1, 0, 0, 0, 1, 0, 0, 0, 1};
    // A texture that repeats (BakeRepeating): the mesh is a square of it, facing one of the part's axes, and round it a
    // margin that its other side goes on in.
    struct Tile {
        float metres = 0;        // along a side (0: this is no such bake)
        uint32_t pixels = 0, margin = 0;
        TileFacing facing = TileFacing::Y;
        bool hasUp = false;      // weathering.up holds for it, though the bake is intrinsic
        uint32_t images = 1;     // so many tiles along a side, itself in the middle, have scratches that reach it
    } tile = {};
    bool height = false;     // the heights are wanted too (Textures.height)
    const char* name = "";   // the part's, for PATINA_STAGE_TIMES
};

// How far round a texel (metres) points count toward what is measured there, how far apart they are, and how much of what is
// so found is really so near. Where texels are large the first two grow with them and `share` falls as much: what is within
// `share` of the radius of an edge looks the same, over so much less of the surface (gpu/shaders/bands.glsl), and a large part
// has no more points than its texels can use.
struct Reach {
    float radius, spacing, share;
};
// How enclosed a texel is: a bake reads only `scene`'s points within this radius of the part's texels (`texel`: metres).
Reach EnclosureReach(float texel);

// The renderer's half of a material's detail layer (empty if it has none):
// the noise to tile over the part (octave groups: frequency, octaves, amount)
// and each chip layer as drawn, from the look's parameters.
struct DetailLook {
    std::vector<std::array<double, 3>> noise;
    struct Layer {
        double albedo[3] = {0, 0, 0}, roughness = 0.5, metalness = 0;
        double film = 0, filmThickness = 0;   // what is left of the material's film where it is cut, and nm
    };
    std::vector<Layer> layers;
    // The fine detail (Material::Impl::FineDetail), from the look's parameters.
    struct Fine {
        bool on = false;
        double brush[3] = {0, 1, 1};   // frequency (cycles per metre), octaves, stretch along x
        double grain[2] = {0, 1};      // frequency, octaves
        double scratches[5] = {0, 0.004, 0.03, 0.0001, 0.0002};   // count per tile, length and width ranges (m)
        double roughness[2] = {0, 0};  // roughness *= 1 + brush's * (R or G - 0.5) + grain's * (B - 0.5)
        double albedo[2] = {0, 0};     // albedo likewise
        double anisotropy = 0;         // the brushing's highlights, 0..1 (KHR_materials_anisotropy's strength)
        double scratch[4] = {1, 0, 1, 1};   // albedo * mul + add, roughness * mul, the amount's scale (the share drawn)
        double scratchFilm = 1;            // the film's amount * this, under a scratch
        double scratchTransmission = 1, scratchHaze = 0;   // the light let through * this, under a scratch, and the share of what went straight on that it scatters
    } fine;
};
DetailLook GetDetailLook(const Look& look);

// The renderer's half of a material's placement mask (Material::Impl::Mask), from the look's
// parameters: channel = mix(channel, target, clamp01(weight * placement * noise)).
struct MaskLook {
    bool on = false;
    double albedo[3] = {0, 0, 0}, roughness = 0, metalness = 0;   // linear
    double weight[3] = {0, 0, 0};                                  // albedo's, roughness's, metalness's
    double noiseMax = 1;                                           // the albedo alpha's 1
};
MaskLook GetMaskLook(const Look& look);

// The numbers a material's film goes with, from the look's parameters (KHR_materials_iridescence's: the factor is 1).
struct FilmLook {
    bool on = false;
    double index = 1.3, least = 100, most = 400;   // of refraction; nm where the image's G is 0, and where it is 1
};
FilmLook GetFilmLook(const Look& look);

// The fine detail's tiling texture, size x size over `tile` metres (linear
// RGBA, Material::Impl::Fine's channels; each noise's octaves rounded to
// whole cycles over the tile, the scratches wrapped, so it repeats seamlessly).
Image FineDetail(const DetailLook& look, uint32_t size, float tile, uint64_t seed = 0xf1e);

// The detail noise as a tiling texture, size x size over `tile` metres
// (linear, in R, G and B): 0.5 + each group's (fbm - 0.5) * amount, its
// octaves rounded to whole cycles over the tile so it repeats seamlessly.
Image DetailNoise(const DetailLook& look, uint32_t size, float tile, uint64_t seed = 0x5eed);

// The mesh's UVs must be the atlas's (LayOut). `scene` is everything round
// the part (for enclosure); `contacts` where hands rest. Throws
// std::runtime_error for a parameter the material does not have, or of the
// wrong size.
Textures Bake(const Mesh& mesh, const Atlas& atlas, const Pose& pose, const Look& look, const PointCloud& scene,
              const std::vector<Contact>& contacts, const BakeOptions& options = {});

// A square of the look that repeats: it goes on at each of its edges from the opposite one. As the intrinsic bake of a flat
// part of it (no edges to wear, and nothing of where it is placed but its `up`). The three that face x, y and z are cut from
// the same stock, for a surface textured from three sides. Sizes in the material that don't go into it a whole number of
// times are changed by what is left over, slanted ones by as little of an angle. Throws std::runtime_error for a material
// that has something that can't repeat, as rings round an axis.
struct RepeatingTile {
    float metres = 1;      // along a side
    uint32_t pixels = 1024;
    TileFacing facing = TileFacing::Y;
    std::optional<Vec3> up;   // a unit vector in the part's frame, for what settles on it; none: nothing does
};
Textures BakeRepeating(const Look& look, const RepeatingTile& tile, bool normals, bool height);

} // namespace patina
