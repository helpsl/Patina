#include "spirv_graph.hpp"

#include "../expr_program.hpp"

#include <array>
#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <stdexcept>
#include <string>

namespace patina::gpu {

using namespace detail;

namespace {

using Node = Expr::Node;
using Step = Expr::Program::Step;

// The few parts of SPIR-V used here.
enum Op : uint32_t {
    OpName = 5, OpExtInstImport = 11, OpExtInst = 12, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpConstant = 43,
    OpFunction = 54, OpFunctionEnd = 56, OpFunctionCall = 57, OpCompositeConstruct = 80, OpCompositeExtract = 81,
    OpConvertFToU = 109, OpFConvert = 115, OpFNegate = 127, OpFAdd = 129, OpFSub = 131, OpFMul = 133, OpFDiv = 136,
    OpLabel = 248, OpReturn = 253, OpReturnValue = 254,
};
enum Std : uint32_t { FAbs = 4, Floor = 8, Sqrt = 31, FMin = 37, FMax = 40 };

// A value: one number a component. Known: worked out here, from numbers and parameters alone (its place in
// Writer::m_known); else each component's id in float, in double or both. `place`: somewhere on the solid, or worked
// out from there: kept in double, as which cell of a noise it is in hangs on its last bits.
struct Value {
    uint8_t n = 1;
    int known = -1;
    bool place = false;
    bool id = false; // a grain's: its last component is in double too, and goes on as a place
    uint32_t f[3] = {0, 0, 0}, d[3] = {0, 0, 0};
};

class Writer {
public:
    Writer(const uint32_t* shader, size_t words, const char* function, const std::vector<Val>& params)
      : m_in(shader, shader + words) {
        for (const Val& v : params)
            m_params.push_back(know(v, true));
        if (words < 5 || m_in[0] != 0x07230203)
            throw std::runtime_error("not SPIR-V");
        m_next = m_in[3];
        size_t body = 0;
        uint32_t replaced = 0;
        for (size_t at = 5; at < words;) {
            const uint32_t count = m_in[at] >> 16, op = m_in[at] & 0xffff;
            const uint32_t* w = &m_in[at];
            if (!count || at + count > words)
                throw std::runtime_error("broken SPIR-V");
            if (op == OpName) {
                std::string name(reinterpret_cast<const char*>(w + 2));
                if (const size_t bracket = name.find('('); bracket != std::string::npos)
                    m_functions[name.substr(0, bracket)].id = w[1], m_byId[w[1]] = name.substr(0, bracket);
            } else if (op == OpExtInstImport)
                m_std = w[1];
            else if (op == OpTypeFloat)
                (w[2] == 32 ? m_float : m_double) = w[1];
            else if (op == OpTypeInt && w[2] == 32 && w[3] == 1)
                m_int = w[1];
            else if (op == OpTypeInt && w[2] == 64 && w[3] == 0)
                m_ulong = w[1];
            else if (op == OpTypeVector && w[3] == 3)
                (w[2] == m_float ? m_vec3 : w[2] == m_double ? m_dvec3 : m_other) = w[1];
            else if (op == OpFunction) {
                if (!m_firstFunction)
                    m_firstFunction = at;
                if (const auto it = m_byId.find(w[2]); it != m_byId.end()) {
                    m_functions[it->second].type = w[1];
                    if (it->second == function)
                        replaced = w[2];
                }
            } else if (op == OpLabel && replaced && !body)
                body = at + count;
            else if (op == OpFunctionEnd && body && !m_bodyTo)
                m_bodyFrom = body, m_bodyTo = at;
            at += count;
        }
        if (!m_bodyTo || !m_std || !m_float || !m_double || !m_int || !m_ulong || !m_vec3 || !m_dvec3)
            throw std::runtime_error(std::string("a shader without ") + function);
    }

    // The shader with the body written, and what it reads.
    Shader finish() {
        Shader out;
        out.code.assign(m_in.begin(), m_in.begin() + m_firstFunction);
        out.code[3] = m_next;
        out.code.insert(out.code.end(), m_constants.begin(), m_constants.end());
        out.code.insert(out.code.end(), m_in.begin() + m_firstFunction, m_in.begin() + m_bodyFrom);
        out.code.insert(out.code.end(), m_body.begin(), m_body.end());
        out.code.insert(out.code.end(), m_in.begin() + m_bodyTo, m_in.end());
        out.uniforms = m_uniforms;
        out.noises = m_noises;
        return out;
    }

    Value know(const Val& v, bool uniform) {
        Value out;
        out.n = v.n;
        out.known = static_cast<int>(m_known.size());
        m_known.push_back({v, uniform});
        return out;
    }
    Value number(double x) { return know(Val{{x, 0, 0}, 1}, false); }

    // An expression's value; `below` for a layer's.
    Value expression(const Expr& e, const std::vector<Value>& lets, const Value* below = nullptr) {
        const Expr::Program* p = e.program();
        if (!p)
            throw std::runtime_error("no expression");
        std::vector<Value> slot;
        for (const Step& s : p->steps) {
            std::vector<Value> args;
            for (int k = 0; k < s.argCount; ++k)
                args.push_back(slot[p->args[s.firstArg + k]]);
            slot.push_back(step(s, args, lets, below));
        }
        return slot.back();
    }

    // Component k in float (a single number is every component).
    uint32_t f(Value& v, int k = 0) {
        k = v.n == 1 ? 0 : k;
        if (v.known >= 0)
            return known(v.known, k, false);
        if (!v.f[k])
            v.f[k] = emit(OpFConvert, m_float, {v.d[k]});
        return v.f[k];
    }
    uint32_t d(Value& v, int k = 0) {
        k = v.n == 1 ? 0 : k;
        if (v.known >= 0)
            return known(v.known, k, true);
        if (!v.d[k])
            v.d[k] = emit(OpFConvert, m_double, {v.f[k]});
        return v.d[k];
    }

    Value mix(Value a, Value b, Value t, uint8_t n) {
        return each(n, a.place || b.place, [&](int k, bool wide) {
            const auto get = [&](Value& v) { return wide ? d(v, k) : f(v, k); };
            const uint32_t type = wide ? m_double : m_float, x = get(a);
            return emit(OpFAdd, type, {x, emit(OpFMul, type, {emit(OpFSub, type, {get(b), x}), get(t)})});
        });
    }
    Value clamp01(Value a) {
        Value low = number(0), high = number(1);
        return each(a.n, a.place, [&](int k, bool wide) {
            const uint32_t type = wide ? m_double : m_float;
            const auto get = [&](Value& v) { return wide ? d(v, k) : f(v, k); };
            return standard(FMin, type, {get(high), standard(FMax, type, {get(low), get(a)})});
        });
    }
    Value larger(Value a, Value b) {
        return each(1, false, [&](int, bool) { return standard(FMax, m_float, {f(a), f(b)}); });
    }
    Value binary(Op op, Value a, Value b) {
        return each(std::max(a.n, b.n), a.place || b.place, [&](int k, bool wide) {
            return wide ? emit(op, m_double, {d(a, k), d(b, k)}) : emit(op, m_float, {f(a, k), f(b, k)});
        });
    }

    void output(int what, Value v) { call("out1_", {integer(what), f(v)}, false); }
    void output3(Value v) { call("out3_", {emit(OpCompositeConstruct, m_vec3, {f(v, 0), f(v, 1), f(v, 2)})}, false); }
    void end() { m_body.push_back(1u << 16 | OpReturn); }
    void end(Value v) {
        const uint32_t id = f(v);   // (may write into the body itself)
        m_body.insert(m_body.end(), {2u << 16 | OpReturnValue, id});
    }

private:
    struct Known {
        Val value;
        bool uniform;   // it hangs on a parameter: read by the shader, not written into it
        int place[3] = {-1, -1, -1};
    };
    struct Function {
        uint32_t id = 0, type = 0;
    };

    uint32_t emit(uint32_t op, uint32_t type, const std::vector<uint32_t>& operands, bool pure = true) {
        std::vector<uint32_t> key = {op, type};
        key.insert(key.end(), operands.begin(), operands.end());
        if (pure)
            if (const auto it = m_made.find(key); it != m_made.end())
                return it->second;
        const uint32_t id = m_next++;
        m_body.push_back(static_cast<uint32_t>(3 + operands.size()) << 16 | op);
        m_body.push_back(type);
        m_body.push_back(id);
        m_body.insert(m_body.end(), operands.begin(), operands.end());
        if (pure)
            m_made[key] = id;
        return id;
    }
    uint32_t standard(uint32_t what, uint32_t type, std::vector<uint32_t> operands) {
        operands.insert(operands.begin(), {m_std, what});
        return emit(OpExtInst, type, operands);
    }
    uint32_t call(const std::string& name, std::vector<uint32_t> args, bool pure = true) {
        const Function fn = m_functions[name];
        if (!fn.id || !fn.type)
            throw std::runtime_error("a shader without " + name);
        args.insert(args.begin(), fn.id);
        return emit(OpFunctionCall, fn.type, args, pure);
    }
    uint32_t constant(uint32_t type, std::vector<uint32_t> words) {
        std::vector<uint32_t> key = {OpConstant, type};
        key.insert(key.end(), words.begin(), words.end());
        if (const auto it = m_made.find(key); it != m_made.end())
            return it->second;
        const uint32_t id = m_next++;
        m_constants.push_back(static_cast<uint32_t>(3 + words.size()) << 16 | OpConstant);
        m_constants.push_back(type);
        m_constants.push_back(id);
        m_constants.insert(m_constants.end(), words.begin(), words.end());
        return m_made[key] = id;
    }
    uint32_t integer(int i) { return constant(m_int, {static_cast<uint32_t>(i)}); }
    uint32_t known(int index, int k, bool wide) {
        Known& v = m_known[index];
        const double x = v.value.v[k];
        if (!v.uniform) {
            if (!wide)
                return constant(m_float, {std::bit_cast<uint32_t>(static_cast<float>(x))});
            const uint64_t bits = std::bit_cast<uint64_t>(x);
            return constant(m_double, {static_cast<uint32_t>(bits), static_cast<uint32_t>(bits >> 32)});
        }
        if (v.place[k] < 0) {
            v.place[k] = static_cast<int>(m_uniforms.size());
            m_uniforms.push_back(x);
        }
        return call(wide ? "uniformD_" : "uniform_", {integer(v.place[k])});
    }
    // A noise's salt: a whole number, 64 bits.
    uint32_t salt(Value& v) {
        if (v.known >= 0 && !m_known[v.known].uniform) {
            const uint64_t x = static_cast<uint64_t>(m_known[v.known].value.v[0]);
            return constant(m_ulong, {static_cast<uint32_t>(x), static_cast<uint32_t>(x >> 32)});
        }
        return emit(OpConvertFToU, m_ulong, {d(v)});
    }
    uint32_t point(Value& v) { return emit(OpCompositeConstruct, m_dvec3, {d(v, 0), d(v, 1), d(v, 2)}); }

    template <class F>
    Value each(uint8_t n, bool wide, F&& component) {
        Value out;
        out.n = n;
        out.place = wide;
        for (int k = 0; k < n; ++k)
            (wide ? out.d : out.f)[k] = component(k, wide);
        return out;
    }
    // A call's vector, taken apart.
    Value parts(uint32_t id, uint8_t n, bool wide, std::vector<uint32_t> path = {}) {
        return each(n, wide, [&](int k, bool w) {
            std::vector<uint32_t> operands = {id};
            operands.insert(operands.end(), path.begin(), path.end());
            operands.push_back(static_cast<uint32_t>(k));
            return emit(OpCompositeExtract, w ? m_double : m_float, operands);
        });
    }
    Value single(uint32_t id) {
        Value out;
        out.f[0] = id;
        return out;
    }

    // An fbm() whose arguments are known: one of those the shader works out together (nodes.glsl's Noises).
    bool noise(const std::vector<Value>& a, Value& made) {
        std::vector<double> x, key;
        for (const Value& v : a) {
            if (v.known < 0)
                return false;
            const Known& k = m_known[v.known];
            x.push_back(k.value.v[0]);
            key.push_back(k.uniform ? 1 : 0), key.push_back(k.uniform ? v.known : k.value.v[0]);
        }
        const auto [at, added] = m_noiseOf.try_emplace(key, static_cast<int>(m_noises.size()));
        if (added) {
            if (m_noises.size() == 64) {
                m_noiseOf.erase(at);
                return false;
            }
            Noise n{x[0], {1, 1, 1}, static_cast<uint64_t>(x[2]), static_cast<float>(x[1]), 1};
            if (x.size() == 6) {
                std::copy(x.begin() + 3, x.end(), n.scale);
                n.stretch = static_cast<float>(std::max({std::abs(x[3]), std::abs(x[4]), std::abs(x[5])}));
            }
            m_noises.push_back(n);
        }
        made = single(call("noiseMade_", {integer(at->second)}));
        return true;
    }

    Value step(const Step& s, std::vector<Value>& a, const std::vector<Value>& lets, const Value* below) {
        switch (s.kind) {
        case Node::Const: return number(s.value);
        case Node::Param: return m_params.at(s.index);
        case Node::Map: return single(call("map_", {integer(s.index)}));
        case Node::Position: return parts(call("position_", {}), 3, true);
        case Node::Normal: return parts(call("normal_", {}), 3, false);
        case Node::Stock: return parts(call("stock_", {}), 3, true);
        case Node::StockNormal: return parts(call("stockNormal_", {}), 3, false);
        case Node::Uv: return parts(call("uv_", {}), 2, true);
        case Node::Let: return lets.at(s.index);
        case Node::Below:
            if (!below)
                throw std::runtime_error("nothing below");
            return *below;
        case Node::Member: {
            Value& v = a[0];
            if (v.known >= 0) {
                const Known k = m_known[v.known];
                Value out = know(Val{{k.value.v[s.index], 0, 0}, 1}, k.uniform);
                return out;
            }
            Value out;
            out.place = v.place || (v.id && s.index == 2), out.f[0] = v.f[s.index], out.d[0] = v.d[s.index];
            return out;
        }
        default: break;
        }
        // Of numbers and parameters alone: worked out here, as the CPU does.
        const bool texel = s.kind == Node::Call && (s.fn == Node::Fbm || s.fn == Node::Specks || s.fn == Node::Noise || s.fn == Node::Wave);
        bool all = !texel, uniform = false, place = false;
        for (const Value& v : a) {
            all = all && v.known >= 0;
            uniform = uniform || (v.known >= 0 && m_known[v.known].uniform);
            place = place || v.place;
        }
        if (all) {
            std::vector<Val> values;
            for (const Value& v : a)
                values.push_back(m_known[v.known].value);
            return know(EvalStep(s, values), uniform);
        }
        const auto get = [&](Value& v, int k, bool wide) { return wide ? d(v, k) : f(v, k); };
        const auto unary = [&](uint32_t what) {
            return each(s.size, place, [&](int k, bool wide) { return standard(what, wide ? m_double : m_float, {get(a[0], k, wide)}); });
        };
        switch (s.kind) {
        case Node::Neg:
            return each(s.size, place, [&](int k, bool wide) { return emit(OpFNegate, wide ? m_double : m_float, {get(a[0], k, wide)}); });
        case Node::Add: return binary(OpFAdd, a[0], a[1]);
        case Node::Sub: return binary(OpFSub, a[0], a[1]);
        case Node::Mul: return binary(OpFMul, a[0], a[1]);
        case Node::Div: return binary(OpFDiv, a[0], a[1]);
        default: break;
        }
        switch (s.fn) {
        case Node::Smooth:
            return each(s.size, false, [&](int k, bool) {
                return place ? call("smoothD_", {d(a[0], k), d(a[1], k), d(a[2], k)}) : call("smooth_", {f(a[0], k), f(a[1], k), f(a[2], k)});
            });
        case Node::Mix: return mix(a[0], a[1], a[2], s.size);
        case Node::Clamp01: return clamp01(a[0]);
        case Node::Min:
        case Node::Max:
            return each(s.size, place, [&](int k, bool wide) {
                uint32_t r = get(a[0], k, wide);
                for (size_t j = 1; j < a.size(); ++j)
                    r = standard(s.fn == Node::Min ? FMin : FMax, wide ? m_double : m_float, {r, get(a[j], k, wide)});
                return r;
            });
        case Node::Abs: return unary(FAbs);
        case Node::Sqrt: return unary(Sqrt);
        case Node::Floor: return unary(Floor);
        case Node::Pow: {
            const bool square = a[1].known >= 0 && !m_known[a[1].known].uniform && a[1].n == 1 && m_known[a[1].known].value.v[0] == 2;
            return each(s.size, false, [&](int k, bool) {
                return square ? emit(OpFMul, m_float, {f(a[0], k), f(a[0], k)}) : call("pow_", {f(a[0], k), f(a[1], k)});
            });
        }
        case Node::Sin:
        case Node::Cos:
            return each(s.size, place, [&](int k, bool wide) {
                const bool sine = s.fn == Node::Sin;
                return wide ? call(sine ? "sinD_" : "cosD_", {d(a[0], k)}) : call(sine ? "sinf_" : "cosf_", {f(a[0], k)});
            });
        case Node::Fbm:
            if (Value made; noise(a, made))
                return made;
            if (a.size() == 6)
                return single(call("fbm6_", {d(a[0]), f(a[1]), salt(a[2]), d(a[3]), d(a[4]), d(a[5])}));
            return single(call("fbm_", {d(a[0]), f(a[1]), salt(a[2])}));
        case Node::Specks: return parts(call("specks_", {d(a[0]), f(a[1]), salt(a[2])}), 2, false);
        case Node::Vec: {
            // (components as they come, some known: all brought to one kind)
            return each(3, place, [&](int k, bool wide) { return get(a[k], 0, wide); });
        }
        case Node::Dot:
            return each(1, place, [&](int, bool wide) {
                const uint32_t type = wide ? m_double : m_float;
                uint32_t sum = 0;
                for (int k = 0; k < 3; ++k) {
                    const uint32_t m = emit(OpFMul, type, {get(a[0], k, wide), get(a[1], k, wide)});
                    sum = k ? emit(OpFAdd, type, {sum, m}) : m;
                }
                return sum;
            });
        case Node::Atan2: return single(call("atan2_", {d(a[0]), d(a[1])}));
        case Node::Rand: {
            Value out;
            out.place = true, out.d[0] = call("rand_", {d(a[0]), salt(a[1])});
            return out;
        }
        case Node::Layers: return parts(call("layers_", {d(a[0]), d(a[1]), d(a[2]), salt(a[3])}), 3, true);
        case Node::Noise: return single(call("noise_", {point(a[0]), d(a[1]), f(a[2]), salt(a[3])}));
        case Node::Wave: return single(call("wave_", {point(a[0]), d(a[1]), d(a[2]), d(a[3])}));
        case Node::Grains:
        case Node::GrainPoint: {
            Value none = number(0), one = number(1), noShape = number(-1);
            const bool shape = a.size() > 4;
            const uint32_t speed = emit(OpCompositeConstruct, m_vec3, {f(shape ? a[4] : one), f(shape ? a[5] : one), f(shape ? a[6] : one)});
            const uint32_t g = call("grains_", {point(a[0]), d(a[1]), salt(a[2]), f(a.size() > 3 ? a[3] : none), speed, f(shape ? a[7] : noShape)});
            Value out = parts(g, 3, false, {s.fn == Node::Grains ? 0u : 1u});
            if (s.fn == Node::Grains)
                out.id = true, out.d[2] = emit(OpCompositeExtract, m_double, {g, 2});
            return out;
        }
        default: break;
        }
        throw std::runtime_error("an expression the shaders can't work out");
    }

    std::vector<uint32_t> m_in, m_constants, m_body;
    size_t m_firstFunction = 0, m_bodyFrom = 0, m_bodyTo = 0;
    uint32_t m_next = 0, m_std = 0, m_float = 0, m_double = 0, m_int = 0, m_ulong = 0, m_vec3 = 0, m_dvec3 = 0, m_other = 0;
    std::map<std::string, Function> m_functions;
    std::map<uint32_t, std::string> m_byId;
    std::map<std::vector<uint32_t>, uint32_t> m_made;   // instructions already written, and their results
    std::vector<Known> m_known;
    std::vector<Value> m_params;
    std::vector<double> m_uniforms;
    std::vector<Noise> m_noises;
    std::map<std::vector<double>, int> m_noiseOf;   // (alike by what is written in the material, not by a parameter's value)
};

} // namespace

Shader WriteExpression(const uint32_t* shader, size_t words, const Expr& expr, const std::vector<Val>& params) {
    Writer w(shader, words, "expression_", params);
    w.end(w.expression(expr, {}));
    return w.finish();
}

// bake.cpp's evalLets and shade.
Shader WriteMaterial(const uint32_t* shader, size_t words, const Material::Impl& m, const GraphOptions& o,
                     const std::vector<Val>& params) {
    Writer w(shader, words, "material_", params);
    std::vector<const Expr*> letExpr;
    for (const Material::Impl::Let& let : m.lets)
        letExpr.push_back(&let.expr);
    if (o.fine)
        for (const auto& [let, e] : m.fine.standIns)
            letExpr[let] = &e;
    std::vector<Value> lets(m.letCount);
    for (size_t i = 0; i < m.lets.size(); ++i) {
        const Material::Impl::Let& let = m.lets[i];
        const Value v = w.expression(*letExpr[i], lets);
        if (let.count == 2) {
            for (int k = 0; k < 2; ++k) {
                Value part;
                if (v.known >= 0)
                    throw std::runtime_error("a pair of numbers alone");
                part.place = v.place, part.f[0] = v.f[k], part.d[0] = v.d[k];
                lets[let.first + k] = part;
            }
        } else
            lets[let.first] = v;
    }

    Value channel[Material::Impl::kChannels] = {w.know(Val{{0, 0, 0}, 3}, false), w.number(1), w.number(0), w.number(0)};
    for (size_t li = 0; li < m.layers.size(); ++li) {
        if (o.masked && int(li) == m.mask.layer)
            continue;
        bool cutLater = false;
        if (o.detailed)
            for (const Material::Impl::DetailLayer& d : m.detailLayers)
                cutLater = cutLater || d.layer == int(li);
        for (const Material::Impl::Op& op : m.layers[li].ops) {
            if ((cutLater && op.channel != Material::Impl::Height) || (op.channel == Material::Impl::Height && !o.height))
                continue;
            Value& below = channel[op.channel];
            const uint8_t n = op.channel == Material::Impl::Albedo ? 3 : 1;
            const Value to = w.expression(op.to, lets, &below);
            if (op.blend)
                below = w.mix(below, to, w.expression(op.mask, lets, &below), n);
            else if (to.n == n)
                below = to;
            else {
                // (a number for every channel; or a colour's first)
                Value v = to;
                below = w.mix(v, v, w.number(0), n);
            }
        }
    }
    w.output3(channel[Material::Impl::Albedo]);
    if (o.masked)
        w.output(0, w.clamp01(w.binary(OpFDiv, lets[m.mask.noise], w.number(m.mask.noiseMax))));
    w.output(2, channel[Material::Impl::Roughness]);
    w.output(3, channel[Material::Impl::Metalness]);
    if (o.height)
        w.output(5, channel[Material::Impl::Height]);
    if (o.detailed)
        for (size_t k = 0; k < m.detailLayers.size(); ++k) {
            const Material::Impl::DetailLayer& d = m.detailLayers[k];
            const Value field = w.binary(OpFSub, w.binary(OpFAdd, w.number(0.5), w.expression(d.field, lets)), w.number(d.at));
            w.output(k == 0 ? 1 : 4, w.larger(w.clamp01(field), w.clamp01(w.expression(d.others, lets))));
        }
    if (o.fine)
        w.output(1, w.clamp01(w.expression(m.fine.amount, lets)));
    if (m.mask.on)
        w.output(6, lets[m.mask.placement]);
    for (int k = 0; k < 3; ++k)
        if (m.debug[k] >= 0)
            w.output(7 + k, lets[m.debug[k]]);
    w.end();
    return w.finish();
}

} // namespace patina::gpu
