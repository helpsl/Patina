// A look as a texture that repeats: its material rewritten so that everything it looks up by where it is goes on at one
// edge of the tile from the opposite one, then baked as a flat square with a margin round it, which is cut off again.
//
// A tile is a square of a flat part. Each value in an expression is followed by how far it has gone on where the tile
// ends (Moves): the position by the tile's size, a map not at all, a sum by its terms'. What comes out must have gone on
// by nothing. A pattern takes care of that itself, over a grid that fits the tile (gpu/shaders/repeat.glsl); what counts
// cycles (floor, layers, waves, sines) is given a point moved by what is left over of a whole one. All of it is written
// as ordinary expressions with parameters of their own, so each of the bakes does it the same way.

#include "bake_inputs.hpp"
#include "expr_program.hpp"
#include "plan.hpp"
#include "threads.hpp"

#include <patina/occluders.hpp>

#include <cmath>
#include <numeric>
#include <optional>
#include <stdexcept>

namespace patina {

using namespace detail;

// (c_api.cpp has the two ways to bake)
Textures BakeAnywhere(const Mesh& mesh, const Atlas& atlas, const Look& look, const BakeOptions& options, bool normals);

namespace {

using Node = Expr::Node;
using Program = Expr::Program;
constexpr float kStill = 1e-5f;
// How far off the origin the tile lies, metres: on it, it would lie just where one cell of every grid ends and the next
// begins, and the last bits of a number would say in which a texel is.
constexpr float kOff = 0.0123457f;

struct Moves {
    float by[2][3] = {};            // at the tile's far edges, along x and along z
    std::optional<Val> known;       // it hangs on parameters alone
    bool whole = false;             // cycles counted (floor's, a layer's number)
    std::string stuck;              // it can't repeat: why

    float at(int way, int k, int size) const { return by[way][size == 1 ? 0 : k]; }
    bool on() const {
        for (const auto& way : by)
            for (const float x : way)
                if (std::abs(x) > kStill)
                    return true;
        return false;
    }
};

class Rewriter {
public:
    Rewriter(Material::Impl& m, const std::vector<Val>& params, const StockFrame* stock, float tile)
      : lets(m.letCount), m(m), m_params(params), m_stock(stock), m_tile(tile) { }

    // `e` rewritten in place; how it moves.
    Moves write(Expr& e) {
        const Program* from = e.program();
        if (!from)
            return {};
        m_to = std::make_shared<Program>();
        m_text = &e.text();
        std::vector<int> slot;
        std::vector<Moves> moves;
        for (const Program::Step& s : from->steps) {
            std::vector<int> args;
            std::vector<Moves> of;
            for (int k = 0; k < s.argCount; ++k)
                args.push_back(slot[from->args[s.firstArg + k]]), of.push_back(moves[from->args[s.firstArg + k]]);
            Moves out;
            slot.push_back(step(s, args, of, out));
            moves.push_back(std::move(out));
        }
        // (an expression's value is its last step's)
        if (slot.back() != int(m_to->steps.size()) - 1)
            slot.back() = add(Node::Add, Node::Smooth, m_to->steps[slot.back()].size, {slot.back(), number(0)});
        e = Expr::Of(m_to, e.text());
        return moves.back();
    }
    // One that ends up in the texture, or in a map.
    void finish(Expr& e, const std::string& where) {
        const Moves out = write(e);
        const std::string why = !out.stuck.empty() ? out.stuck : out.on() ? Stuck("a value that goes on across the tile") : "";
        if (!why.empty())
            throw std::runtime_error(m.name + " can't repeat: " + where + ": " + why);
    }

    std::vector<Moves> lets;

private:
    Material::Impl& m;
    const std::vector<Val>& m_params;
    const StockFrame* m_stock;
    float m_tile;
    std::shared_ptr<Program> m_to;
    const std::string* m_text = nullptr;

    std::string Stuck(const std::string& what) const {
        return what + ", in \"" + (m_text->size() > 120 ? m_text->substr(0, 117) + "..." : *m_text) + "\"";
    }
    int add(Node::Kind kind, Node::Fn fn, int size, const std::vector<int>& args, int index = 0, double value = 0) {
        m_to->steps.push_back({kind, fn, static_cast<uint8_t>(size), static_cast<uint8_t>(args.size()), index, static_cast<int>(m_to->args.size()), value});
        m_to->args.insert(m_to->args.end(), args.begin(), args.end());
        return static_cast<int>(m_to->steps.size()) - 1;
    }
    int number(double v) { return add(Node::Const, Node::Smooth, 1, {}, 0, v); }
    // A parameter of its own: read by a shader, not written into it, so that it stays the same whatever the size.
    int parameter(const float* v, int size) {
        Val val{{0, 0, 0}, static_cast<uint8_t>(size)};
        std::copy(v, v + size, val.v);
        m.defaults.push_back(val);
        m.params.push_back({"(tile " + std::to_string(m.params.size()) + ")", std::vector<double>(v, v + size)});
        return add(Node::Param, Node::Smooth, size, {}, static_cast<int>(m.params.size()) - 1);
    }
    int along(int way) {
        return add(Node::Member, Node::Smooth, 1, {add(Node::Position, Node::Smooth, 3, {})}, way ? 2 : 0);
    }
    // The value in `slot` moved evenly over the tile, by so much at its far edges.
    int moved(int slot, int size, const float by[2][3]) {
        for (int way = 0; way < 2; ++way) {
            float a[3] = {};
            bool some = false;
            for (int k = 0; k < size; ++k)
                a[k] = by[way][k] / m_tile, some = some || std::abs(by[way][k]) > 1e-9f;
            if (some)
                slot = add(Node::Add, Node::Smooth, size, {slot, add(Node::Mul, Node::Smooth, size, {parameter(a, size), along(way)})});
        }
        return slot;
    }
    // Moved so that it goes on by whole times `unit`; `times`: how many.
    int whole(int slot, const Moves& of, int size, float unit, int times[2][3]) {
        float by[2][3] = {};
        for (int way = 0; way < 2; ++way)
            for (int k = 0; k < size; ++k) {
                times[way][k] = static_cast<int>(std::floor(of.at(way, k, size) / unit + 0.5f));
                by[way][k] = float(times[way][k]) * unit - of.at(way, k, size);
            }
        return moved(slot, size, by);
    }

    int step(const Program::Step& s, std::vector<int> a, const std::vector<Moves>& of, Moves& out) {
        const auto same = [&] { return add(s.kind, s.fn, s.size, a, s.index, s.value); };
        const auto stuck = [&](const char* why) {
            if (out.stuck.empty())
                out.stuck = Stuck(why);
        };
        const auto size = [&](size_t k) { return int(m_to->steps[a[k]].size); };
        const auto still = [&](size_t k) { return !of[k].on() && of[k].stuck.empty(); };
        // Of parameters alone: as it is.
        const bool texel = s.kind == Node::Call && (s.fn == Node::Fbm || s.fn == Node::Specks || s.fn == Node::Noise || s.fn == Node::Wave || s.fn == Node::Inside || s.fn == Node::Line);
        bool known = !a.empty() && !texel;
        for (const Moves& x : of)
            known = known && x.known;
        if (known) {
            std::vector<Val> values;
            for (const Moves& x : of)
                values.push_back(*x.known);
            if (s.kind == Node::Member)
                out.known = Val{{values[0].v[s.index], 0, 0}, 1};
            else
                out.known = EvalStep(s, values);
            return same();
        }
        const auto nothing = [&](size_t k) {   // (a parameter that is 0: what it multiplies is not there)
            return of[k].known && std::all_of(of[k].known->v, of[k].known->v + of[k].known->n, [](float v) { return v == 0; });
        };
        // What can't repeat stays so, but where nothing is left of it.
        const auto spread = [&] {
            for (const Moves& x : of)
                if (out.stuck.empty())
                    out.stuck = x.stuck;
        };
        switch (s.kind) {
        case Node::Const: out.known = Val{{static_cast<float>(s.value), 0, 0}, 1}; return same();
        case Node::Param: out.known = m_params[s.index]; return same();
        case Node::Position: out.by[0][0] = out.by[1][2] = m_tile; return same();
        case Node::Uv: out.by[0][0] = out.by[1][1] = m_tile; return same();
        case Node::Stock:
            for (int k = 0; k < 3; ++k)
                out.by[0][k] = m_stock->turn[3 * k] * m_tile * m_stock->scale, out.by[1][k] = m_stock->turn[3 * k + 2] * m_tile * m_stock->scale;
            return same();
        case Node::Let: out = lets[s.index]; return same();
        case Node::Map: case Node::Normal: case Node::StockNormal: case Node::Below: case Node::Under: return same();
        case Node::Member:
            spread();
            out.by[0][0] = of[0].by[0][s.index], out.by[1][0] = of[0].by[1][s.index];
            return same();
        case Node::Neg:
            spread();
            for (int way = 0; way < 2; ++way)
                for (int k = 0; k < 3; ++k)
                    out.by[way][k] = -of[0].by[way][k];
            return same();
        case Node::Add:
        case Node::Sub: {
            spread();
            bool little = true;
            for (int way = 0; way < 2; ++way)
                for (int k = 0; k < s.size; ++k) {
                    out.by[way][k] = of[0].at(way, k, size(0)) + (s.kind == Node::Add ? 1.0f : -1.0f) * of[1].at(way, k, size(1));
                    little = little && std::abs(out.by[way][k]) <= 0.501f;
                }
            // How far into a cycle it is (x - floor(x)): what the count was moved by, so is this.
            if (s.kind == Node::Sub && of[1].whole && little && out.on()) {
                float back[2][3];
                for (int way = 0; way < 2; ++way)
                    for (int k = 0; k < 3; ++k)
                        back[way][k] = -out.by[way][k], out.by[way][k] = 0;
                return moved(same(), s.size, back);
            }
            out.whole = s.kind == Node::Add && of[0].whole && of[1].whole;
            return same();
        }
        case Node::Mul:
        case Node::Div: {
            if (nothing(0) || (s.kind == Node::Mul && nothing(1))) {
                out.known = Val{{0, 0, 0}, s.size};
                return same();
            }
            spread();
            if (!of[0].on() && !of[1].on())
                return same();
            const int k0 = of[0].on() ? 0 : 1;
            if (!of[1 - k0].known || (s.kind == Node::Div && k0 == 1)) {
                stuck("where it is on the tile goes into a product");
                return same();
            }
            const Val& times = *of[1 - k0].known;
            for (int way = 0; way < 2; ++way)
                for (int k = 0; k < s.size; ++k) {
                    const float t = times.v[times.n == 1 ? 0 : k];
                    out.by[way][k] = of[k0].at(way, k, size(k0)) * (s.kind == Node::Div ? 1 / t : t);
                }
            return same();
        }
        case Node::Call: break;
        }

        if (s.fn == Node::Mix && of[2].known && of[2].known->n == 1) {   // (of parameters: a choice, or a sum)
            const float t = of[2].known->v[0];
            if (t == 0 || t == 1) {
                out = of[t == 0 ? 0 : 1];
                out.known.reset();
                return same();
            }
            spread();
            for (int way = 0; way < 2; ++way)
                for (int k = 0; k < s.size; ++k)
                    out.by[way][k] = of[0].at(way, k, size(0)) * (1 - t) + of[1].at(way, k, size(1)) * t;
            return same();
        }
        spread();
        const auto pointMoves = [&] {   // (over the tile: two points more)
            for (int way = 0; way < 2; ++way)
                a.push_back(parameter(of[0].by[way], 3));
        };
        const auto constant = [&](size_t from, const char* why) {
            for (size_t k = from; k < of.size(); ++k)
                if (!of[k].known)
                    stuck(why);
        };
        int times[2][3] = {};
        switch (s.fn) {
        case Node::Vec:
            for (int way = 0; way < 2; ++way)
                for (int k = 0; k < 3; ++k)
                    out.by[way][k] = of[k].by[way][0];
            return same();
        case Node::Dot: {
            if (!of[0].on() && !of[1].on())
                return same();
            const int k0 = of[0].on() ? 0 : 1;
            if (!of[1 - k0].known) {
                stuck("where it is on the tile goes into a product");
                return same();
            }
            for (int way = 0; way < 2; ++way)
                for (int k = 0; k < 3; ++k)
                    out.by[way][0] += of[k0].by[way][k] * of[1 - k0].known->v[k];
            return same();
        }
        case Node::Floor:
            a[0] = whole(a[0], of[0], size(0), 1, times);
            for (int way = 0; way < 2; ++way)
                for (int k = 0; k < 3; ++k)
                    out.by[way][k] = float(times[way][k]);
            out.whole = true;
            return same();
        case Node::Sin:
        case Node::Cos:
            a[0] = whole(a[0], of[0], size(0), 6.28318531f, times);
            return same();
        case Node::Rand: {
            if (!still(1))
                stuck("a number for its pattern that goes on");
            if (!of[0].on())
                return same();
            a[0] = whole(a[0], of[0], 1, 1, times);
            const float every = static_cast<float>(std::gcd(times[0][0], times[1][0]));
            a.push_back(parameter(&every, 1));
            return same();
        }
        case Node::Layers: {
            if (!still(1) || !still(2) || !still(3))
                stuck("layers whose thickness goes on");
            if (!of[0].on())
                return same();
            if (!of[1].known) {
                stuck("layers of no one thickness");
                return same();
            }
            a[0] = whole(a[0], of[0], 1, of[1].known->v[0], times);
            const float every = static_cast<float>(std::gcd(times[0][0], times[1][0]));
            a.push_back(parameter(&every, 1));
            out.by[0][0] = float(times[0][0]), out.by[1][0] = float(times[1][0]);
            return same();   // (its second and third: how far up it, how thick)
        }
        case Node::Fbm:
            constant(0, "noise of no one size");
            return same();
        case Node::Specks:
            for (size_t k = 0; k < of.size(); ++k)
                if (!still(k))
                    stuck("chips whose size goes on");
            return same();
        case Node::Noise:
            constant(1, "noise of no one size");
            if (m_to->steps[a[0]].kind != Node::Stock)   // (that one is known to the shader)
                pointMoves();
            return same();
        case Node::Wave: {
            constant(1, "a wave of no one length");
            if (!of[0].on() || !out.stuck.empty())
                return same();
            // The point, moved along the wave's own way until so many cycles go into the tile.
            float f[3], along = 0, by[2][3] = {};
            for (int k = 0; k < 3; ++k)
                f[k] = of[k + 1].known->v[0], along += f[k] * f[k];
            for (int way = 0; way < 2 && along > 0; ++way) {
                const float cycles = of[0].by[way][0] * f[0] + of[0].by[way][1] * f[1] + of[0].by[way][2] * f[2], left = std::floor(cycles + 0.5f) - cycles;
                for (int k = 0; k < 3; ++k)
                    by[way][k] = left * f[k] / along;
            }
            a[0] = moved(a[0], 3, by);
            return same();
        }
        case Node::Grains:
        case Node::GrainPoint:
        case Node::GrainEdge: {
            for (size_t k = 1; k < of.size(); ++k)
                if (!still(k))
                    stuck("grains whose size goes on");
            // (all its arguments written out, then the two points, then the surface it is cut by)
            std::optional<int> surface;
            if (s.fn == Node::GrainEdge)
                surface = a.back(), a.pop_back();
            for (const float rest[] = {0, 1, 1, 1, -1}; a.size() < 8;)
                a.push_back(number(rest[a.size() - 3]));
            pointMoves();
            if (surface)
                a.push_back(*surface);
            return same();
        }
        default:
            for (size_t k = 0; k < of.size(); ++k)
                if (of[k].on())
                    stuck("where it is on the tile goes into something else than a pattern");
            return same();
        }
    }
};

template <class T>
void Cut(std::vector<T>& values, uint32_t width, const BakeOptions::Tile& tile, size_t each) {
    std::vector<T> out(size_t(tile.pixels) * tile.pixels * each);
    for (size_t y = 0; y < tile.pixels; ++y)
        std::copy_n(values.begin() + ((y + tile.margin) * width + tile.margin) * each, tile.pixels * each, out.begin() + y * tile.pixels * each);
    values = std::move(out);
}

} // namespace

Textures BakeRepeating(const Look& given, float metres, uint32_t pixels, bool normals, bool height) {
    if (!(metres > 0) || !std::isfinite(metres) || pixels < 4 || pixels > 8192)
        throw std::runtime_error("a tile is metres over 0, and 4 to 8192 pixels");
    const Material* material = given.material ? given.material : Material::Builtin("worn_paint");
    auto made = std::make_shared<Material::Impl>(material->impl());
    Material::Impl& m = *made;
    // (the look's parameters are its defaults now: what is rewritten hangs on them)
    const std::vector<Val> params = ParamsOf(m, given);
    m.defaults = params;
    StockFrame stock;
    if (m.stock >= 0)
        stock = StockOf(m, params, {});
    Rewriter to(m, params, &stock, metres);
    float reach = 0;   // how far round a texel its maps are drawn from
    const float texel = metres / float(pixels);
    for (Material::Impl::Generator& g : m.generators) {
        if (Material::Impl::Placed(g) && g.type != "flecks")
            continue;   // (not in a tile, which is nowhere)
        if (g.type == "branches")
            throw std::runtime_error(m.name + " can't repeat: " + g.name + ": branches");
        if (g.density.program())
            to.finish(g.density, g.name);
        if (g.type == "blur")
            reach += std::max(g.radius, texel);
        else if (g.type == "flecks")
            reach += 0.5f * g.sizeMax * (2.7f + 2.4f * (1 + 3 * g.smear));
    }
    const bool fine = given.detail && m.fine.on;
    for (size_t i = 0; i < m.lets.size(); ++i) {
        Material::Impl::Let& let = m.lets[i];
        Moves moves = to.write(let.expr);
        if (fine)
            for (auto& [which, e] : m.fine.standIns)
                if (which == int(i))
                    moves = to.write(e);
        for (int k = 0; k < let.count; ++k)
            to.lets[let.first + k] = let.count == 1 ? moves : Moves{};
        if (let.count > 1)
            to.lets[let.first].stuck = to.lets[let.first + 1].stuck = moves.stuck;
    }
    for (Material::Impl::Layer& layer : m.layers)
        for (Material::Impl::Op& op : layer.ops)
            to.finish(op.to, layer.name), to.finish(op.mask, layer.name);
    if (given.detail) {
        for (Material::Impl::DetailLayer& d : m.detailLayers)
            to.finish(d.field, "detail"), to.finish(d.others, "detail");
        if (fine)
            to.finish(m.fine.amount, "fine");
    }
    Look look = given;
    const Material repeating = Material::Of(made);
    look.material = &repeating;
    look.params.clear();

    // The square, lying flat with its margin, one chart to the last texel.
    BakeOptions::Tile tile{metres, pixels, static_cast<uint32_t>(std::ceil(reach / texel)) + 2, 1};
    const float over = float(tile.margin) * texel;
    tile.images = 2 * static_cast<uint32_t>(std::ceil((over + 0.04f) / metres)) + 1;   // (a scratch is under 39 mm)
    const uint32_t side = pixels + 2 * tile.margin;
    Mesh mesh;
    Atlas atlas;
    atlas.width = atlas.height = side;
    atlas.texelsPerUnit = float(pixels) / metres;
    atlas.charts.push_back({.triangles = {0, 3}, .x0 = 0, .y0 = 0, .x1 = int(side), .y1 = int(side)});
    for (const auto& [u, v] : {std::pair{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}}) {
        const float x = -over + u * float(side) * texel, z = -over + v * float(side) * texel;
        mesh.vertices.push_back({{x, kOff, z}, {0, 1, 0}, {u, v}});
        atlas.faceUV.push_back({x, z});
    }
    mesh.indices = {0, 2, 1, 0, 3, 2};
    mesh.faces.push_back({0, 6});

    BakeOptions options;
    options.neutral = true, options.tile = tile, options.height = height, options.name = "tile";
    Textures out = BakeAnywhere(mesh, atlas, look, options, normals);
    for (Image* image : {&out.albedo, &out.pbr, &out.masks, &out.normal, &out.extra})
        if (!image->rgba.empty())
            Cut(image->rgba, side, tile, 4), image->width = image->height = pixels;
    if (!out.height.values.empty())
        Cut(out.height.values, side, tile, 1), out.height.width = out.height.height = pixels;
    return out;
}

} // namespace patina
