#include "spirv_graph.hpp"

#include "../expr_program.hpp"
#include "../texel_shader.hpp"

#include <array>
#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

namespace patina::gpu {

using namespace detail;

namespace {

using Node = Expr::Node;
using Step = Expr::Program::Step;

// The few parts of SPIR-V used here.
enum Op : uint32_t {
    OpName = 5, OpExtInstImport = 11, OpExtInst = 12, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpConstant = 43,
    OpFunction = 54, OpFunctionEnd = 56, OpFunctionCall = 57, OpCompositeConstruct = 80, OpCompositeExtract = 81,
    OpConvertFToU = 109, OpFNegate = 127, OpFAdd = 129, OpFSub = 131, OpFMul = 133,
    OpLabel = 248, OpReturn = 253, OpReturnValue = 254,
};
enum Std : uint32_t { FAbs = 4, Floor = 8, FMin = 37, FMax = 40 };

// The floor of a sine this many times larger is a random number (fract(sin(n) * 43758.5)), of digits that hang on the last
// bits of a float: another on each device. A sine that turns a point or bends a line is no such thing.
constexpr float kHashLikeScale = 5000;

// What of a texel's look out1_ is given (shaders/material.glsl).
enum LookOutput {
    MaskNoise = 0, Detail = 1, Roughness = 2, Metalness = 3, SecondDetail = 4, Height = 5, Placement = 6, FirstDebug = 7,
    ExtraAmount = 10, ExtraDepth = 11, Scattered = 12, Straight = 13,
};

// A value: one number a component. Known: worked out here, from numbers and parameters alone (its place in
// Writer::m_known); else each component's id.
struct Value {
    uint8_t n = 1;
    int known = -1;
    uint32_t f[3] = {0, 0, 0};
    bool stock = false;   // the texel in the stock, as it is
};

class Writer {
public:
    Writer(const uint32_t* shader, size_t words, const char* function, const std::vector<Val>& params)
      : m_in(shader, shader + words) {
        for (const Val& v : params)
            m_params.push_back(constantOf(v, true));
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
            else if (op == OpTypeFloat && w[2] == 32)
                m_float = w[1];
            else if (op == OpTypeInt && w[2] == 32 && w[3] == 1)
                m_int = w[1];
            else if (op == OpTypeInt && w[2] == 64 && w[3] == 0)
                m_ulong = w[1];
            else if (op == OpTypeVector && w[3] == 3)
                (w[2] == m_float ? m_vec3 : m_vec2) = w[1];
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
        if (!m_bodyTo || !m_std || !m_float || !m_int || !m_ulong || !m_vec3)
            throw std::runtime_error(std::string("a shader without ") + function);
    }

    // With no shader to write into: the body alone, for text().
    explicit Writer(const std::vector<Val>& params) {
        for (const Val& v : params)
            m_params.push_back(constantOf(v, true));
        m_std = 1, m_float = 2, m_int = 3, m_ulong = 4, m_vec3 = 5, m_vec2 = 6, m_next = 7;
        const uint32_t grain = m_next++, nothing = m_next++;
        const std::pair<const char*, uint32_t> functions[] = {   // (shaders/nodes.glsl, read.glsl, material.glsl)
            {"position_", m_vec3}, {"normal_", m_vec3}, {"uv_", m_vec3}, {"stock_", m_vec3}, {"stockNormal_", m_vec3},
            {"uniform_", m_float}, {"map_", m_float}, {"div_", m_float}, {"sqrt_", m_float}, {"smooth_", m_float}, {"pow_", m_float}, {"sin_", m_float}, {"cos_", m_float},
            {"atan2_", m_float}, {"noiseMade_", m_float}, {"fbm_", m_float}, {"fbm6_", m_float}, {"noise_", m_float}, {"noiseBy_", m_float}, {"randEvery_", m_float}, {"layersEvery_", m_vec3}, {"grainsBy_", grain},
            {"wave_", m_float}, {"inside_", m_float}, {"line_", m_float}, {"specks_", m_vec2}, {"rand_", m_float}, {"layers_", m_vec3}, {"grains_", grain}, {"grainEdge_", m_float}, {"image_", m_vec3}, {"imageCover_", m_float},
            {"out1_", nothing}, {"out3_", nothing}};
        for (const auto& [name, type] : functions)
            m_functions[name] = {m_next, type}, m_byId[m_next++] = name;
        m_grain = grain, m_nothing = nothing;
    }

    // The body as GLSL ES.
    ShaderText text() const { return {TextOf(*this).write(), m_uniforms, m_noises, mapsRead()}; }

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
        out.maps = mapsRead();
        return out;
    }

    std::vector<int> mapsRead() const { return {m_maps.begin(), m_maps.end()}; }

    Value constantOf(const Val& v, bool uniform) {
        Value out;
        out.n = v.n;
        out.known = static_cast<int>(m_known.size());
        m_known.push_back({v, uniform});
        return out;
    }
    Value number(double x) { return constantOf(Val{{static_cast<float>(x), 0, 0}, 1}, false); }

    // An expression's value; `below` for a layer's.
    Value expression(const Expr& e, const std::vector<Value>& lets, const Value* below = nullptr, const Value* under = nullptr) {
        const Expr::Program* p = e.program();
        if (!p)
            throw std::runtime_error("no expression");
        std::vector<Value> slot;
        for (const Step& s : p->steps) {
            std::vector<Value> args;
            for (int k = 0; k < s.argCount; ++k)
                args.push_back(slot[p->args[s.firstArg + k]]);
            slot.push_back(step(s, args, lets, below, under));
        }
        return slot.back();
    }

    // Component k (a single number is every component).
    uint32_t component(const Value& v, int k = 0) {
        k = v.n == 1 ? 0 : k;
        return v.known >= 0 ? componentOf(v.known, k) : v.f[k];
    }

    Value mix(const Value& a, const Value& b, const Value& t, uint8_t n) {
        return each(n, [&](int k) {
            const uint32_t x = component(a, k);
            return emit(OpFAdd, m_float, {x, emit(OpFMul, m_float, {emit(OpFSub, m_float, {component(b, k), x}), component(t, k)})});
        });
    }
    Value clamp01(const Value& a) {
        const Value low = number(0), high = number(1);
        return each(a.n, [&](int k) { return standard(FMin, {component(high), standard(FMax, {component(low), component(a, k)})}); });
    }
    Value larger(const Value& a, const Value& b) {
        return each(1, [&](int) { return standard(FMax, {component(a), component(b)}); });
    }
    Value binary(Op op, const Value& a, const Value& b) {
        return each(std::max(a.n, b.n), [&](int k) { return emit(op, m_float, {component(a, k), component(b, k)}); });
    }

    Value quotient(const Value& a, const Value& b) { return single(call("div_", {component(a), component(b)})); }

    void output(int what, Value v) { call("out1_", {integer(what), component(v)}, false); }
    void output3(Value v) { call("out3_", {emit(OpCompositeConstruct, m_vec3, {component(v, 0), component(v, 1), component(v, 2)})}, false); }
    void end() { m_body.push_back(1u << 16 | OpReturn); }
    void end(Value v) {
        const uint32_t id = component(v);   // (may write into the body itself)
        m_body.insert(m_body.end(), {2u << 16 | OpReturnValue, id});
    }

private:
    // The few instructions emit() is given, one line each.
    class TextOf {
    public:
        explicit TextOf(const Writer& writer) : w(writer) {}

        std::string write() {
            nameConstants();
            std::string out;
            for (size_t at = 0; at < w.m_body.size(); at += w.m_body[at] >> 16)
                out += line({&w.m_body[at], w.m_body[at] >> 16});
            return out;
        }

    private:
        using Instruction = std::span<const uint32_t>;   // its length and operation, its type, its result, its operands

        static std::string literal(float v) {
            if (!std::isfinite(v))
                return std::format("uintBitsToFloat({}u)", std::bit_cast<uint32_t>(v));
            std::string s = std::format("{:.9g}", v);
            if (s.find_first_of(".e") == std::string::npos)
                s += ".0";
            return v < 0 || std::signbit(v) ? "(" + s + ")" : s;
        }
        const char* typeName(uint32_t type) const {
            return type == w.m_vec3 ? "vec3" : type == w.m_vec2 ? "vec2" : type == w.m_ulong ? "uvec2" : type == w.m_grain ? "Grain" : "float";
        }

        void nameConstants() {
            for (size_t at = 0; at < w.m_constants.size(); at += w.m_constants[at] >> 16) {
                const uint32_t *c = &w.m_constants[at], type = c[1], id = c[2];
                if (type == w.m_float)
                    m_numbers[id] = std::bit_cast<float>(c[3]);
                m_names[id] = type == w.m_float ? literal(std::bit_cast<float>(c[3]))
                              : type == w.m_int ? std::to_string(static_cast<int32_t>(c[3]))
                                                : std::format("uvec2({}u, {}u)", c[3], c[4]);
            }
        }

        std::string line(Instruction in) {
            const uint32_t op = in[0] & 0xffff;
            if (op == OpReturn)
                return {};
            if (op == OpReturnValue)
                return "    return " + m_names.at(in[1]) + ";\n";
            const uint32_t type = in[1], id = in[2];
            refuseHashOfSine(op, in);
            const std::string value = valueOf(op, in);
            if (type == w.m_nothing)
                return "    " + value + ";\n";
            m_names[id] = "v" + std::to_string(id);
            m_types[id] = type;
            return std::format("    {} v{} = {};\n", typeName(type), id, value);
        }

        std::string valueOf(uint32_t op, Instruction in) const {
            const auto list = [&](size_t from) {
                std::string s;
                for (size_t k = from; k < in.size(); ++k)
                    s += (k > from ? ", " : "") + m_names.at(in[k]);
                return s;
            };
            const auto between = [&](const char* sign) { return m_names.at(in[3]) + sign + m_names.at(in[4]); };
            switch (op) {
            case OpFAdd: return between(" + ");
            case OpFSub: return between(" - ");
            case OpFMul: return between(" * ");
            case OpFNegate: return "-" + m_names.at(in[3]);
            case OpConvertFToU: return "Whole(" + m_names.at(in[3]) + ")";
            case OpCompositeConstruct: return "vec3(" + list(3) + ")";
            case OpCompositeExtract: {
                static const char* const kParts[] = {".x", ".y", ".z"};
                const std::string whole = m_names.at(in[3]);
                return m_types.at(in[3]) == w.m_grain ? whole + (in[4] == 0 ? ".at" : ".local") + kParts[in[5]] : whole + kParts[in[4]];
            }
            case OpExtInst: {
                const uint32_t f = in[4];
                return (f == FAbs ? "abs(" : f == Floor ? "floor(" : f == FMin ? "min(" : "max(") + list(5) + ")";
            }
            case OpFunctionCall: return w.m_byId.at(in[3]) + "(" + list(4) + ")";
            default: throw std::runtime_error("an instruction with no text");
            }
        }

        // Keeps how many times larger than a sine each value is that comes of one.
        void refuseHashOfSine(uint32_t op, Instruction in) {
            const std::string called = op == OpFunctionCall ? w.m_byId.at(in[3]) : "";
            float scale = called == "sin_" || called == "cos_" ? 1.0f : 0.0f;
            const size_t first = op == OpFunctionCall ? 4 : op == OpExtInst ? 5 : 3, end = op == OpCompositeExtract ? 4 : in.size();
            for (size_t k = first; k < end; ++k)
                if (const auto from = m_sineScales.find(in[k]); from != m_sineScales.end())
                    scale = std::max(scale, from->second);
            if (scale > 0 && op == OpFMul)
                for (const uint32_t k : {in[3], in[4]})
                    if (const auto by = m_numbers.find(k); by != m_numbers.end())
                        scale *= std::max(1.0f, std::abs(by->second));
            if (scale > 0)
                m_sineScales[in[2]] = scale;
            if (scale > kHashLikeScale && op == OpExtInst && in[4] == Floor)
                throw std::runtime_error("the floor of a sine is another on each device (for a random number, use rand)");
        }

        const Writer& w;
        std::map<uint32_t, std::string> m_names;     // each value's: a variable, or a number as written
        std::map<uint32_t, uint32_t> m_types;
        std::map<uint32_t, float> m_numbers, m_sineScales;
    };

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
    uint32_t standard(uint32_t what, std::vector<uint32_t> operands) {
        operands.insert(operands.begin(), {m_std, what});
        return emit(OpExtInst, m_float, operands);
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
    uint32_t componentOf(int index, int k) {
        Known& v = m_known[index];
        const float x = v.value.v[k];
        if (!v.uniform)
            return constant(m_float, {std::bit_cast<uint32_t>(x)});
        if (v.place[k] < 0) {
            v.place[k] = static_cast<int>(m_uniforms.size());
            m_uniforms.push_back(x);
        }
        return call("uniform_", {integer(v.place[k])});
    }
    // A noise's salt: a whole number, 64 bits.
    uint32_t salt(const Value& v) {
        if (v.known >= 0 && !m_known[v.known].uniform) {
            const uint64_t x = static_cast<uint64_t>(m_known[v.known].value.v[0]);
            return constant(m_ulong, {static_cast<uint32_t>(x), static_cast<uint32_t>(x >> 32)});
        }
        return emit(OpConvertFToU, m_ulong, {component(v)});
    }
    uint32_t point(const Value& v) { return emit(OpCompositeConstruct, m_vec3, {component(v, 0), component(v, 1), component(v, 2)}); }

    template <class F>
    Value each(uint8_t n, F&& component) {
        Value out;
        out.n = n;
        for (int k = 0; k < n; ++k)
            out.f[k] = component(k);
        return out;
    }
    // A call's vector, taken apart.
    Value parts(uint32_t id, uint8_t n, std::vector<uint32_t> path = {}) {
        return each(n, [&](int k) {
            std::vector<uint32_t> operands = {id};
            operands.insert(operands.end(), path.begin(), path.end());
            operands.push_back(static_cast<uint32_t>(k));
            return emit(OpCompositeExtract, m_float, operands);
        });
    }
    Value single(uint32_t id) {
        Value out;
        out.f[0] = id;
        return out;
    }

    // An fbm(), or a noise() of the stock, whose numbers are known: one of those the shader works out together (nodes.glsl's
    // Noises).
    bool noise(const std::vector<Value>& a, Value& made) {
        const bool ofStock = a[0].stock;
        std::vector<float> x, key{ofStock ? 1.0f : 0.0f};
        for (size_t i = ofStock; i < a.size(); ++i) {
            const Value& v = a[i];
            if (v.known < 0)
                return false;
            const Known& k = m_known[v.known];
            x.push_back(k.value.v[0]);
            key.push_back(k.uniform ? 1 : 0), key.push_back(k.uniform ? static_cast<float>(v.known) : k.value.v[0]);
        }
        const auto [at, added] = m_noiseOf.try_emplace(key, static_cast<int>(m_noises.size()));
        if (added) {
            if (m_noises.size() == 64) {
                m_noiseOf.erase(at);
                return false;
            }
            Noise n{x[0], {1, 1, 1}, static_cast<uint64_t>(x[2]), x[1], ofStock ? -1.0f : 1.0f};
            if (x.size() == 6) {
                std::copy(x.begin() + 3, x.end(), n.scale);
                n.stretch = std::max({std::abs(x[3]), std::abs(x[4]), std::abs(x[5])});
            }
            m_noises.push_back(n);
        }
        made = single(call("noiseMade_", {integer(at->second)}));
        return true;
    }

    Value step(const Step& s, std::vector<Value>& a, const std::vector<Value>& lets, const Value* below, const Value* under) {
        switch (s.kind) {
        case Node::Const: return number(s.value);
        case Node::Param: return m_params.at(s.index);
        case Node::Map: m_maps.insert(s.index); return single(call("map_", {integer(s.index)}));
        case Node::Position: return parts(call("position_", {}), 3);
        case Node::Normal: return parts(call("normal_", {}), 3);
        case Node::Stock: {
            Value v = parts(call("stock_", {}), 3);
            v.stock = true;
            return v;
        }
        case Node::StockNormal: return parts(call("stockNormal_", {}), 3);
        case Node::Uv: return parts(call("uv_", {}), 2);
        case Node::Let: return lets.at(s.index);
        case Node::Below:
            if (!below)
                throw std::runtime_error("nothing below");
            return *below;
        case Node::Under:
            if (!under)
                throw std::runtime_error("nothing under");
            return under[s.index];
        case Node::Member: {
            const Value& v = a[0];
            if (v.known >= 0) {
                const Known k = m_known[v.known];
                Value out = constantOf(Val{{k.value.v[s.index], 0, 0}, 1}, k.uniform);
                return out;
            }
            Value out;
            out.f[0] = v.f[s.index];
            return out;
        }
        default: break;
        }
        // Of numbers and parameters alone: worked out here, as the CPU does.
        bool all = !ReadsTexel(s), uniform = false;
        for (const Value& v : a) {
            all = all && v.known >= 0;
            uniform = uniform || (v.known >= 0 && m_known[v.known].uniform);
        }
        if (all) {
            std::vector<Val> values;
            for (const Value& v : a)
                values.push_back(m_known[v.known].value);
            return constantOf(EvalStep(s, values), uniform);
        }
        const auto unary = [&](uint32_t what) { return each(s.size, [&](int k) { return standard(what, {component(a[0], k)}); }); };
        const auto calls = [&](const char* name) {   // component by component
            return each(s.size, [&](int k) {
                std::vector<uint32_t> args;
                for (const Value& v : a)
                    args.push_back(component(v, k));
                return call(name, args);
            });
        };
        switch (s.kind) {
        case Node::Neg: return each(s.size, [&](int k) { return emit(OpFNegate, m_float, {component(a[0], k)}); });
        case Node::Add: return binary(OpFAdd, a[0], a[1]);
        case Node::Sub: return binary(OpFSub, a[0], a[1]);
        case Node::Mul: return binary(OpFMul, a[0], a[1]);
        case Node::Div: return calls("div_");
        default: break;
        }
        switch (s.fn) {
        case Node::Smooth: return calls("smooth_");
        case Node::Mix: return mix(a[0], a[1], a[2], s.size);
        case Node::Clamp01: return clamp01(a[0]);
        case Node::Min:
        case Node::Max:
            return each(s.size, [&](int k) {
                uint32_t r = component(a[0], k);
                for (size_t j = 1; j < a.size(); ++j)
                    r = standard(s.fn == Node::Min ? FMin : FMax, {r, component(a[j], k)});
                return r;
            });
        case Node::Abs: return unary(FAbs);
        case Node::Sqrt: return calls("sqrt_");
        case Node::Floor: return unary(Floor);
        case Node::Pow: return calls("pow_");
        case Node::Sin: return calls("sin_");
        case Node::Cos: return calls("cos_");
        case Node::Fbm:
            if (Value made; noise(a, made))
                return made;
            if (a.size() == 6)
                return single(call("fbm6_", {component(a[0]), component(a[1]), salt(a[2]), component(a[3]), component(a[4]), component(a[5])}));
            return single(call("fbm_", {component(a[0]), component(a[1]), salt(a[2])}));
        case Node::Specks: return parts(call("specks_", {component(a[0]), component(a[1]), salt(a[2])}), 2);
        case Node::Vec: return each(3, [&](int k) { return component(a[k]); });
        case Node::Dot:
            return each(1, [&](int) {
                uint32_t sum = 0;
                for (int k = 0; k < 3; ++k) {
                    const uint32_t m = emit(OpFMul, m_float, {component(a[0], k), component(a[1], k)});
                    sum = k ? emit(OpFAdd, m_float, {sum, m}) : m;
                }
                return sum;
            });
        case Node::Atan2: return single(call("atan2_", {component(a[0]), component(a[1])}));
        case Node::Rand:
            if (a.size() > 2)   // (here and below: in a texture that repeats, repeating.cpp's)
                return single(call("randEvery_", {component(a[0]), salt(a[1]), component(a[2])}));
            return single(call("rand_", {component(a[0]), salt(a[1])}));
        case Node::Layers:
            if (a.size() > 4)
                return parts(call("layersEvery_", {component(a[0]), component(a[1]), component(a[2]), salt(a[3]), component(a[4])}), 3);
            return parts(call("layers_", {component(a[0]), component(a[1]), component(a[2]), salt(a[3])}), 3);
        case Node::Noise:
            if (a.size() > 4)
                return single(call("noiseBy_", {point(a[0]), component(a[1]), component(a[2]), salt(a[3]), point(a[4]), point(a[5])}));
            if (Value made; a[0].stock && noise(a, made))
                return made;
            return single(call("noise_", {point(a[0]), component(a[1]), component(a[2]), salt(a[3])}));
        case Node::Wave: return single(call("wave_", {point(a[0]), component(a[1]), component(a[2]), component(a[3])}));
        case Node::Inside: return single(call("inside_", {component(a[0]), component(a.size() > 1 ? a[1] : number(1))}));
        case Node::Line: return single(call("line_", {component(a[0]), component(a[1]), component(a.size() > 2 ? a[2] : number(1))}));
        case Node::Image: return parts(call("image_", {integer(s.index), component(a[0]), component(a[1]), component(a[2])}), 3);
        case Node::ImageCover: return single(call("imageCover_", {integer(s.index), component(a[0]), component(a[1]), component(a[2])}));
        case Node::Grains:
        case Node::GrainPoint:
        case Node::GrainEdge: {
            const size_t own = a.size() - (s.fn == Node::GrainEdge);
            const Value none = number(0), one = number(1), noShape = number(-1);
            const bool shape = own > 4;
            const uint32_t speed = emit(OpCompositeConstruct, m_vec3, {component(shape ? a[4] : one), component(shape ? a[5] : one), component(shape ? a[6] : one)});
            std::vector<uint32_t> of = {point(a[0]), component(a[1]), salt(a[2]), component(own > 3 ? a[3] : none), speed, component(shape ? a[7] : noShape)};
            if (own > 8)
                of.insert(of.end(), {point(a[8]), point(a[9])});
            const uint32_t g = call(own > 8 ? "grainsBy_" : "grains_", of);
            if (s.fn == Node::GrainEdge)
                return single(call("grainEdge_", {g, point(a[own])}));
            return parts(g, 3, {s.fn == Node::Grains ? 0u : 1u});
        }
        default: break;
        }
        throw std::runtime_error("an expression the shaders can't work out");
    }

    std::vector<uint32_t> m_in, m_constants, m_body;
    size_t m_firstFunction = 0, m_bodyFrom = 0, m_bodyTo = 0;
    uint32_t m_next = 0, m_std = 0, m_float = 0, m_int = 0, m_ulong = 0, m_vec3 = 0, m_vec2 = 0;
    uint32_t m_grain = 0, m_nothing = 0;   // (text() only)
    std::map<std::string, Function> m_functions;
    std::map<uint32_t, std::string> m_byId;
    std::map<std::vector<uint32_t>, uint32_t> m_made;   // instructions already written, and their results
    std::vector<Known> m_known;
    std::vector<Value> m_params;
    std::vector<float> m_uniforms;
    std::vector<Noise> m_noises;
    std::set<int> m_maps;   // read so far
    std::map<std::vector<float>, int> m_noiseOf;   // (alike by what is written in the material, not by a parameter's value)
};

// (These do as the CPU does: TexelShader.)

// (the lets that no layer, mask, detail or debug value reads: left out, whatever is drawn of those)
std::vector<char> LetsWritten(const Material::Impl& m, const std::vector<const Expr*>& letExpr) {
    std::vector<int> maps, read(m.debug, m.debug + 3);
    if (m.mask.on)
        read.insert(read.end(), {m.mask.placement, m.mask.noise});
    for (const Material::Impl::Layer& layer : m.layers) {
        for (const Material::Impl::Op& op : layer.ops)
            op.to.references(maps, read), op.mask.references(maps, read);
        layer.over.references(maps, read);
    }
    for (const Material::Impl::DetailLayer& d : m.detailLayers)
        d.field.references(maps, read), d.bakedMask.references(maps, read);
    m.fineDetail.amount.references(maps, read);
    return LetsRead(m, letExpr, read);
}

std::vector<Value> WriteLets(Writer& w, const Material::Impl& m, const GraphOptions& o) {
    std::vector<const Expr*> letExpr;
    for (const Material::Impl::Let& let : m.lets)
        letExpr.push_back(&let.expr);
    if (o.fine)
        for (const auto& [let, e] : m.fineDetail.bakedValues)
            letExpr[let] = &e;
    const std::vector<char> written = LetsWritten(m, letExpr);
    std::vector<Value> lets(m.letCount);
    for (size_t i = 0; i < m.lets.size(); ++i) {
        if (!written[i])
            continue;
        const Material::Impl::Let& let = m.lets[i];
        const Value v = w.expression(*letExpr[i], lets);
        if (let.count == 2) {
            for (int k = 0; k < 2; ++k) {
                Value part;
                if (v.known >= 0)
                    throw std::runtime_error("a pair of numbers alone");
                part.f[0] = v.f[k];
                lets[let.first + k] = part;
            }
        } else
            lets[let.first] = v;
    }
    return lets;
}

using Channels = std::array<Value, Material::Impl::kChannels>;

Channels WriteLayers(Writer& w, const Material::Impl& m, const GraphOptions& o, const std::vector<Value>& lets) {
    Channels channel = {w.constantOf(Val{{0, 0, 0}, 3}, false), w.number(1), w.number(0), w.number(0), w.number(0), w.number(0), w.number(1), w.number(0)};
    if (m.extra.what != Material::Impl::SecondLook::None)
        channel[Material::Impl::ExtraDepth] = w.expression(m.extra.least, {});
    const Channels nothing = channel;
    std::vector<Channels> there;   // what each look being painted goes over
    const auto wanted = [&](int c) { return c == Material::Impl::Height ? o.height || m.readsUnder : o.light || !Material::Impl::OfLight(Material::Impl::Channel(c)); };
    for (size_t li = 0; li < m.layers.size(); ++li) {
        if (o.masked && int(li) == m.mask.layer)
            continue;
        if (m.layers[li].fresh)
            there.push_back(std::exchange(channel, nothing));
        bool cutLater = false;
        if (o.detailed)
            for (const Material::Impl::DetailLayer& d : m.detailLayers)
                cutLater = cutLater || d.layer == int(li);
        Value under[4];
        std::copy(channel.begin(), channel.begin() + 4, under);
        for (const Material::Impl::Op& op : m.layers[li].ops) {
            if ((cutLater && op.channel != Material::Impl::Height) || !wanted(op.channel))
                continue;   // (a height nobody asked for, unless a layer reads it)
            Value& below = channel[op.channel];
            const uint8_t n = op.channel == Material::Impl::Albedo ? 3 : 1;
            const Value to = w.expression(op.to, lets, &below, under);
            if (op.blend)
                below = w.mix(below, to, w.expression(op.mask, lets, &below, under), n);
            else if (to.n == n)
                below = to;
            else {
                // (a number for every channel; or a colour's first)
                Value v = to;
                below = w.mix(v, v, w.number(0), n);
            }
        }
        if (m.layers[li].puts) {
            // (TexelShader::putOver's)
            const Value much = w.clamp01(w.expression(m.layers[li].over, lets));
            const Channels& was = there.back();
            for (int c = 0; c < Material::Impl::kChannels; ++c) {
                if (!wanted(c))
                    continue;
                Value look = channel[c];
                if (c == Material::Impl::Transmission)
                    look = w.binary(OpFMul, look, was[c]);
                if (c == Material::Impl::Haze)
                    look = w.larger(look, was[c]);
                channel[c] = c == Material::Impl::Height ? w.binary(OpFAdd, was[c], w.binary(OpFMul, look, much))
                                                         : w.mix(was[c], look, much, c == Material::Impl::Albedo ? 3 : 1);
            }
            there.pop_back();
        }
    }
    return channel;
}

void WriteLook(Writer& w, const Material::Impl& m, const GraphOptions& o) {
    const std::vector<Value> lets = WriteLets(w, m, o);
    const Channels channel = WriteLayers(w, m, o, lets);
    w.output3(channel[Material::Impl::Albedo]);
    if (o.masked)
        w.output(MaskNoise, w.clamp01(w.quotient(lets[m.mask.noise], w.number(m.mask.noiseMax))));
    w.output(Roughness, channel[Material::Impl::Roughness]);
    w.output(Metalness, channel[Material::Impl::Metalness]);
    if (o.height)
        w.output(Height, channel[Material::Impl::Height]);
    if (o.detailed)
        for (size_t k = 0; k < m.detailLayers.size(); ++k) {
            const Material::Impl::DetailLayer& d = m.detailLayers[k];
            const Value field = w.binary(OpFSub, w.binary(OpFAdd, w.number(0.5), w.expression(d.field, lets)), w.number(d.at));
            w.output(k == 0 ? Detail : SecondDetail, w.larger(w.clamp01(field), w.clamp01(w.expression(d.bakedMask, lets))));
        }
    if (o.fine)
        w.output(Detail, w.clamp01(w.expression(m.fineDetail.amount, lets)));
    if (m.extra.what != Material::Impl::SecondLook::None) {
        const Value least = w.expression(m.extra.least, {}), most = w.expression(m.extra.most, {});
        w.output(ExtraAmount, w.clamp01(channel[Material::Impl::Extra]));
        w.output(ExtraDepth, w.clamp01(w.quotient(w.binary(OpFSub, channel[Material::Impl::ExtraDepth], least), w.binary(OpFSub, most, least))));
    }
    if (o.light) {
        const Value through = w.clamp01(channel[Material::Impl::Transmission]), haze = w.clamp01(channel[Material::Impl::Haze]);
        w.output(Scattered, w.binary(OpFMul, through, haze));
        w.output(Straight, w.binary(OpFMul, through, w.binary(OpFSub, w.number(1), haze)));
    }
    if (m.mask.on)
        w.output(Placement, lets[m.mask.placement]);
    for (int k = 0; k < 3; ++k)
        if (m.debug[k] >= 0)
            w.output(FirstDebug + k, lets[m.debug[k]]);
    w.end();
}

} // namespace

Shader WriteExpression(const uint32_t* shader, size_t words, const Expr& expr, const std::vector<Val>& params) {
    Writer w(shader, words, "expression_", params);
    w.end(w.expression(expr, {}));
    return w.finish();
}

Shader WriteMaterial(const uint32_t* shader, size_t words, const Material::Impl& m, const GraphOptions& o,
                     const std::vector<Val>& params) {
    Writer w(shader, words, "material_", params);
    WriteLook(w, m, o);
    return w.finish();
}

ShaderText WriteExpressionText(const Expr& expr, const std::vector<Val>& params) {
    Writer w(params);
    w.end(w.expression(expr, {}));
    return w.text();
}

ShaderText WriteMaterialText(const Material::Impl& m, const GraphOptions& o, const std::vector<Val>& params) {
    Writer w(params);
    WriteLook(w, m, o);
    return w.text();
}

} // namespace patina::gpu
