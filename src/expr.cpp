#include "expr.hpp"

#include "noise.hpp"
#include "surface.hpp"

#include <cctype>
#include <cstdlib>
#include <stdexcept>

namespace patina::detail {

struct Expr::Node {
    enum Kind { Const, Param, Map, Position, Normal, Stock, StockNormal, Uv, Let, Below, Neg, Add, Sub, Mul, Div, Member, Call } kind;
    enum Fn { Smooth, Mix, Clamp01, Min, Max, Abs, Sqrt, Pow, Floor, Sin, Cos, Fbm, Specks, Vec, Dot, Atan2, Rand, Layers, Noise, Wave, Grains, GrainPoint } fn = Smooth;
    double value = 0;
    int index = 0; // param, map, let; the component of a Member
    uint8_t size = 1;
    std::vector<std::shared_ptr<const Node>> args;
};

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
    // layers(z, thickness, vary, salt): layers laid one on another along z (Layers, noise.hpp), as
    // (index, how far up it 0..1, its thickness)
    {"layers", Node::Layers, 4, 4},
    // noise(p, frequency, octaves, salt): fbm at p
    {"noise", Node::Noise, 4, 4},
    // wave(p, fx, fy, fz): a cosine, -1 to 1, of (fx, fy, fz) cycles a metre along the axes at p, faded to 0
    // where the texels can't hold it (as fbm's octaves): what a sine drawn directly turns into moire
    {"wave", Node::Wave, 4, 4},
    // grains(p, size, salt [, start [, sx, sy, sz, facet]]): crystals or cells grown until they meet
    // (Grains, noise.hpp), as (edge, time, id); grainPoint(the same): p from the nucleus of the grain
    // it is in, along the grain's own axes
    {"grains", Node::Grains, 3, 8},
    {"grainPoint", Node::GrainPoint, 3, 8},
};

bool Solid(Node::Fn fn) { return fn >= Node::Vec; }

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
        auto n = std::make_shared<Node>();
        n->kind = kind;
        n->size = std::max(a->size, b->size);
        n->args = {std::move(a), std::move(b)};
        return n;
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
            return n;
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
        return n;
    }
    // The solid nodes' arguments: points (3) and numbers, each in its place.
    NodeP solid(std::shared_ptr<Node> n, const std::string& name, size_t at) {
        const size_t count = n->args.size();
        const bool grains = n->fn == Node::Grains || n->fn == Node::GrainPoint;
        if (grains && count > 4 && count != 8)
            Fail(m_text, at, name + " takes 3 arguments, 4 with the start, or 8 with the shape and the facet");
        const size_t points = n->fn == Node::Dot ? 2 : n->fn == Node::Noise || n->fn == Node::Wave || grains ? 1 : 0;
        for (size_t i = 0; i < count; ++i)
            if (n->args[i]->size != (i < points ? 3 : 1))
                Fail(m_text, at, name + ": a " + (i < points ? "point (3 numbers)" : "number") + " expected as argument " +
                                     std::to_string(i + 1));
        if ((n->fn == Node::Noise || n->fn == Node::Wave) && !m_names.texel)
            Fail(m_text, at, name + " needs a texel: not here");
        n->size = n->fn == Node::Vec || n->fn == Node::Layers || grains ? 3 : 1;
        return n;
    }

    const std::string& m_text;
    const ExprNames& m_names;
    size_t m_at = 0;
};

inline double At(const Val& v, int k) { return v.v[v.n == 1 ? 0 : k]; }

} // namespace

// The tree flattened, children before parents: each step writes the slot of
// its own index from the slots of its arguments.
struct Expr::Program {
    struct Step {
        Node::Kind kind;
        Node::Fn fn;
        uint8_t size;
        uint8_t argCount;
        int index;
        int firstArg; // into args
        double value;
    };
    std::vector<Step> steps;
    std::vector<int> args;

    int add(const Node& n) {
        int slots[8];
        for (size_t i = 0; i < n.args.size(); ++i)
            slots[i] = add(*n.args[i]);
        Step s{n.kind, n.fn, n.size, static_cast<uint8_t>(n.args.size()), n.index, static_cast<int>(args.size()), n.value};
        args.insert(args.end(), slots, slots + n.args.size());
        steps.push_back(s);
        return static_cast<int>(steps.size()) - 1;
    }
};

namespace {

// grains and grainPoint of the same arguments: one search.
Grain GrainsOnce(const Vec3& p, double size, uint64_t seed, const GrainShape& s) {
    struct Last {
        double in[9];
        uint64_t seed;
        Grain out;
    };
    static thread_local Last last[8] = {};
    static thread_local unsigned next = 0;
    const double in[9] = {p.x, p.y, p.z, size, s.start, s.speed.x, s.speed.y, s.speed.z, s.turned ? 2 + s.facet : 0};
    for (const Last& l : last)
        if (l.seed == seed && std::equal(in, in + 9, l.in))
            return l.out;
    Last& l = last[next++ % 8];
    std::copy(in, in + 9, l.in);
    l.seed = seed;
    return l.out = Grains(p, size, seed, s);
}

constexpr size_t kSlots = 128; // on the stack; a longer expression gets a vector

void Run(const Expr::Program& p, const ExprContext& c, Val* slot) {
    for (size_t i = 0; i < p.steps.size(); ++i) {
        const Expr::Program::Step& n = p.steps[i];
        const int* arg = p.args.data() + n.firstArg;
        Val& out = slot[i];
        out.n = n.size;
        switch (n.kind) {
        case Node::Const:
            out.v[0] = n.value;
            continue;
        case Node::Param:
            out = c.params[n.index];
            continue;
        case Node::Map:
            out.v[0] = c.mapValues ? (*c.mapValues[n.index])[c.index] : c.maps->maps[n.index].values[c.index];
            continue;
        case Node::Position:
            out.v[0] = c.position.x, out.v[1] = c.position.y, out.v[2] = c.position.z;
            continue;
        case Node::Normal:
            out.v[0] = c.normal.x, out.v[1] = c.normal.y, out.v[2] = c.normal.z;
            continue;
        case Node::Stock:
        case Node::StockNormal: {
            const Vec3 v = n.kind == Node::Stock ? c.stock->point(c.position) : c.stock->direction(c.normal);
            out.v[0] = v.x, out.v[1] = v.y, out.v[2] = v.z;
            continue;
        }
        case Node::Uv:
            out.v[0] = c.maps->uv[c.index][0], out.v[1] = c.maps->uv[c.index][1];
            continue;
        case Node::Let:
            out = c.lets[n.index];
            continue;
        case Node::Below:
            out = c.below;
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
                const double x = At(a, k), y = At(b, k);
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
            Vec3 p = c.position;
            double stretch = 1;
            if (n.argCount == 6) {
                p = {p.x * a(3).v[0], p.y * a(4).v[0], p.z * a(5).v[0]};
                stretch = std::max({std::abs(a(3).v[0]), std::abs(a(4).v[0]), std::abs(a(5).v[0])});
            }
            const int chart = c.maps && !c.maps->chartTexel.empty() ? c.maps->chart[c.index] : -1;
            const double texel = chart >= 0 ? c.maps->chartTexel[chart] * c.sample / stretch : 0;
            out.v[0] = Fbm(p, a(0).v[0], static_cast<int>(a(1).v[0]), c.seed ^ static_cast<uint64_t>(a(2).v[0]), texel);
            continue;
        }
        case Node::Specks:
            out.v[1] = 0;
            out.v[0] = Specks(c.position, a(0).v[0], a(1).v[0], c.seed ^ static_cast<uint64_t>(a(2).v[0]), out.v[1]);
            continue;
        case Node::Vec:
            for (int k = 0; k < 3; ++k)
                out.v[k] = a(k).v[0];
            continue;
        case Node::Dot:
            out.v[0] = a(0).v[0] * a(1).v[0] + a(0).v[1] * a(1).v[1] + a(0).v[2] * a(1).v[2];
            continue;
        case Node::Atan2:
            out.v[0] = std::atan2(a(0).v[0], a(1).v[0]);
            continue;
        case Node::Rand:
            out.v[0] = Lattice(static_cast<int64_t>(std::floor(a(0).v[0])), 0, 0, Mix64(static_cast<uint64_t>(a(1).v[0])));
            continue;
        case Node::Layers: {
            const Layer l = LayerAt(a(0).v[0], a(1).v[0], a(2).v[0], Mix64(static_cast<uint64_t>(a(3).v[0])));
            out.v[0] = l.index, out.v[1] = l.up, out.v[2] = l.thickness;
            continue;
        }
        case Node::Noise: {
            const int chart = c.maps && !c.maps->chartTexel.empty() ? c.maps->chart[c.index] : -1;
            // turned first: the lattice's planes along no face a block is likely cut to
            const double x = a(0).v[0], y = a(0).v[1], z = a(0).v[2];
            const Vec3 q = {0.36 * x + 0.48 * y - 0.8 * z, -0.8 * x + 0.6 * y, 0.48 * x + 0.64 * y + 0.6 * z};
            out.v[0] = Fbm(q, a(1).v[0], static_cast<int>(a(2).v[0]),
                           Mix64(static_cast<uint64_t>(a(3).v[0])), chart >= 0 ? c.maps->chartTexel[chart] * c.sample : 0);
            continue;
        }
        case Node::Wave: {
            const Vec3 f = {a(1).v[0], a(2).v[0], a(3).v[0]};
            const int chart = c.maps && !c.maps->chartTexel.empty() ? c.maps->chart[c.index] : -1;
            const double texel = chart >= 0 ? c.maps->chartTexel[chart] * c.sample : 0;
            // the cycles met along the surface: straight into it there are none
            const double into = f.x * c.normal.x + f.y * c.normal.y + f.z * c.normal.z;
            const double along = std::sqrt(std::max(0.0, f.x * f.x + f.y * f.y + f.z * f.z - into * into));
            const double keep = texel > 0 && along > 0 ? std::clamp((1 / (along * texel) - 2) / 2, 0.0, 1.0) : 1.0;
            out.v[0] = keep > 0 ? keep * std::cos(6.283185307179586 * (a(0).v[0] * f.x + a(0).v[1] * f.y + a(0).v[2] * f.z)) : 0.0;
            continue;
        }
        case Node::Grains:
        case Node::GrainPoint: {
            GrainShape shape;
            if (n.argCount > 3)
                shape.start = a(3).v[0];
            if (n.argCount > 4)
                shape.speed = {a(4).v[0], a(5).v[0], a(6).v[0]}, shape.facet = a(7).v[0], shape.turned = true;
            const Grain g = GrainsOnce({a(0).v[0], a(0).v[1], a(0).v[2]}, a(1).v[0], Mix64(static_cast<uint64_t>(a(2).v[0])), shape);
            if (n.fn == Node::Grains)
                out.v[0] = g.edge, out.v[1] = g.time, out.v[2] = g.id;
            else
                out.v[0] = g.local.x, out.v[1] = g.local.y, out.v[2] = g.local.z;
            continue;
        }
        default:
            break;
        }
        for (int k = 0; k < out.n; ++k) {
            double& r = out.v[k];
            switch (n.fn) {
            case Node::Smooth: r = detail::Smooth(At(a(0), k), At(a(1), k), At(a(2), k)); break;
            case Node::Mix: r = detail::Mix(At(a(0), k), At(a(1), k), At(a(2), k)); break;
            case Node::Clamp01: r = detail::Clamp01(At(a(0), k)); break;
            case Node::Min:
            case Node::Max:
                r = At(a(0), k);
                for (int j = 1; j < n.argCount; ++j)
                    r = n.fn == Node::Min ? std::min(r, At(a(j), k)) : std::max(r, At(a(j), k));
                break;
            case Node::Abs: r = std::abs(At(a(0), k)); break;
            case Node::Sqrt: r = std::sqrt(At(a(0), k)); break;
            case Node::Pow: r = std::pow(At(a(0), k), At(a(1), k)); break;
            case Node::Floor: r = std::floor(At(a(0), k)); break;
            case Node::Sin: r = std::sin(At(a(0), k)); break;
            case Node::Cos: r = std::cos(At(a(0), k)); break;
            default: break;
            }
        }
    }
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

int Expr::size() const { return m_program->steps.back().size; }

} // namespace patina::detail
