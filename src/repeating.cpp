// A look as a texture that repeats. Its material is rewritten so that every pattern goes on across an edge of the tile
// from the opposite one, then baked as a flat square with a margin, which is cut off again.
//
// Every value in an expression has a drift: how much it has changed by the tile's far edges. The position drifts by the
// tile's size, a map not at all, a sum by the sum of its terms. What reaches the texture must not drift. Patterns on a
// grid see to that themselves (gpu/shaders/repeat.glsl); what counts cycles (floor, layers, waves, sines) is given a
// point corrected to whole cycles. The corrections are ordinary expression steps with parameters of their own, so all
// the bakes make them alike.

#include "bake_inputs.hpp"
#include "expr_program.hpp"
#include "plan.hpp"
#include "threads.hpp"

#include <patina/occluders.hpp>

#include <array>
#include <cmath>
#include <numeric>
#include <optional>
#include <stdexcept>

namespace patina {

using namespace detail;

namespace {

using Node = Expr::Node;
using Program = Expr::Program;
constexpr float kNoDrift = 1e-5f;
// Metres. Not 0: there one cell of every grid ends and the next begins, and rounding would choose each texel's cell.
constexpr float kTileHeight = 0.0123457f;
// Metres, no less than the longest scratch (gpu/shaders/scratches.glsl).
constexpr float kLongestScratch = 0.04f;

constexpr const char* kInProduct = "where it is on the tile goes into a product";

struct TileDrift {
    float by[2][3] = {};            // at the tile's far edge along u, and along v
    std::optional<Val> known;       // its value, if that depends on parameters alone
    bool countsCycles = false;      // it is a whole number: floor's, a layer's
    std::string whyNot;             // it can't repeat: why

    // (a number counts for each component of a vector)
    float at(int way, int component, int size) const { return by[way][size == 1 ? 0 : component]; }
    bool drifts() const {
        for (const auto& way : by)
            for (const float x : way)
                if (std::abs(x) > kNoDrift)
                    return true;
        return false;
    }
    bool isFixed() const { return !drifts() && whyNot.empty(); }
    bool isZero() const {
        return known && std::all_of(known->v, known->v + known->n, [](float v) { return v == 0; });
    }
};

// The part's axes that the tile's u and v run along.
std::array<int, 2> SidesOf(TileFacing facing) {
    return facing == TileFacing::X ? std::array{2, 1} : facing == TileFacing::Y ? std::array{0, 2} : std::array{0, 1};
}

class TileRewriter {
public:
    TileRewriter(Material::Impl& material, const std::vector<Val>& params, const StockFrame& stock, float tileMetres, TileFacing facing)
      : letDrifts(material.letCount), m_material(material), m_params(params), m_stock(stock), m_tileMetres(tileMetres), m_sides(SidesOf(facing)) { }

    // Rewrites `e` in place; its value's drift.
    TileDrift rewrite(Expr& e) {
        const Program* from = e.program();
        if (!from)
            return {};
        m_to = std::make_shared<Program>();
        m_text = &e.text();
        std::vector<int> slots;
        std::vector<TileDrift> drifts;
        for (const Program::Step& step : from->steps) {
            Call call{step, {}, {}, {}};
            for (int k = 0; k < step.argCount; ++k) {
                const int arg = from->args[step.firstArg + k];
                call.slots.push_back(slots[arg]), call.args.push_back(drifts[arg]);
            }
            slots.push_back(rewriteStep(call));
            drifts.push_back(std::move(call.out));
        }
        // (an expression's value is its last step's)
        if (slots.back() != int(m_to->steps.size()) - 1)
            slots.back() = add(Node::Add, Node::Smooth, m_to->steps[slots.back()].size, {slots.back(), number(0)});
        e = Expr::Of(m_to, e.text());
        return drifts.back();
    }
    // For what ends up in the texture or in a map: throws if it drifts.
    void rewriteResult(Expr& e, const std::string& where) {
        const TileDrift out = rewrite(e);
        const std::string whyNot = out.whyNot.empty() && out.drifts() ? withExpression("a value that goes on across the tile") : out.whyNot;
        if (!whyNot.empty())
            throw std::runtime_error(m_material.name + " can't repeat: " + where + ": " + whyNot);
    }

    std::vector<TileDrift> letDrifts;

private:
    // A step being rewritten: its arguments' places in the new program and their drifts, and its own drift.
    struct Call {
        const Program::Step& step;
        std::vector<int> slots;
        std::vector<TileDrift> args;
        TileDrift out;
    };
    using PerWay = float[2][3];
    using CyclesPerWay = int[2][3];

    Material::Impl& m_material;
    const std::vector<Val>& m_params;
    const StockFrame& m_stock;
    float m_tileMetres;
    std::array<int, 2> m_sides;
    std::shared_ptr<Program> m_to;
    const std::string* m_text = nullptr;

    std::string withExpression(const std::string& what) const {
        return what + ", in \"" + (m_text->size() > 120 ? m_text->substr(0, 117) + "..." : *m_text) + "\"";
    }
    void cannotRepeat(Call& c, const char* why) const {
        if (c.out.whyNot.empty())
            c.out.whyNot = withExpression(why);
    }
    static void inheritWhyNot(Call& c) {
        for (const TileDrift& arg : c.args)
            if (c.out.whyNot.empty())
                c.out.whyNot = arg.whyNot;
    }
    void needKnown(Call& c, size_t firstArg, const char* whyNot) const {
        for (size_t k = firstArg; k < c.args.size(); ++k)
            if (!c.args[k].known)
                cannotRepeat(c, whyNot);
    }
    void needFixed(Call& c, size_t firstArg, const char* whyNot) const {
        for (size_t k = firstArg; k < c.args.size(); ++k)
            if (!c.args[k].isFixed())
                cannotRepeat(c, whyNot);
    }

    int add(Node::Kind kind, Node::Fn fn, int size, const std::vector<int>& args, int index = 0, double value = 0) {
        m_to->steps.push_back({kind, fn, static_cast<uint8_t>(size), static_cast<uint8_t>(args.size()), index, static_cast<int>(m_to->args.size()), value});
        m_to->args.insert(m_to->args.end(), args.begin(), args.end());
        return static_cast<int>(m_to->steps.size()) - 1;
    }
    int add(const Call& c) { return add(c.step.kind, c.step.fn, c.step.size, c.slots, c.step.index, c.step.value); }
    int number(double v) { return add(Node::Const, Node::Smooth, 1, {}, 0, v); }
    // A parameter, not a constant: a shader reads it, and so is the same for every size of tile.
    int parameter(const float* v, int size) {
        Val val{{0, 0, 0}, static_cast<uint8_t>(size)};
        std::copy(v, v + size, val.v);
        m_material.defaults.push_back(val);
        m_material.params.push_back({"(tile " + std::to_string(m_material.params.size()) + ")", std::vector<double>(v, v + size)});
        return add(Node::Param, Node::Smooth, size, {}, static_cast<int>(m_material.params.size()) - 1);
    }
    int positionAlong(int way) {
        return add(Node::Member, Node::Smooth, 1, {add(Node::Position, Node::Smooth, 3, {})}, m_sides[way]);
    }
    int sizeOf(int slot) const { return m_to->steps[slot].size; }

    // The value in `slot` with a drift added, evenly over the tile.
    int withDrift(int slot, int size, const PerWay& by) {
        for (int way = 0; way < 2; ++way) {
            float perMetre[3] = {};
            bool some = false;
            for (int k = 0; k < size; ++k)
                perMetre[k] = by[way][k] / m_tileMetres, some = some || std::abs(by[way][k]) > 1e-9f;
            if (some)
                slot = add(Node::Add, Node::Smooth, size, {slot, add(Node::Mul, Node::Smooth, size, {parameter(perMetre, size), positionAlong(way)})});
        }
        return slot;
    }
    // The value in `slot` corrected to drift by whole cycles, each `cycle` long; `cycles`: how many.
    int fittedToCycles(int slot, const TileDrift& drift, float cycle, CyclesPerWay& cycles) {
        const int size = sizeOf(slot);
        PerWay by = {};
        for (int way = 0; way < 2; ++way)
            for (int k = 0; k < size; ++k) {
                cycles[way][k] = static_cast<int>(std::floor(drift.at(way, k, size) / cycle + 0.5f));
                by[way][k] = float(cycles[way][k]) * cycle - drift.at(way, k, size);
            }
        return withDrift(slot, size, by);
    }
    // After how many cycles a pattern of numbered ones has to start again.
    void addPeriod(Call& c, const CyclesPerWay& cycles) {
        const float period = static_cast<float>(std::gcd(cycles[0][0], cycles[1][0]));
        c.slots.push_back(parameter(&period, 1));
    }
    // How far the point it looks up drifts, as two arguments more.
    void addPointDrift(Call& c) {
        for (int way = 0; way < 2; ++way)
            c.slots.push_back(parameter(c.args[0].by[way], 3));
    }

    // Each of these writes the step and returns its place in the new program.
    int rewriteStep(Call& c) {
        if (dependsOnParametersAlone(c))
            return rewriteKnown(c);
        switch (c.step.kind) {
        case Node::Add: case Node::Sub: return rewriteSum(c);
        case Node::Mul: case Node::Div: return rewriteProduct(c);
        case Node::Call: return rewriteCall(c);
        case Node::Member:
            inheritWhyNot(c);
            c.out.by[0][0] = c.args[0].by[0][c.step.index], c.out.by[1][0] = c.args[0].by[1][c.step.index];
            return add(c);
        case Node::Neg:
            inheritWhyNot(c);
            for (int way = 0; way < 2; ++way)
                for (int k = 0; k < 3; ++k)
                    c.out.by[way][k] = -c.args[0].by[way][k];
            return add(c);
        case Node::Const: c.out.known = Val{{static_cast<float>(c.step.value), 0, 0}, 1}; return add(c);
        case Node::Param: c.out.known = m_params[c.step.index]; return add(c);
        case Node::Position:
            for (int way = 0; way < 2; ++way)
                c.out.by[way][m_sides[way]] = m_tileMetres;
            return add(c);
        case Node::Uv: c.out.by[0][0] = c.out.by[1][1] = m_tileMetres; return add(c);
        case Node::Stock:
            for (int way = 0; way < 2; ++way)
                for (int k = 0; k < 3; ++k)
                    c.out.by[way][k] = m_stock.turn[3 * k + m_sides[way]] * m_tileMetres * m_stock.scale;
            return add(c);
        case Node::Let: c.out = letDrifts[c.step.index]; return add(c);
        case Node::Map: case Node::Normal: case Node::StockNormal: case Node::Below: case Node::Under: break;
        }
        return add(c);
    }

    static bool dependsOnParametersAlone(const Call& c) {
        return !ReadsTexel(c.step) && !c.args.empty() && std::all_of(c.args.begin(), c.args.end(), [](const TileDrift& arg) { return arg.known.has_value(); });
    }
    int rewriteKnown(Call& c) {
        std::vector<Val> values;
        for (const TileDrift& arg : c.args)
            values.push_back(*arg.known);
        c.out.known = c.step.kind == Node::Member ? Val{{values[0].v[c.step.index], 0, 0}, 1} : EvalStep(c.step, values);
        return add(c);
    }
    int rewriteSum(Call& c) {
        inheritWhyNot(c);
        bool underACycle = true;
        for (int way = 0; way < 2; ++way)
            for (int k = 0; k < c.step.size; ++k) {
                c.out.by[way][k] = c.args[0].at(way, k, sizeOf(c.slots[0])) + (c.step.kind == Node::Add ? 1.0f : -1.0f) * c.args[1].at(way, k, sizeOf(c.slots[1]));
                underACycle = underACycle && std::abs(c.out.by[way][k]) <= 0.501f;
            }
        // x - floor(x), how far into a cycle it is: corrected by as much as the floor's own point was.
        if (c.step.kind == Node::Sub && c.args[1].countsCycles && underACycle && c.out.drifts()) {
            PerWay back;
            for (int way = 0; way < 2; ++way)
                for (int k = 0; k < 3; ++k)
                    back[way][k] = -c.out.by[way][k], c.out.by[way][k] = 0;
            return withDrift(add(c), c.step.size, back);
        }
        c.out.countsCycles = c.step.kind == Node::Add && c.args[0].countsCycles && c.args[1].countsCycles;
        return add(c);
    }
    int rewriteProduct(Call& c) {
        const bool divides = c.step.kind == Node::Div;
        // (a parameter of 0 leaves out what can't repeat)
        if (c.args[0].isZero() || (!divides && c.args[1].isZero())) {
            c.out.known = Val{{0, 0, 0}, c.step.size};
            return add(c);
        }
        inheritWhyNot(c);
        if (!c.args[0].drifts() && !c.args[1].drifts())
            return add(c);
        const int drifting = c.args[0].drifts() ? 0 : 1;
        const TileDrift& other = c.args[1 - drifting];
        if (!other.known || (divides && drifting == 1)) {
            cannotRepeat(c, kInProduct);
            return add(c);
        }
        for (int way = 0; way < 2; ++way)
            for (int k = 0; k < c.step.size; ++k) {
                const float factor = other.known->v[other.known->n == 1 ? 0 : k];
                c.out.by[way][k] = c.args[drifting].at(way, k, sizeOf(c.slots[drifting])) * (divides ? 1 / factor : factor);
            }
        return add(c);
    }

    int rewriteCall(Call& c) {
        if (c.step.fn == Node::Mix && c.args[2].known && c.args[2].known->n == 1)
            return rewriteMixByParameter(c);
        inheritWhyNot(c);
        switch (c.step.fn) {
        case Node::Vec:
            for (int way = 0; way < 2; ++way)
                for (int k = 0; k < 3; ++k)
                    c.out.by[way][k] = c.args[k].by[way][0];
            return add(c);
        case Node::Dot: return rewriteDot(c);
        case Node::Floor: return rewriteFloor(c);
        case Node::Sin:
        case Node::Cos: {
            CyclesPerWay cycles = {};
            c.slots[0] = fittedToCycles(c.slots[0], c.args[0], 6.28318531f, cycles);
            return add(c);
        }
        case Node::Rand: return rewriteRand(c);
        case Node::Layers: return rewriteLayers(c);
        case Node::Fbm:
            needKnown(c, 0, "noise of no one size");
            return add(c);
        case Node::Specks:
            needFixed(c, 0, "chips whose size goes on");
            return add(c);
        case Node::Noise:
            needKnown(c, 1, "noise of no one size");
            if (m_to->steps[c.slots[0]].kind != Node::Stock)   // (the shader has the stock's own drift)
                addPointDrift(c);
            return add(c);
        case Node::Wave: return rewriteWave(c);
        case Node::Grains:
        case Node::GrainPoint:
        case Node::GrainEdge: return rewriteGrains(c);
        case Node::Image:
        case Node::ImageCover:
            needFixed(c, 0, "an image, which goes on over the tile");
            return add(c);
        default:
            for (const TileDrift& arg : c.args)
                if (arg.drifts())
                    cannotRepeat(c, "where it is on the tile goes into something else than a pattern");
            return add(c);
        }
    }
    int rewriteMixByParameter(Call& c) {
        const float t = c.args[2].known->v[0];
        if (t == 0 || t == 1) {   // (one of the two alone: the other needn't repeat)
            c.out = c.args[t == 0 ? 0 : 1];
            c.out.known.reset();
            return add(c);
        }
        inheritWhyNot(c);
        for (int way = 0; way < 2; ++way)
            for (int k = 0; k < c.step.size; ++k)
                c.out.by[way][k] = c.args[0].at(way, k, sizeOf(c.slots[0])) * (1 - t) + c.args[1].at(way, k, sizeOf(c.slots[1])) * t;
        return add(c);
    }
    int rewriteDot(Call& c) {
        if (!c.args[0].drifts() && !c.args[1].drifts())
            return add(c);
        const int drifting = c.args[0].drifts() ? 0 : 1;
        const TileDrift& other = c.args[1 - drifting];
        if (!other.known) {
            cannotRepeat(c, kInProduct);
            return add(c);
        }
        for (int way = 0; way < 2; ++way)
            for (int k = 0; k < 3; ++k)
                c.out.by[way][0] += c.args[drifting].by[way][k] * other.known->v[k];
        return add(c);
    }
    int rewriteFloor(Call& c) {
        CyclesPerWay cycles = {};
        c.slots[0] = fittedToCycles(c.slots[0], c.args[0], 1, cycles);
        for (int way = 0; way < 2; ++way)
            for (int k = 0; k < 3; ++k)
                c.out.by[way][k] = float(cycles[way][k]);
        c.out.countsCycles = true;
        return add(c);
    }
    int rewriteRand(Call& c) {
        needFixed(c, 1, "a number for its pattern that goes on");
        if (!c.args[0].drifts())
            return add(c);
        CyclesPerWay cycles = {};
        c.slots[0] = fittedToCycles(c.slots[0], c.args[0], 1, cycles);
        addPeriod(c, cycles);
        return add(c);
    }
    int rewriteLayers(Call& c) {
        needFixed(c, 1, "layers whose thickness goes on");
        if (!c.args[0].drifts())
            return add(c);
        const TileDrift& thickness = c.args[1];
        if (!thickness.known) {
            cannotRepeat(c, "layers of no one thickness");
            return add(c);
        }
        CyclesPerWay cycles = {};
        c.slots[0] = fittedToCycles(c.slots[0], c.args[0], thickness.known->v[0], cycles);
        addPeriod(c, cycles);
        // (of its three values only the layer's number drifts)
        c.out.by[0][0] = float(cycles[0][0]), c.out.by[1][0] = float(cycles[1][0]);
        return add(c);
    }
    // The point is corrected along the wave's own direction.
    int rewriteWave(Call& c) {
        needKnown(c, 1, "a wave of no one length");
        if (!c.args[0].drifts() || !c.out.whyNot.empty())
            return add(c);
        float frequency[3], squared = 0;
        PerWay by = {};
        for (int k = 0; k < 3; ++k)
            frequency[k] = c.args[k + 1].known->v[0], squared += frequency[k] * frequency[k];
        for (int way = 0; way < 2 && squared > 0; ++way) {
            const float* point = c.args[0].by[way];
            const float cycles = point[0] * frequency[0] + point[1] * frequency[1] + point[2] * frequency[2], missing = std::floor(cycles + 0.5f) - cycles;
            for (int k = 0; k < 3; ++k)
                by[way][k] = missing * frequency[k] / squared;
        }
        c.slots[0] = withDrift(c.slots[0], 3, by);
        return add(c);
    }
    // Written with all its optional arguments, then the point's drift, then the surface that grainEdge is cut by.
    int rewriteGrains(Call& c) {
        needFixed(c, 1, "grains whose size goes on");
        std::optional<int> surface;
        if (c.step.fn == Node::GrainEdge)
            surface = c.slots.back(), c.slots.pop_back();
        constexpr float kDefaults[] = {0, 1, 1, 1, -1};   // start, sx, sy, sz, facet
        while (c.slots.size() < 8)
            c.slots.push_back(number(kDefaults[c.slots.size() - 3]));
        addPointDrift(c);
        if (surface)
            c.slots.push_back(*surface);
        return add(c);
    }
};

template <class T>
void CutMargin(std::vector<T>& values, uint32_t width, const BakeOptions::Tile& tile, size_t channels) {
    std::vector<T> out(size_t(tile.pixels) * tile.pixels * channels);
    for (size_t y = 0; y < tile.pixels; ++y)
        std::copy_n(values.begin() + ((y + tile.margin) * width + tile.margin) * channels, tile.pixels * channels, out.begin() + y * tile.pixels * channels);
    values = std::move(out);
}

// Rewrites all of the material that is baked; how far round a texel its maps are drawn from, metres.
float RewriteMaterial(Material::Impl& m, const std::vector<Val>& params, bool detail, float metres, float texel, TileFacing facing) {
    StockFrame stock;
    if (m.stock >= 0)
        stock = StockOf(m, params, {});
    TileRewriter rewriter(m, params, stock, metres, facing);
    float reach = 0;
    for (Material::Impl::Generator& g : m.generators) {
        if (Material::Impl::Placed(g) && g.type != GeneratorType::Flecks)
            continue;   // (a tile is placed nowhere)
        if (g.type == GeneratorType::Branches)
            throw std::runtime_error(m.name + " can't repeat: " + g.name + ": branches");
        if (g.density.program())
            rewriter.rewriteResult(g.density, g.name);
        if (g.type == GeneratorType::Blur)
            reach += std::max(g.radius, texel) + float(SquaresOf(g.radius, texel, {}).side - 1) * texel;   // (its squares whole)
        else if (g.type == GeneratorType::Flecks)
            reach += 0.5f * g.sizeMax * (2.7f + 2.4f * (1 + 3 * g.smear));
    }
    const bool fine = detail && m.fineDetail.on;
    for (size_t i = 0; i < m.lets.size(); ++i) {
        Material::Impl::Let& let = m.lets[i];
        TileDrift drift = rewriter.rewrite(let.expr);
        if (fine)
            for (auto& [which, e] : m.fineDetail.bakedValues)
                if (which == int(i))
                    drift = rewriter.rewrite(e);
        if (let.count == 1)
            rewriter.letDrifts[let.first] = drift;
        else
            for (int k = 0; k < let.count; ++k)
                rewriter.letDrifts[let.first + k].whyNot = drift.whyNot;
    }
    for (Material::Impl::Layer& layer : m.layers) {
        for (Material::Impl::Op& op : layer.ops)
            rewriter.rewriteResult(op.to, layer.name), rewriter.rewriteResult(op.mask, layer.name);
        if (layer.puts)
            rewriter.rewriteResult(layer.over, layer.name);
    }
    if (detail) {
        for (Material::Impl::DetailLayer& d : m.detailLayers)
            rewriter.rewriteResult(d.field, "detail"), rewriter.rewriteResult(d.bakedMask, "detail");
        if (fine)
            rewriter.rewriteResult(m.fineDetail.amount, "fineDetail");
    }
    return reach;
}

// A flat square, `side` texels with its margin, as one chart that fills the atlas to the last texel.
void LayFlat(uint32_t side, uint32_t pixels, float metres, float marginMetres, TileFacing facing, Mesh& mesh, Atlas& atlas) {
    const float texel = metres / float(pixels);
    atlas.width = atlas.height = side;
    atlas.texelsPerUnit = float(pixels) / metres;
    atlas.charts.push_back({.triangles = {0, 3}, .x0 = 0, .y0 = 0, .x1 = int(side), .y1 = int(side)});
    for (const auto& [u, v] : {std::pair{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}}) {
        const float along = -marginMetres + u * float(side) * texel, up = -marginMetres + v * float(side) * texel;
        Vertex corner{{kTileHeight, kTileHeight, kTileHeight}, {0, 0, 0}, {u, v}};
        const auto [alongAxis, upAxis] = SidesOf(facing);
        corner.position[alongAxis] = along, corner.position[upAxis] = up;
        corner.normal[static_cast<int>(facing)] = 1;
        mesh.vertices.push_back(corner);
        atlas.faceUV.push_back({along, up});
    }
    // (x to y is the right-handed way round z, but z to y and x to z are the left-handed ones round x and y)
    mesh.indices = facing == TileFacing::Z ? std::vector<uint32_t>{0, 1, 2, 0, 2, 3} : std::vector<uint32_t>{0, 2, 1, 0, 3, 2};
    mesh.faces.push_back({0, 6});
}

} // namespace

Textures BakeRepeating(const Look& given, const RepeatingTile& square, bool normals, bool height) {
    const auto [metres, pixels, facing, up] = square;
    if (!(metres > 0) || !std::isfinite(metres) || pixels < 4 || pixels > 8192)
        throw std::runtime_error("a tile is metres over 0, and 4 to 8192 pixels");
    auto rewritten = std::make_shared<Material::Impl>(MaterialOf(given));
    // The corrections hold for these parameters only: they become the material's defaults, and the look sets none.
    const std::vector<Val> params = ParamsOf(*rewritten, given);
    rewritten->defaults = params;
    if (!given.transmission)
        for (Material::Impl::Layer& layer : rewritten->layers)
            std::erase_if(layer.ops, [](const Material::Impl::Op& op) { return Material::Impl::OfLight(op.channel); });
    const float texel = metres / float(pixels);
    const float reach = RewriteMaterial(*rewritten, params, given.detail, metres, texel, facing);
    const Material repeating = Material::Of(rewritten);
    Look look = given;
    look.material = &repeating;
    look.params.clear();

    BakeOptions::Tile tile{metres, pixels, static_cast<uint32_t>(std::ceil(reach / texel)) + 2, facing, up.has_value()};
    const float marginMetres = float(tile.margin) * texel;
    tile.images = 2 * static_cast<uint32_t>(std::ceil((marginMetres + kLongestScratch) / metres)) + 1;
    const uint32_t side = pixels + 2 * tile.margin;
    Mesh mesh;
    Atlas atlas;
    LayFlat(side, pixels, metres, marginMetres, facing, mesh, atlas);

    BakeOptions options;
    options.intrinsic = true, options.tile = tile, options.height = height, options.name = "tile";
    if (up)
        options.weathering = {.up = *up, .rain = *up, .sun = *up};
    Textures out = BakeLaidOut(mesh, atlas, look, options, normals);
    for (Image* image : {&out.albedo, &out.pbr, &out.masks, &out.normal, &out.filmOrGrowth, &out.transmission})
        if (!image->rgba.empty())
            CutMargin(image->rgba, side, tile, 4), image->width = image->height = pixels;
    if (!out.height.values.empty())
        CutMargin(out.height.values, side, tile, 1), out.height.width = out.height.height = pixels;
    return out;
}

} // namespace patina
