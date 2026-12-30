#pragma once

// An expression as it is evaluated: its nodes, and the tree flattened into steps. Read by the evaluator (expr.cpp)
// and by what writes a material's expressions as a shader (gpu/spirv_graph.cpp).

#include "expr.hpp"

namespace patina::detail {

struct Expr::Node {
    enum Kind { Const, Param, Map, Position, Normal, Stock, StockNormal, Uv, Let, Below, Under, Neg, Add, Sub, Mul, Div, Member, Call } kind;
    enum Fn { Smooth, Mix, Clamp01, Min, Max, Abs, Sqrt, Pow, Floor, Sin, Cos, Fbm, Specks, Vec, Dot, Atan2, Rand, Layers, Noise, Wave, Inside, Line, Grains, GrainPoint, GrainEdge } fn = Smooth;
    double value = 0;
    int index = 0; // param, map, let, channel (Under); the component of a Member
    uint8_t size = 1;
    std::vector<std::shared_ptr<const Node>> args;
};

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

// One step's value from its arguments', for one that reads nothing of the texel.
Val EvalStep(const Expr::Program::Step& step, const std::vector<Val>& args);

} // namespace patina::detail
