#pragma once

// A material as a chain of stages: each a plain struct of what it does, each drawing a map, working out a value or painting
// a layer from what those before it made. The same thing as a material's JSON (material.hpp), to be built, edited and shown
// by anything: StageTypes() says what stages there are and what each one's properties are, MaterialChain::graph() what is
// linked to what. Nothing here knows of a user interface, an engine or a graphics API.
//
//     MaterialChain c{.name = "scuffed", .params = {{"paint", {0.4f, 0.1f, 0.1f}}}};
//     c.stages = {{"scratch", stage::Scratches{.density = "0.2 + contact"}},
//                 {"worn", stage::Value{"smooth(0.1, 0.4, convex) + scratch"}},
//                 {"paint", stage::Layer{.albedo = {"$paint"}, .roughness = {"0.6"}}},
//                 {"metal", stage::Layer{.albedo = {"0.8", "worn"}, .metalness = {"1", "worn"}}}};
//     look.material = &material;   // Material material = c.compile();

#include <patina/material.hpp>
#include <patina/mesh.hpp>

#include <array>
#include <string>
#include <variant>
#include <vector>

namespace patina {

// What a stage does. An expression is text (the README's "Smart materials"): a number, or a sum over the maps and values
// before it and the material's parameters ($name).
namespace stage {

// Which way: "up", "rain" or "sun" (the weather's), "normal" (all round the surface; exposure only), "vector", or "" for none.
struct Direction {
    std::string toward;
    Vec3 vector = {};
    bool ofPart = false;   // the vector turns with the part (else it is the scene's)
};
// One of a layer's: `to`, over what is below by `mask`. No `to`: left as it is. No `mask`: all of it.
struct Channel {
    std::string to, mask = {};
};

// Those that draw a map, called what the stage is.
struct Scratches {
    std::string amount = "1", density = "1";
    float width = 0.0002f;   // metres
};
struct Exposure {
    Direction direction;
    float cone = 30, reach = 1;
    int rays = 32;
};
struct Facing {
    Direction direction;
    bool side = false;
};
struct Flow {   // (two maps: NAME, and NAMEDeposit)
    std::string source = "1";
    Direction direction = {};
    float seeds = 4, length = 0.1f, width = 0, meander = 0.3f, spread = 0.004f;
};
struct Flecks {
    std::string amount = "1", density = "1";
    float smallest = 0.0005f, largest = 0.004f, smear = 0;
    Direction direction = {};
};
struct Branches {   // (how early each texel is reached: 1 where a stem starts, 0 where one ends and where none goes)
    std::string source = "1", amount = "1";
    std::string imperfections, growth;   // (not given: none, and as fast everywhere)
    Direction direction = {};   // (not given: away from the source)
    float shortest = 0.01f, longest = 0.03f, angle = 60;
    int splits = 6, twigs = 3;
    float width = 0.0003f, wander = 0.5f, spread = 0.1f, side = 0.5f, jagged = 0.5f, follow = 0.7f;
};
struct Blur {
    std::string source;
    float radius = 0.005f;
};
// A value worked out at each texel, called what the stage is ("a, b": a pair's two).
struct Value {
    std::string expression;
};
// A layer painted over those before it.
struct Layer {
    bool fresh = false;   // what follows is a look of its own, painted on nothing, up to a layer with an `over`
    std::string over;     // where that look then goes over what was there, 0 to 1 (not given: this layer ends none)
    Channel albedo = {}, roughness = {}, metalness = {}, height = {};
    Channel film = {}, filmThickness = {};   // of a material with a "film" (MaterialChain::more)
    Channel arrival = {}, thickness = {};    // of a growth by itself ("arrival": growth.hpp)
    Channel transmission = {}, haze = {};    // the light it lets through (not given: none, where it paints), and how much of that is scattered
};
// The last layer, drawn by the renderer over a bake that copies of a part share: a value of the placement's times one of the
// part's own (its largest: noiseMax).
struct Mask {
    std::string placement, noise;
    float noiseMax = 1;
    std::string albedo, roughness, metalness;
    std::array<std::string, 3> weight = {"1", "1", "1"};   // the albedo's, the roughness's, the metalness's
};
// Something that spreads over what is below it as `amount` goes from 0 to 1: at each texel from the amount that `arrival`
// says (1: never), and only `where` that is over 0. Its look and thickness may read `grown`: how long ago it arrived, 0 to 1.
struct Growth {
    std::string arrival, where = "1", amount = "1", soft = "0.05";
    std::string albedo = "0.5", roughness = "0.9", metalness = "0";
    std::string thickness = "0", thickest = "0.001";   // metres
    std::string transmission = "0", haze = "0";        // of the light that comes to it, how much goes on; and of that, how much is scattered
};
// A sub-flow: stages kept under a name of their own, with inputs and outputs (the README's "Sub-flows"). Its type is that name.
struct Subflow {
    struct Input {
        std::string name, expression;
        std::vector<float> value = {};   // a number or a colour, in place of an expression
    };
    std::string of;
    std::vector<Input> inputs = {};      // those not left as they are
};

} // namespace stage

struct Stage {
    std::string name;
    std::variant<stage::Scratches, stage::Exposure, stage::Facing, stage::Flow, stage::Flecks, stage::Blur, stage::Branches, stage::Value, stage::Layer, stage::Mask,
                 stage::Growth, stage::Subflow> does;
    std::string description = {};

    const char* type() const;   // "scratches", ... as StageTypes has it
};

// What there is to know of a type of stage, for whatever shows or edits one.
struct StageType {
    struct Property {
        std::string name;
        std::string kind;          // "number", "integer", "toggle", "expression", "direction", "range" ([least, most]), "channel" (an
                                   // expression, or {"to", "mask"}), "value" (a value stage's name), "expressions" (three), "choice" (one
                                   // of `choices`)
        std::string description;
        std::string standard;      // its value if it isn't given, as JSON; "": it must be, or (a channel, a direction) there is none
        bool needed = false;
        bool limited = false;      // numbers: from `least` to `most`
        float least = 0, most = 0;
        std::vector<std::string> choices = {};   // of a choice; of a direction, beside [x, y, z]
    };
    std::string type;
    std::string makes;             // "map", "value" or "layer"
    std::string description;
    std::vector<Property> properties;
};
const std::vector<StageType>& StageTypes();

// A chain's stages as a graph: each stage a node, and two that every material has: "surface", first (the maps measured on
// the solid), and "material", last.
struct StageGraph {
    struct Node {
        std::string id;                   // the stage's name (a layer's, if another has it: with a number)
        int stage = -1;                   // in the chain; -1: one of the two
        std::string type, description;
        std::string settings;             // every property's value, a JSON object
        std::vector<std::string> outputs;
        std::vector<std::string> params;  // the parameters it reads
    };
    struct Edge {
        std::string from, output, to, input;   // input: the property that reads it ("density", "albedo.mask"), or "below"
    };
    std::vector<Node> nodes;
    std::vector<Edge> edges;
    std::string json() const;
};

struct MaterialChain {
    struct Param {
        std::string name;
        std::vector<float> value;   // a number (1) or a colour (3, linear)
    };
    std::string name, description = {};
    std::vector<Param> params = {};
    std::vector<Stage> stages = {};       // in order: each reads only those before it, and one that draws a map only maps
    int samples = 1;                      // a side, of each texel (1 to 4)
    std::vector<std::string> debug = {};  // up to 3 values shown as the masks image
    std::vector<std::pair<std::string, std::string>> subflows = {};   // its own, by name, as JSON; before a built-in of the same name
    std::string conditions = {};          // what it is in, a JSON object (growth.hpp)
    std::string more = {};                // a JSON object of the rest: "stock", "detail", "fineDetail", "film" and "arrival" (the README)

    // All throw std::runtime_error naming the stage and the problem.
    static MaterialChain Parse(const std::string& json);   // a material's JSON, either way it is written
    static MaterialChain Load(const std::string& path);
    static MaterialChain Builtin(const std::string& name);
    std::string json() const;       // with its "stages" in order: what Material::Parse reads too
    Material compile() const;
    StageGraph graph() const;
    MaterialChain expanded() const;   // each sub-flow and growth as the plain stages it stands for: what is baked
};

// The sub-flows there are for a material: its own, those built in, and the built-in materials.
struct SubflowType {
    StageType type;                      // as any stage's; its `makes`: "layer" if it paints, else "value"
    std::vector<std::string> outputs;    // the first is read by the stage's name, others by NAME_output
    bool growth = false;                 // something grows in it: it goes by the conditions
    bool builtin = false;
    bool material = false;               // it is a whole material: its parameters, and "where" it goes over what is there
    std::string definition;              // its JSON
};
std::vector<SubflowType> SubflowTypes(const MaterialChain* material = nullptr);

} // namespace patina
