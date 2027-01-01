#pragma once

// The expressions smart materials are written in: numbers, $parameters,
// surface maps, earlier `let` values, + - * / and a few functions (smooth,
// mix, clamp01, min, max, abs, sqrt, pow, floor, sin, cos, fbm, specks, and a solid's: vec,
// dot, atan2, rand, layers, noise, grains, grainPoint). Values are scalars or
// colours (3), a scalar spread over a colour's channels.
//
// Evaluated in float, left to right as written, one operation at a time (the tree flattened into steps), with the
// shaders' own functions (shared_shaders.hpp): what Vulkan and WebGL2 work out of it too.

#include "detail.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace patina::detail {

struct SurfaceMaps;

// Scene space into the stock (the block, log or build a part was cut from), metres.
struct StockFrame {
    float turn[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};   // row-major, unit rows
    float scale = 1;
    Vec3 from, at;                                  // the part's origin (scene space), and where it is in the stock
};

// Not initialised by default: it is made per operation, per texel.
struct Val {
    float v[3];
    uint8_t n; // 1 scalar, 3 colour (2: specks' pair, only to be unpacked by a let)
};

// What the names in an expression can be, when it is compiled.
struct ExprNames {
    std::vector<std::string> params;      // "$name", with their sizes
    std::vector<uint8_t> paramSizes;
    std::vector<std::string> maps;        // scalar surface maps, in SurfaceMaps order
    std::vector<std::string> lets;        // earlier lets, with their sizes
    std::vector<uint8_t> letSizes;
    std::vector<std::string> images = {}; // the host's, for image() and imageCover()
    bool stock = false;                   // the material has a stock: `stock` and `stockNormal` are available
    bool texel = true;                    // false: maps, lets, position and noise are not available
    int belowSize = 0;                    // > 0: `below` (the layer's channel so far) is available, and underAlbedo, ...
                                          // (every channel as the layer found it)
};

// Where it is evaluated.
struct ExprContext {
    const Val* params = nullptr;
    const SurfaceMaps* maps = nullptr;
    size_t index = 0;                     // the texel
    Vec3 position, normal;                // its, scene space
    uint64_t seed = 0;                    // the part's
    const StockFrame* stock = nullptr;    // set if the material has a stock
    int band = 0;                         // of the texel (bands.glsl)
    bool point = false;                   // the noise as it is at the point, not faded for the texel
    int samples = 1;                      // so many share the texel, across (Material::Impl::samples)
    const Val* lets = nullptr;
    Val below{};
    const Val* under = nullptr;           // the channels as the layer found them (Material::Impl::Channel)
    // The maps' values in their place, map by map (null: the maps' own): the wear split's neutral pass.
    const std::vector<float>* const* mapValues = nullptr;
};

class Expr {
public:
    // Throws std::runtime_error naming the problem.
    static Expr Compile(const std::string& text, const ExprNames& names);
    Val eval(const ExprContext& c) const;
    int size() const;
    const std::string& text() const { return m_text; }
    // The maps and lets it reads (their indices, as compiled).
    void references(std::vector<int>& maps, std::vector<int>& lets) const;
    bool readsUnder() const;
    // The same, with what hangs on nothing but `known` worked out once: its parameters are known's first values, and a let
    // is the known value lets[its index], if that is not -1. What is worked out is added to `known`, to be the parameters
    // it is evaluated with.
    Expr with(std::vector<Val>& known, const std::vector<int>& lets) const;
    // Which value of `known` it is, as `with` leaves it (-1: it hangs on the texel).
    int asKnown() const;

    struct Node;
    struct Program;
    static Expr Of(std::shared_ptr<const Program> program, const std::string& text);   // (one made of another: repeating.cpp)
    const Program* program() const { return m_program.get(); }   // (null: no expression)

private:
    std::shared_ptr<const Program> m_program;
    std::string m_text;
};

} // namespace patina::detail
