#pragma once

// The expressions smart materials are written in: numbers, $parameters,
// surface maps, earlier `let` values, + - * / and a few functions (smooth,
// mix, clamp01, min, max, abs, sqrt, pow, floor, sin, cos, fbm, specks, and a solid's: vec,
// dot, atan2, rand, layers, noise, grains, grainPoint). Values are scalars or
// colours (3), a scalar spread over a colour's channels.
//
// Evaluated in double precision, left to right as written, one operation at a
// time (the tree flattened into steps): a formula transcribed from C++ in its order gives the same bits.

#include "detail.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace patina::detail {

struct SurfaceMaps;

// Scene space into the stock (the block, log or build a part was cut from), metres.
struct StockFrame {
    double turn[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};   // row-major, unit rows
    double scale = 1;
    Vec3 from, at;                                  // the part's origin (scene space), and where it is in the stock
    Vec3 direction(const Vec3& v) const {
        return {turn[0] * v.x + turn[1] * v.y + turn[2] * v.z, turn[3] * v.x + turn[4] * v.y + turn[5] * v.z,
                turn[6] * v.x + turn[7] * v.y + turn[8] * v.z};
    }
    Vec3 point(const Vec3& p) const { return at + direction(p - from) * scale; }
};

// Not initialised by default: it is made per operation, per texel.
struct Val {
    double v[3];
    uint8_t n; // 1 scalar, 3 colour (2: specks' pair, only to be unpacked by a let)
};

// What the names in an expression can be, when it is compiled.
struct ExprNames {
    std::vector<std::string> params;      // "$name", with their sizes
    std::vector<uint8_t> paramSizes;
    std::vector<std::string> maps;        // scalar surface maps, in SurfaceMaps order
    std::vector<std::string> lets;        // earlier lets, with their sizes
    std::vector<uint8_t> letSizes;
    bool stock = false;                   // the material has a stock: `stock` and `stockNormal` are available
    bool texel = true;                    // false: maps, lets, position and noise are not available
    int belowSize = 0;                    // > 0: `below` (the layer's channel so far) is available
};

// Where it is evaluated.
struct ExprContext {
    const Val* params = nullptr;
    const SurfaceMaps* maps = nullptr;
    size_t index = 0;                     // the texel
    Vec3 position, normal;                // its, scene space
    uint64_t seed = 0;                    // the part's
    const StockFrame* stock = nullptr;    // set if the material has a stock
    double sample = 1;                    // how much of the texel one sample covers, across (1 / Material::Impl::samples)
    const Val* lets = nullptr;
    Val below{};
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

    struct Node;
    struct Program;
    const Program* program() const { return m_program.get(); }   // (null: no expression)

private:
    std::shared_ptr<const Program> m_program;
    std::string m_text;
};

} // namespace patina::detail
