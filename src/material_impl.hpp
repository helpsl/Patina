#pragma once

// A material compiled: its expressions parsed, its names resolved to indices.

#include <patina/bake.hpp>
#include <patina/material.hpp>

#include "expr.hpp"

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace patina {

namespace detail {
[[noreturn]] inline void Fail(const std::string& where, const std::string& what) { throw std::runtime_error(where + ": " + what); }
// What the second map of a stage that draws two is called, after the stage's name (null: it draws one).
inline const char* SecondMap(std::string_view type) { return type == "flow" ? "Deposit" : type == "branches" ? "Cover" : nullptr; }

// What draws a map: Stage::does's first alternatives, in their order.
enum class GeneratorType { Scratches, Exposure, Facing, Flow, Flecks, Blur, Branches };
const char* NameOf(GeneratorType type);   // as a material's JSON has it
} // namespace detail

struct Material::Impl {
    using GeneratorType = detail::GeneratorType;

    std::string name;
    std::vector<Param> params;
    std::vector<Param> ownParams;   // of those, the ones it was written with: not what its sub-flows made of theirs
    std::vector<detail::Val> defaults; // the params as values

    // Drawn before the layers, each into a map of its name.
    struct Generator {
        GeneratorType type = GeneratorType::Scratches;
        std::string name;
        detail::Expr amount;  // scratches, flecks, branches: parameters only, once per bake
        detail::Expr density; // scratches, flecks: per texel, over the maps before it; flow, blur, branches: the source
        // exposure, facing: toward what ("up", "rain", "sun", "normal": all
        // round, or "vector" for `vector`, scene space)
        std::string direction;
        Vec3 vector;
        // a vector's frame: the body's (scene: turned with the part's placement, so placement wear)
        // or, with "frame": "part", the part's own (intrinsic: e.g. a grain along the part)
        bool partFrame = false;
        // facing: "side": 1 - |n . direction| (upright faces 1; 0 with no placement, as every placed map)
        bool side = false;
        float cone = 30;   // exposure: half angle, degrees
        float reach = 1;   // exposure: metres
        int rays = 32;      // exposure: per texel
        // flow: drops per cm2 at source 1, how far they run (m), their trail's width (m), wandering,
        // and how far a pool spreads where one stops (m)
        float seeds = 4, length = 0.1f, width = 0, meander = 0.3f, spread = 0.004f;
        // flecks: their sizes (m) and smear; blur: its radius (m)
        float sizeMin = 0.0005f, sizeMax = 0.004f, smear = 0, radius = 0.005f;
        // branches: a stem's length (sizeMin, sizeMax, m), width, wandering (meander), and these: the angle they leave at
        // (degrees), how unevenly stems set out, how long a branch is (of what is left), how far they stray, how many leave a stem, and one of those
        float angle = 60, uneven = 0.1f, sideways = 0.5f, jagged = 0.5f, follow = 0;
        std::optional<detail::Expr> imperfections, growth;   // branches: per texel
        int splits = 6, twigs = 3;
    };
    std::vector<Generator> generators;
    // A generator that reads the part's placement (the weather's up, rain or sun; a body-frame vector;
    // flow, downhill by default): its map is placement wear, 0 in the intrinsic bake.
    static bool Placed(const Generator& g) {
        if (g.type == GeneratorType::Scratches || g.type == GeneratorType::Blur)
            return false;
        if (g.direction == "up" || g.direction == "rain" || g.direction == "sun")
            return true;
        if (g.direction == "vector")
            return !g.partFrame;
        return g.type == GeneratorType::Flow;   // (flecks with no smear, exposure "normal": the part's own)
    }

    // In order; a pair (specks) fills two values.
    struct Let {
        detail::Expr expr;
        int first;  // its value's index
        int count;  // 1, or 2 for a pair
    };
    std::vector<Let> lets;
    int letCount = 0;

    // (Extra, ExtraDepth: a film's amount and thickness, or when a growth arrives and how thick it gets;
    // Transmission, Haze: the light let through, and how much of that is scattered, for a look that asks)
    enum Channel { Albedo, Roughness, Metalness, Height, Extra, ExtraDepth, Transmission, Haze, kChannels };
    static bool OfLight(Channel channel) { return channel == Transmission || channel == Haze; }
    // A channel set (mask empty) or blended over what is below.
    struct Op {
        Channel channel;
        detail::Expr to, mask;
        bool blend = false;
    };
    struct Layer {
        std::string name;
        std::vector<Op> ops;
        bool fresh = false, puts = false;   // starts a look on nothing; puts the last one started `over` what was there
        detail::Expr over;
    };
    static constexpr int kLooksInLooks = 4;
    std::vector<Layer> layers;
    // The stock ("stock"): the block, log, laminate or build the part was cut from, for a material that is a
    // solid. Its frame is the part's own (not the scene's: a part keeps its pattern where it goes), moved by four
    // parameters every such material has: the first of them here, as Param's order (stockAt, stockAxis,
    // stockAlong, stockScale). -1: none.
    int stock = -1;
    // The lets and layers worked out at samples x samples points of each texel and averaged ("samples", 1 to 4):
    // for a pattern finer than the texels, of which one point a texel would draw noise.
    int samples = 1;
    // The host's images that it reads (Look::images), as image(name, ...) counts them.
    struct InputImage {
        std::string name;
        bool linear = false;    // numbers, not colours in sRGB
        bool repeats = false;   // over and over, else clear round it
    };
    std::vector<InputImage> images;
    bool hasHeight = false; // a layer sets the height: a normal map is baked
    bool readsUnder = false; // a layer reads underAlbedo, underRoughness, underMetalness or underHeight
    // What the Extra channels are, if anything: a clear film whose colour goes with the angle ("film": layers set "film" 0 to
    // 1 and "filmThickness" nm), or a growth baked by itself ("arrival": layers set "arrival" 0 to 1 and "thickness" m).
    // An image of their own holds them (the depth from least to most as 0 to 1), of the materials that have them alone.
    struct SecondLook {
        enum { None, Film, Growth } what = None;
        detail::Expr index, least, most;   // params only; index: a film's index of refraction
    } extra;

    int debug[3] = {-1, -1, -1}; // lets shown as the masks

    // The placement mask ("mask", the wear split): a top layer drawn by the renderer from a
    // placement-only let (baked per placed part, half the texels) times an intrinsic noise let (in
    // the shared intrinsic bake's albedo alpha, as noise / noiseMax), toward constant targets:
    // channel = mix(below, target, clamp01(weight * placement * noise)). The bake adds it as the
    // material's last layer, so a whole bake is exactly the same formula.
    struct Mask {
        bool on = false;
        int layer = -1;                 // the layer it is (the last)
        int placement = -1, noise = -1; // let value indices
        double noiseMax = 1;
        detail::Expr albedo, roughness, metalness;   // params only
        detail::Expr weight[3];                      // params only: albedo's, roughness's, metalness's
    } mask;

    // A runtime detail layer ("detail"), for a part whose smart block asks for
    // it: its chip layers' colour, roughness and metalness are left out of the
    // bake (their height stays) and cut by the renderer instead, at each pixel,
    // from a baked field plus a tiling noise finer than the texels -- the
    // noise the bake would fade (Fbm's octaves under 2-4 texels).
    struct DetailNoise {
        double frequency = 0;   // cycles per metre of its first octave
        int octaves = 1;
        double amount = 0;      // its (value - 0.5) times this, added to the fields
    };
    struct DetailLayer {
        int layer = -1;          // the layer the renderer cuts
        detail::Expr field;      // per texel: what is cut, before the noise
        detail::Expr bakedMask; // per texel: what it covers whatever the noise (0..1)
        double at = 0.5;         // field + noise above it: the layer
        detail::Expr albedo, roughness, metalness;   // params only: the layer as the renderer draws it
        detail::Expr film, thickness;                // likewise, over a film (its amount, 0 unless it says, and nm)
    };
    std::vector<DetailNoise> detailNoise;
    std::vector<DetailLayer> detailLayers;   // at most 2: the pbr texture's R and A

    // A runtime fine detail ("fineDetail"), for a part whose smart block asks for
    // detail, so the part can be baked coarse and still be as sharp up close
    // as any other: what the texels can't hold -- a brushed grain, a finer
    // grain, scratches -- is one tiling texture per material that the
    // renderer lays over the part (R the brush streaked along the part's x,
    // G the brush seen end on, B the grain, A the scratches), the scratches
    // scaled per texel by a baked amount (the pbr texture's R). In the bake
    // the lets it names take other values (their mean), and its height is left
    // out unless it keeps normals.
    struct FineDetail {
        bool on = false;
        double brushFrequency = 0, brushStretch = 1;
        int brushOctaves = 1;
        double grainFrequency = 0;
        int grainOctaves = 1;
        int scratchCount = 0;
        double scratchLength[2] = {0.004, 0.03}, scratchWidth[2] = {0.0001, 0.0002};
        detail::Expr roughBrush, roughGrain, albedoBrush, albedoGrain;          // params only
        detail::Expr scratchAlbedo, scratchAdd, scratchRough, scratchStrength, scratchFilm, scratchTransmission, scratchHaze;  // params only
        detail::Expr amount;   // per texel: the scratches' amount, 0..1
        detail::Expr anisotropy;   // params only: the brushing's highlights (KHR_materials_anisotropy's strength)
        std::vector<std::pair<int, detail::Expr>> bakedValues;   // a let (its index in lets) and its value in the bake
        bool normals = false;
    } fineDetail;
};

namespace detail {

// The heights (metres) as 16 bits, with their range; `variant` empty: none. Not `valid`: filled from those round it.
void KeepHeights(Textures& textures, const std::vector<float>& own, const std::vector<float>& variant, const std::vector<uint8_t>& valid,
                 uint32_t width, uint32_t height);
// A number of a material's that reads only its parameters.
float OfParams(const Expr& e, const std::vector<Val>& params);

struct BuiltinMaterial {
    const char* name;
    const char* json;
};
extern const BuiltinMaterial kBuiltinMaterials[];
extern const size_t kBuiltinMaterialCount;
extern const BuiltinMaterial kBuiltinSubflows[];   // materials/library/subflows (none: built without the library)
extern const size_t kBuiltinSubflowCount;
extern const char* const kCatalogue;   // materials/library/catalogue.json ("{}": built without the library)

} // namespace detail

} // namespace patina
