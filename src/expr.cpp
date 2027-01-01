#include "expr_program.hpp"

#include "bands.hpp"
#include "images.hpp"
#include "shared_shaders.hpp"
#include "surface.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <optional>
#include <stdexcept>

namespace patina::detail {

namespace {

using Node = Expr::Node;
using NodeP = std::shared_ptr<const Node>;

[[noreturn]] void Fail(const std::string& text, size_t at, const std::string& what) {
    throw std::runtime_error("\"" + text + "\" at " + std::to_string(at) + ": " + what);
}

struct FnInfo {
    const char* name;
    Node::Fn fn;
    int minArgs, maxArgs;
};
constexpr FnInfo kFunctions[] = {
    {"smooth", Node::Smooth, 3, 3}, {"mix", Node::Mix, 3, 3},   {"clamp01", Node::Clamp01, 1, 1},
    {"min", Node::Min, 2, 8},       {"max", Node::Max, 2, 8},   {"abs", Node::Abs, 1, 1},
    {"sqrt", Node::Sqrt, 1, 1},     {"pow", Node::Pow, 2, 2},   {"floor", Node::Floor, 1, 1},
    {"sin", Node::Sin, 1, 1},       {"cos", Node::Cos, 1, 1}, // radians
    // fbm(frequency, octaves, salt [, sx, sy, sz]): octaves of value noise at
    // the texel's position (scaled per axis: stretched streaks), 0..1
    {"fbm", Node::Fbm, 3, 6},
    // specks(cell, density, salt): scattered chips, as (depth, big)
    {"specks", Node::Specks, 3, 3},
    // The nodes of a solid (stone, wood, a laminate, a casting): functions of any 3D point an
    // expression works out, not only the texel's, and of nothing of the part (its seed neither),
    // so parts cut from one block carry on each other's pattern.
    {"vec", Node::Vec, 3, 3},
    {"dot", Node::Dot, 2, 2},
    {"atan2", Node::Atan2, 2, 2},
    // rand(x, salt): a value 0..1 of its own for each whole number (floor(x))
    {"rand", Node::Rand, 2, 2},
    // layers(z, thickness, vary, salt): layers laid one on another along z (LayerAt, noise.glsl), as
    // (index, how far up it 0..1, its thickness)
    {"layers", Node::Layers, 4, 4},
    // noise(p, frequency, octaves, salt): fbm at p
    {"noise", Node::Noise, 4, 4},
    // wave(p, fx, fy, fz): a cosine, -1 to 1, of (fx, fy, fz) cycles a metre along the axes at p, faded to 0
    // where the texels can't hold it (as fbm's octaves): what a sine drawn directly turns into moire
    {"wave", Node::Wave, 4, 4},
    // inside(d [, rate]): the share of the texel on the near side of an edge d metres away; line(d, width [, rate]): that
    // a line covers (EdgeOver and LineOver, noise.glsl)
    {"inside", Node::Inside, 1, 2},
    {"line", Node::Line, 2, 3},
    // grains(p, size, salt [, start [, sx, sy, sz, facet]]): crystals or cells grown until they meet
    // (GrainAt, noise.glsl), as (edge, time, id); grainPoint(the same): p from the nucleus of the grain
    // it is in, along the grain's own axes
    {"grains", Node::Grains, 3, 8},
    {"grainPoint", Node::GrainPoint, 3, 8},
    // grainEdge(the same): metres to the grain's border, along the surface (GrainEdge, noise.glsl)
    {"grainEdge", Node::GrainEdge, 3, 8},
    // image(name, x, y, width): the colour of an image of the host's, `width` metres across, x and y metres from its middle
    // (y up); imageCover(the same): its alpha, 0 outside it (ImageOver, image.glsl)
    {"image", Node::Image, 3, 3},
    {"imageCover", Node::ImageCover, 3, 3},
};

bool Solid(Node::Fn fn) { return fn >= Node::Vec; }

float Worked(const Node& n);

// What is made of numbers alone, as its number, and a product with 1 as what it multiplies: before a graphics driver does
// it, and then finds another order for the rest.
NodeP Folded(NodeP n) {
    const auto number = [](const NodeP& a) { return a->kind == Node::Const; };
    if (n->size != 1 || (n->kind == Node::Call && n->fn > Node::Cos) || !std::all_of(n->args.begin(), n->args.end(), number)) {
        if (n->kind == Node::Mul)
            for (const int k : {0, 1})
                if (number(n->args[k]) && static_cast<float>(n->args[k]->value) == 1.0f && n->args[1 - k]->size == n->size)
                    return n->args[1 - k];
        return n;
    }
    const float value = Worked(*n);
    if (!std::isfinite(value))
        return n;
    auto out = std::make_shared<Node>();
    out->kind = Node::Const;
    out->value = value;
    return out;
}

class Parser {
public:
    Parser(const std::string& text, const ExprNames& names)
      : m_text(text), m_names(names) { }

    NodeP parse() {
        NodeP n = sum();
        skip();
        if (m_at != m_text.size())
            Fail(m_text, m_at, "unexpected '" + std::string(1, m_text[m_at]) + "'");
        return n;
    }

private:
    void skip() {
        while (m_at < m_text.size() && std::isspace(static_cast<unsigned char>(m_text[m_at])))
            ++m_at;
    }
    bool eat(char c) {
        skip();
        if (m_at < m_text.size() && m_text[m_at] == c) {
            ++m_at;
            return true;
        }
        return false;
    }
    std::string ident() {
        skip();
        const size_t start = m_at;
        while (m_at < m_text.size() && (std::isalnum(static_cast<unsigned char>(m_text[m_at])) || m_text[m_at] == '_'))
            ++m_at;
        if (start == m_at)
            Fail(m_text, m_at, "a name expected");
        return m_text.substr(start, m_at - start);
    }

    NodeP binary(Node::Kind kind, NodeP a, NodeP b) {
        if (a->size != b->size && a->size != 1 && b->size != 1)
            Fail(m_text, m_at, "sizes " + std::to_string(a->size) + " and " + std::to_string(b->size) + " do not match");
        if (a->size == 2 || b->size == 2)
            Fail(m_text, m_at, "a pair (specks) must be unpacked by a let first");
        // A colour times several numbers: the numbers' product first. (A graphics driver does it in that order whatever is
        // written, for one product less a component: so all do.)
        if (kind == Node::Mul && a->size != b->size) {
            const NodeP& colour = a->size > 1 ? a : b;
            const NodeP& by = a->size > 1 ? b : a;
            if (colour->kind == Node::Mul && colour->args[0]->size != colour->args[1]->size) {
                const bool first = colour->args[0]->size > 1;
                return binary(Node::Mul, colour->args[first ? 0 : 1], binary(Node::Mul, colour->args[first ? 1 : 0], by));
            }
        }
        auto n = std::make_shared<Node>();
        n->kind = kind;
        n->size = std::max(a->size, b->size);
        n->args = {std::move(a), std::move(b)};
        return Folded(std::move(n));
    }

    NodeP sum() {
        NodeP n = product();
        for (;;) {
            if (eat('+'))
                n = binary(Node::Add, n, product());
            else if (eat('-'))
                n = binary(Node::Sub, n, product());
            else
                return n;
        }
    }
    NodeP product() {
        NodeP n = unary();
        for (;;) {
            if (eat('*'))
                n = binary(Node::Mul, n, unary());
            else if (eat('/'))
                n = binary(Node::Div, n, unary());
            else
                return n;
        }
    }
    NodeP unary() {
        if (eat('-')) {
            NodeP a = unary();
            auto n = std::make_shared<Node>();
            n->kind = Node::Neg;
            n->size = a->size;
            n->args = {std::move(a)};
            return Folded(std::move(n));
        }
        NodeP n = primary();
        while (eat('.')) {
            const size_t at = m_at;
            const std::string c = ident();
            const int k = (c == "x" || c == "r" || c == "u") ? 0 : (c == "y" || c == "g" || c == "v") ? 1
                        : (c == "z" || c == "b") ? 2 : -1;
            if (k < 0 || n->size < 2 || k >= n->size)
                Fail(m_text, at, "." + c + " needs a colour or vector and x, y, z (r, g, b; u, v of uv)");
            auto m = std::make_shared<Node>();
            m->kind = Node::Member;
            m->index = k;
            m->args = {std::move(n)};
            n = std::move(m);
        }
        return n;
    }
    NodeP primary() {
        skip();
        if (m_at >= m_text.size())
            Fail(m_text, m_at, "unexpected end");
        const char c = m_text[m_at];
        auto n = std::make_shared<Node>();
        if (eat('(')) {
            NodeP inner = sum();
            if (!eat(')'))
                Fail(m_text, m_at, "')' expected");
            return inner;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) || c == '.') {
            char* end = nullptr;
            n->kind = Node::Const;
            n->value = std::strtod(m_text.c_str() + m_at, &end);
            m_at = static_cast<size_t>(end - m_text.c_str());
            return n;
        }
        if (eat('$')) {
            const size_t at = m_at;
            const std::string name = ident();
            for (size_t i = 0; i < m_names.params.size(); ++i)
                if (m_names.params[i] == name) {
                    n->kind = Node::Param;
                    n->index = static_cast<int>(i);
                    n->size = m_names.paramSizes[i];
                    return n;
                }
            Fail(m_text, at, "no parameter $" + name);
        }
        const size_t at = m_at;
        const std::string name = ident();
        if (eat('('))
            return call(name, at);
        if (name == "below") {
            if (!m_names.belowSize)
                Fail(m_text, at, "`below` (the channel so far) is only in a layer");
            n->kind = Node::Below;
            n->size = static_cast<uint8_t>(m_names.belowSize);
            return n;
        }
        const char* under[] = {"underAlbedo", "underRoughness", "underMetalness", "underHeight"};
        for (int i = 0; i < 4; ++i)
            if (name == under[i]) {
                if (!m_names.belowSize)
                    Fail(m_text, at, name + " (as the layer found it) is only in a layer");
                n->kind = Node::Under;
                n->index = i;
                n->size = i == 0 ? 3 : 1;
                return n;
            }
        if (!m_names.texel)
            Fail(m_text, at, name + ": only parameters and numbers here");
        if (name == "position" || name == "normal") {
            n->kind = name == "position" ? Node::Position : Node::Normal;
            n->size = 3;
            return n;
        }
        if (name == "stock" || name == "stockNormal") {
            if (!m_names.stock)
                Fail(m_text, at, name + ": the material has no \"stock\"");
            n->kind = name == "stock" ? Node::Stock : Node::StockNormal;
            n->size = 3;
            return n;
        }
        if (name == "uv") {
            n->kind = Node::Uv;
            n->size = 2;
            return n;
        }
        // the latest let of that name, then a map
        for (size_t i = m_names.lets.size(); i-- > 0;)
            if (m_names.lets[i] == name) {
                n->kind = Node::Let;
                n->index = static_cast<int>(i);
                n->size = m_names.letSizes[i];
                return n;
            }
        for (size_t i = 0; i < m_names.maps.size(); ++i)
            if (m_names.maps[i] == name) {
                n->kind = Node::Map;
                n->index = static_cast<int>(i);
                return n;
            }
        Fail(m_text, at, "no map or let named " + name);
    }
    NodeP call(const std::string& name, size_t at) {
        const FnInfo* info = nullptr;
        for (const FnInfo& f : kFunctions)
            if (name == f.name)
                info = &f;
        if (!info)
            Fail(m_text, at, "no function " + name);
        auto n = std::make_shared<Node>();
        n->kind = Node::Call;
        n->fn = info->fn;
        if (n->fn == Node::Image || n->fn == Node::ImageCover) {
            n->index = imageNamed(name);
            if (!eat(','))
                Fail(m_text, m_at, name + " takes an image's name, then x, y and its width");
        }
        if (!eat(')')) {
            do
                n->args.push_back(sum());
            while (eat(','));
            if (!eat(')'))
                Fail(m_text, m_at, "')' expected");
        }
        const int count = static_cast<int>(n->args.size());
        if (count < info->minArgs || count > info->maxArgs)
            Fail(m_text, at, name + " takes " + std::to_string(info->minArgs) +
                                 (info->maxArgs > info->minArgs ? "-" + std::to_string(info->maxArgs) : "") + " arguments");
        if ((info->fn == Node::Fbm || info->fn == Node::Specks) && !m_names.texel)
            Fail(m_text, at, name + " needs a texel: not here");
        if (info->fn == Node::Fbm && count != 3 && count != 6)
            Fail(m_text, at, "fbm takes 3 arguments, or 6 with the axes' scales");
        if (Solid(info->fn))
            return solid(std::move(n), name, at);
        uint8_t size = 1;
        for (const NodeP& a : n->args) {
            if (a->size == 2)
                Fail(m_text, at, "a pair (specks) must be unpacked by a let first");
            if (a->size != 1 && size != 1 && a->size != size)
                Fail(m_text, at, name + ": sizes do not match");
            size = std::max(size, a->size);
        }
        if (info->fn == Node::Fbm || info->fn == Node::Specks) {
            for (const NodeP& a : n->args)
                if (a->size != 1)
                    Fail(m_text, at, name + " takes numbers");
            size = info->fn == Node::Specks ? 2 : 1;
        }
        n->size = size;
        return Folded(std::move(n));
    }
    int imageNamed(const std::string& function) {
        skip();
        const size_t at = m_at;
        const std::string name = ident();
        for (size_t i = 0; i < m_names.images.size(); ++i)
            if (m_names.images[i] == name)
                return static_cast<int>(i);
        Fail(m_text, at, function + ": no \"" + name + "\" in the material's \"images\"");
    }
    // The solid nodes' arguments: points (3) and numbers, each in its place.
    NodeP solid(std::shared_ptr<Node> n, const std::string& name, size_t at) {
        const size_t count = n->args.size();
        const bool grains = n->fn == Node::Grains || n->fn == Node::GrainPoint || n->fn == Node::GrainEdge;
        if (grains && count > 4 && count != 8)
            Fail(m_text, at, name + " takes 3 arguments, 4 with the start, or 8 with the shape and the facet");
        const size_t points = n->fn == Node::Dot ? 2 : n->fn == Node::Noise || n->fn == Node::Wave || grains ? 1 : 0;
        for (size_t i = 0; i < count; ++i)
            if (n->args[i]->size != (i < points ? 3 : 1))
                Fail(m_text, at, name + ": a " + (i < points ? "point (3 numbers)" : "number") + " expected as argument " +
                                     std::to_string(i + 1));
        if ((n->fn == Node::Noise || n->fn == Node::Wave || n->fn == Node::Inside || n->fn == Node::Line || n->fn == Node::GrainEdge ||
             n->fn == Node::Image || n->fn == Node::ImageCover) && !m_names.texel)
            Fail(m_text, at, name + " needs a texel: not here");
        n->size = n->fn == Node::Vec || n->fn == Node::Layers || n->fn == Node::Image || (grains && n->fn != Node::GrainEdge) ? 3 : 1;
        if (n->fn == Node::GrainEdge) {   // (last, unwritten: the surface it is cut by)
            auto normal = std::make_shared<Node>();
            normal->kind = m_names.stock ? Node::StockNormal : Node::Normal;
            normal->size = 3;
            n->args.push_back(std::move(normal));
        }
        return n;
    }

    const std::string& m_text;
    const ExprNames& m_names;
    size_t m_at = 0;
};

inline float At(const Val& v, int k) { return v.v[v.n == 1 ? 0 : k]; }

} // namespace

namespace {

using shared::vec3;

vec3 At3(const Val& v) { return {v.v[0], v.v[1], v.v[2]}; }
void Put(Val& out, const vec3& v) { out.v[0] = v.x, out.v[1] = v.y, out.v[2] = v.z; }
uint64_t Whole(const Val& v) { return static_cast<uint64_t>(v.v[0]); }

// (nodes.glsl's StockTurned)
vec3 StockTurned(const StockFrame& s, const vec3& v) {
    const float* t = s.turn;
    return {t[0] * v.x + t[1] * v.y + t[2] * v.z, t[3] * v.x + t[4] * v.y + t[5] * v.z, t[6] * v.x + t[7] * v.y + t[8] * v.z};
}

// Metres a texel, the share one sample covers (0: no texel).
float TexelOf(const ExprContext& c) {
    const int chart = c.maps && !c.maps->chartTexel.empty() ? c.maps->chart[c.index] : -1;
    return chart >= 0 ? c.maps->chartTexel[chart] / static_cast<float>(c.samples) : 0.0f;
}
// The same for noise (nodes.glsl's).
float NoiseTexel(const ExprContext& c) { return c.point ? 0.0f : TexelOf(c); }

// In a texture that repeats: how far what is looked up goes on over it (nodes.glsl's).
bool Tiles(const ExprContext& c) { return c.maps && c.maps->tile.pixels; }
uint32_t FacingOf(const ExprContext& c) { return static_cast<uint32_t>(c.maps->tile.facing); }
shared::repeating::Shift ShiftBy(const ExprContext& c, const vec3& u, const vec3& v) {
    const auto at = shared::repeating::OnTile(c.position, FacingOf(c));
    return {u, v, {at.x / c.maps->tile.metres, at.y / c.maps->tile.metres}};
}
shared::repeating::Shift PartShift(const ExprContext& c, const vec3& scale) {
    return ShiftBy(c, shared::repeating::TileAlong(FacingOf(c)) * c.maps->tile.metres * scale, shared::repeating::TileUp(FacingOf(c)) * c.maps->tile.metres * scale);
}
shared::repeating::Shift StockShift(const ExprContext& c) {
    return ShiftBy(c, StockTurned(*c.stock, shared::repeating::TileAlong(FacingOf(c)) * c.maps->tile.metres) * c.stock->scale,
                   StockTurned(*c.stock, shared::repeating::TileUp(FacingOf(c)) * c.maps->tile.metres) * c.stock->scale);
}

// grains and grainPoint of the same arguments: one search.
// (`by`: in a texture that repeats)
shared::Grain GrainsOnce(const vec3& p, float size, uint64_t seed, float start, const vec3& speed, float facet, const shared::repeating::Shift* by) {
    struct Last {
        float in[17] = {};
        uint64_t seed = 0;
        shared::Grain out{vec3(0, 0, 0), vec3(0, 0, 0), vec3(0, 0, 0)};
    };
    static thread_local Last last[8];
    static thread_local unsigned next = 0;
    const vec3 u = by ? by->u : vec3(), v = by ? by->v : vec3();   // (and where on the tile: a point in steps is the same at several)
    const float in[17] = {p.x, p.y, p.z, size, start, speed.x, speed.y, speed.z, facet, u.x, u.y, u.z, v.x, v.y, v.z, by ? by->at.x : 0, by ? by->at.y : 0};
    for (const Last& l : last)
        if (l.seed == seed && std::equal(in, in + 17, l.in))
            return l.out;
    Last& l = last[next++ % 8];
    std::copy(in, in + 17, l.in);
    l.seed = seed;
    if (!by)
        return l.out = shared::GrainAt(p, size, seed, start, speed, facet);
    const auto g = shared::repeating::GrainAt(p, size, seed, start, speed, facet, *by);
    return l.out = {g.at, g.local, g.off};
}

constexpr size_t kSlots = 128; // on the stack; a longer expression gets a vector

void Run(const Expr::Program& p, const ExprContext& c, Val* slot, size_t first = 0) {
    for (size_t i = first; i < p.steps.size(); ++i) {
        const Expr::Program::Step& n = p.steps[i];
        const int* arg = p.args.data() + n.firstArg;
        Val& out = slot[i];
        out.n = n.size;
        switch (n.kind) {
        case Node::Const:
            out.v[0] = static_cast<float>(n.value);
            continue;
        case Node::Param:
            out = c.params[n.index];
            continue;
        case Node::Map:
            out.v[0] = shared::Bands{c}.map_(n.index);
            continue;
        case Node::Position:
            Put(out, c.position);
            continue;
        case Node::Normal:
            Put(out, c.normal);
            continue;
        case Node::Stock:
            Put(out, c.stock->at + StockTurned(*c.stock, c.position - c.stock->from) * c.stock->scale);
            continue;
        case Node::StockNormal:
            Put(out, StockTurned(*c.stock, c.normal));
            continue;
        case Node::Uv:
            out.v[0] = c.maps->uv[c.index][0], out.v[1] = c.maps->uv[c.index][1];
            continue;
        case Node::Let:
            out = c.lets[n.index];
            continue;
        case Node::Below:
            out = c.below;
            continue;
        case Node::Under:
            out = c.under[n.index];
            continue;
        case Node::Neg: {
            const Val& a = slot[arg[0]];
            for (int k = 0; k < out.n; ++k)
                out.v[k] = -a.v[k];
            continue;
        }
        case Node::Add:
        case Node::Sub:
        case Node::Mul:
        case Node::Div: {
            const Val &a = slot[arg[0]], &b = slot[arg[1]];
            for (int k = 0; k < out.n; ++k) {
                const float x = At(a, k), y = At(b, k);
                out.v[k] = n.kind == Node::Add ? x + y : n.kind == Node::Sub ? x - y : n.kind == Node::Mul ? x * y : x / y;
            }
            continue;
        }
        case Node::Member:
            out.v[0] = slot[arg[0]].v[n.index];
            continue;
        case Node::Call:
            break;
        }

        auto a = [&](int j) -> const Val& { return slot[arg[j]]; };
        switch (n.fn) {
        case Node::Fbm: {
            vec3 p = c.position, scale(1, 1, 1);
            float texel = NoiseTexel(c);
            if (n.argCount == 6) {
                scale = vec3(a(3).v[0], a(4).v[0], a(5).v[0]);
                p = p * scale;
                texel /= std::max(std::max(std::abs(scale.x), std::abs(scale.y)), std::abs(scale.z));
            }
            out.v[0] = Tiles(c) ? shared::repeating::Fbm(p, a(0).v[0], static_cast<int>(a(1).v[0]), c.seed ^ Whole(a(2)), texel, PartShift(c, scale))
                                : shared::Fbm(p, a(0).v[0], static_cast<int>(a(1).v[0]), c.seed ^ Whole(a(2)), texel);
            continue;
        }
        case Node::Specks: {
            const shared::vec2 v = Tiles(c) ? shared::repeating::Specks(c.position, a(0).v[0], a(1).v[0], c.seed ^ Whole(a(2)), c.normal, TexelOf(c), PartShift(c, {1, 1, 1}))
                                            : shared::Specks(c.position, a(0).v[0], a(1).v[0], c.seed ^ Whole(a(2)), c.normal, TexelOf(c));
            out.v[0] = v.x, out.v[1] = v.y;
            continue;
        }
        case Node::Vec:
            for (int k = 0; k < 3; ++k)
                out.v[k] = a(k).v[0];
            continue;
        case Node::Dot:
            out.v[0] = shared::Dot(At3(a(0)), At3(a(1)));
            continue;
        case Node::Atan2:
            out.v[0] = shared::Atan2(a(0).v[0], a(1).v[0]);
            continue;
        case Node::Rand:
            out.v[0] = n.argCount > 2 ? shared::repeating::RandEvery(a(0).v[0], Mix64(Whole(a(1))), static_cast<int>(a(2).v[0]))
                                      : shared::RandAt(a(0).v[0], Mix64(Whole(a(1))));
            continue;
        case Node::Layers:
            Put(out, n.argCount > 4 ? shared::repeating::LayerAt(a(0).v[0], a(1).v[0], a(2).v[0], Mix64(Whole(a(3))), static_cast<int>(a(4).v[0]))
                                    : shared::LayerAt(a(0).v[0], a(1).v[0], a(2).v[0], Mix64(Whole(a(3)))));
            continue;
        case Node::Noise:
            out.v[0] = Tiles(c) ? shared::repeating::SolidNoise(At3(a(0)), a(1).v[0], static_cast<int>(a(2).v[0]), Whole(a(3)), NoiseTexel(c),
                                                                n.argCount > 4 ? ShiftBy(c, At3(a(4)), At3(a(5))) : StockShift(c))
                                : shared::SolidNoise(At3(a(0)), a(1).v[0], static_cast<int>(a(2).v[0]), Whole(a(3)), NoiseTexel(c));
            continue;
        case Node::Wave:
            out.v[0] = shared::WaveAt(At3(a(0)), {a(1).v[0], a(2).v[0], a(3).v[0]}, c.normal, TexelOf(c));
            continue;
        case Node::Inside:
            out.v[0] = shared::EdgeOver(a(0).v[0], n.argCount > 1 ? a(1).v[0] : 1.0f, TexelOf(c));
            continue;
        case Node::Line:
            out.v[0] = shared::LineOver(a(0).v[0], a(1).v[0], n.argCount > 2 ? a(2).v[0] : 1.0f, TexelOf(c));
            continue;
        case Node::Grains:
        case Node::GrainPoint:
        case Node::GrainEdge: {
            const int own = n.argCount - (n.fn == Node::GrainEdge);   // (10: with how far they go on over a tile)
            const auto by = own > 8 ? ShiftBy(c, At3(a(8)), At3(a(9))) : shared::repeating::Shift{vec3(), vec3(), {0, 0}};
            const bool shape = own > 4;   // (else facet -1: none)
            const shared::Grain g = GrainsOnce(At3(a(0)), a(1).v[0], Mix64(Whole(a(2))), own > 3 ? a(3).v[0] : 0.0f,
                                               shape ? vec3(a(4).v[0], a(5).v[0], a(6).v[0]) : vec3(1, 1, 1), shape ? a(7).v[0] : -1.0f, own > 8 ? &by : nullptr);
            if (n.fn == Node::GrainEdge)
                out.v[0] = shared::GrainEdge(g, At3(a(own)));
            else
                Put(out, n.fn == Node::Grains ? g.at : g.local);
            continue;
        }
        case Node::Image:
        case Node::ImageCover: {
            shared::Images images{c.maps->images.data()};
            const shared::vec4 pixel = images.ImageOver(n.index, a(0).v[0], a(1).v[0], a(2).v[0], TexelOf(c));
            if (n.fn == Node::Image)
                Put(out, images.ImageColour(pixel));
            else
                out.v[0] = pixel.w;
            continue;
        }
        default:
            break;
        }
        for (int k = 0; k < out.n; ++k) {
            float& r = out.v[k];
            switch (n.fn) {
            case Node::Smooth: r = shared::Smooth(At(a(0), k), At(a(1), k), At(a(2), k)); break;
            case Node::Mix: r = shared::Mix(At(a(0), k), At(a(1), k), At(a(2), k)); break;
            case Node::Clamp01: r = shared::Clamp01(At(a(0), k)); break;
            case Node::Min:
            case Node::Max:
                r = At(a(0), k);
                for (int j = 1; j < n.argCount; ++j)
                    r = n.fn == Node::Min ? std::min(r, At(a(j), k)) : std::max(r, At(a(j), k));
                break;
            case Node::Abs: r = std::abs(At(a(0), k)); break;
            case Node::Sqrt: r = std::sqrt(At(a(0), k)); break;
            case Node::Pow: r = shared::Pow(At(a(0), k), At(a(1), k)); break;
            case Node::Floor: r = std::floor(At(a(0), k)); break;
            case Node::Sin: r = shared::Sin(At(a(0), k)); break;
            case Node::Cos: r = shared::Cos(At(a(0), k)); break;
            default: break;
            }
        }
    }
}

} // namespace

namespace {

float Worked(const Node& n) {
    Expr::Program program;
    program.add(n);
    std::vector<Val> slots(program.steps.size());
    Run(program, {}, slots.data());
    return slots.back().v[0];
}

} // namespace

Expr Expr::Compile(const std::string& text, const ExprNames& names) {
    Expr e;
    e.m_text = text;
    auto program = std::make_shared<Program>();
    program->add(*Parser(e.m_text, names).parse());
    e.m_program = std::move(program);
    return e;
}

Expr Expr::Of(std::shared_ptr<const Program> program, const std::string& text) {
    Expr e;
    e.m_program = std::move(program);
    e.m_text = text;
    return e;
}

Val Expr::eval(const ExprContext& c) const {
    const size_t n = m_program->steps.size();
    if (n <= kSlots) {
        Val slot[kSlots]; // uninitialised: each step writes its own before it is read
        Run(*m_program, c, slot);
        return slot[n - 1];
    }
    std::vector<Val> slot(n);
    Run(*m_program, c, slot.data());
    return slot[n - 1];
}

void Expr::references(std::vector<int>& maps, std::vector<int>& lets) const {
    if (!m_program)
        return;
    for (const Program::Step& s : m_program->steps)
        if (s.kind == Node::Map)
            maps.push_back(s.index);
        else if (s.kind == Node::Let)
            lets.push_back(s.index);
}

bool Expr::readsUnder() const {
    return m_program && std::any_of(m_program->steps.begin(), m_program->steps.end(), [](const Program::Step& s) { return s.kind == Node::Under; });
}

Val EvalStep(const Expr::Program::Step& step, const std::vector<Val>& args) {
    // (a program of that step alone, after its arguments' slots)
    Expr::Program p;
    p.steps.assign(args.size(), {});
    p.steps.push_back(step);
    p.steps.back().firstArg = 0;
    for (size_t i = 0; i < args.size(); ++i)
        p.args.push_back(static_cast<int>(i));
    std::vector<Val> slot(args);
    slot.push_back({});
    Run(p, {}, slot.data(), args.size());
    return slot.back();
}

Expr Expr::with(std::vector<Val>& known, const std::vector<int>& lets) const {
    if (!m_program)
        return *this;
    const Program& from = *m_program;
    const size_t n = from.steps.size();
    std::vector<std::optional<Val>> values(n);
    const auto valueOf = [&](const Program::Step& s) -> std::optional<Val> {
        switch (s.kind) {
        case Node::Const: return Val{{static_cast<float>(s.value), 0, 0}, 1};
        case Node::Param: return known[s.index];
        case Node::Let: return lets[s.index] < 0 ? std::nullopt : std::optional<Val>(known[lets[s.index]]);
        default: break;
        }
        // (grains that go on over a tile read the tile)
        const bool overTile = s.kind == Node::Call && (s.fn == Node::Grains || s.fn == Node::GrainPoint || s.fn == Node::GrainEdge) && s.argCount > 8;
        if (!s.argCount || ReadsTexel(s) || overTile)
            return std::nullopt;
        std::vector<Val> args;
        for (int k = 0; k < s.argCount; ++k) {
            const std::optional<Val>& arg = values[from.args[s.firstArg + k]];
            if (!arg)
                return std::nullopt;
            args.push_back(*arg);
        }
        return EvalStep(s, args);
    };
    for (size_t i = 0; i < n; ++i)
        values[i] = valueOf(from.steps[i]);

    auto made = std::make_shared<Program>();
    const std::function<int(int)> add = [&](int i) {
        Program::Step s = from.steps[i];
        std::vector<int> args;
        if (values[i]) {
            if (s.kind != Node::Param) {
                s.index = s.kind == Node::Let ? lets[s.index] : static_cast<int>(known.size());
                if (s.kind != Node::Let)
                    known.push_back(*values[i]);
            }
            s.kind = Node::Param, s.argCount = 0;
        } else
            for (int k = 0; k < s.argCount; ++k)
                args.push_back(add(from.args[s.firstArg + k]));
        s.firstArg = static_cast<int>(made->args.size());
        made->args.insert(made->args.end(), args.begin(), args.end());
        made->steps.push_back(s);
        return static_cast<int>(made->steps.size()) - 1;
    };
    add(static_cast<int>(n) - 1);
    return Of(std::move(made), m_text);
}

int Expr::asKnown() const {
    return m_program && m_program->steps.back().kind == Node::Param ? m_program->steps.back().index : -1;
}

int Expr::size() const { return m_program->steps.back().size; }

} // namespace patina::detail
