// Sub-flows: their definitions, and what a material that uses them stands for in plain stages. A stage inside one is called
// NAME_its own name, an input is a parameter or a value of that kind, and an output is what it is worked out from. So nothing
// that bakes knows of them, and one material can have many of the same.

#include "stages_impl.hpp"

#include "expr.hpp"
#include "material_impl.hpp"
#include "threads.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>
#include <stdexcept>

namespace patina {

using json::Value;

namespace detail {
namespace {

std::string In(const std::string& s) { return "(" + s + ")"; }

// Magnus's formula (over water; over ice below 0): the temperature at which air with this much water in it is full of it.
double Saturated(double air, double humidity, double a, double b) {
    const double g = std::log(std::clamp(humidity, 1e-4, 1.0)) + 17.62 * air / (243.12 + air);
    return b * g / (a - g);
}

// An expression with some of its names changed: `values` as they stand alone, `params` those after a $.
std::string Renamed(const std::string& text, const std::map<std::string, std::string>& values, const std::map<std::string, std::string>& params) {
    std::string out;
    const auto letter = [&](size_t i) { return i < text.size() && (std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_'); };
    for (size_t i = 0; i < text.size();) {
        const bool param = text[i] == '$';
        const size_t from = i + param;
        if (!letter(from)) {
            out += text[i++];
            continue;
        }
        const bool number = std::isdigit(static_cast<unsigned char>(text[from])), member = i > 0 && text[i - 1] == '.';
        size_t to = from;
        while (letter(to) || (number && to < text.size() && text[to] == '.'))
            ++to;
        const std::string name = text.substr(from, to - from);
        const size_t next = text.find_first_not_of(" \t\n", to);
        const bool call = next != std::string::npos && text[next] == '(';
        const auto& names = param ? params : values;
        const auto it = names.find(name);
        if (number || member || (call && !param) || it == names.end())
            out.append(text, i, to - i);
        else
            out += it->second;
        i = to;
    }
    return out;
}

float Evaluated(const std::string& text, const MaterialChain& c, const std::string& where) {
    detail::ExprNames names;
    std::vector<detail::Val> values;
    for (const MaterialChain::Param& p : c.params) {
        names.params.push_back(p.name), names.paramSizes.push_back(static_cast<uint8_t>(p.value.size()));
        detail::Val v{{0, 0, 0}, static_cast<uint8_t>(p.value.size())};
        std::copy(p.value.begin(), p.value.end(), v.v);
        values.push_back(v);
    }
    names.texel = false;
    try {
        detail::ExprContext at;
        at.params = values.data();
        const detail::Expr e = detail::Expr::Compile(text, names);
        if (e.size() != 1)
            Fail(where, "a number expected");
        return e.eval(at).v[0];
    } catch (const std::runtime_error& e) {
        Fail(where, e.what());
    }
}

bool Word(const std::string& s, size_t from = 0) {
    return s.size() > from && !std::isdigit(static_cast<unsigned char>(s[from])) &&
           std::all_of(s.begin() + static_cast<std::ptrdiff_t>(from), s.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
}
// A name, a parameter or a number: as good in any place as a value of its own.
bool Plain(const std::string& s) {
    return Word(s) || (s[0] == '$' && Word(s, 1)) || (!s.empty() && s.find_first_not_of("0123456789.") == std::string::npos);
}
std::string Trimmed(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\n"), b = s.find_last_not_of(" \t\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// Each inside the one before.
// Each with whose it is: a material's own can have the name of a built-in one that is inside it.
using BeingRead = std::pair<std::string, const MaterialChain*>;
std::vector<BeingRead>& DefinitionsBeingRead() {
    static thread_local std::vector<BeingRead> open;
    return open;
}

void CheckName(const std::string& where, const std::string& name) {
    if (!Word(name) || name == "type" || name == "name" || name == "description")
        Fail(where, "\"" + name + "\" can't be a name here");
}

Definition::Input ReadInput(const std::string& where, const std::string& name, const Value& given) {
    CheckName(where + ": inputs", name);
    Definition::Input input{name, {}, given};
    if (given.type == Value::Object) {
        const Value *standard = given.get("default"), *about = given.get("description"), *least = given.get("least"), *most = given.get("most");
        if (!standard)
            Fail(where + ": inputs." + name, "a \"default\" expected");
        input.standard = *standard;
        input.description = about ? about->s : "";
        input.limited = least && most;
        input.least = least ? least->n : 0, input.most = most ? most->n : 0;
    }
    const Value& s = input.standard;
    if (s.type != Value::Number && s.type != Value::String && !(s.type == Value::Array && s.a.size() == 3))
        Fail(where + ": inputs." + name, "a number, a colour or an expression expected");
    return input;
}

// Whether its stages paint or grow, and which of its outputs are maps.
void LookThroughStages(Definition& d, const std::string& where, const MaterialChain* in) {
    std::set<std::string> maps, made;
    for (const Value& v : d.stages) {
        const Value *t = v.get("type"), *n = v.get("name");
        if (!t || t->type != Value::String)
            Fail(where + ": stages", "a type expected");
        const std::string type = t->s, own = n ? n->s : "";
        for (const std::string& one : Listed(own))
            if (!made.insert(one).second && type != "layer" && type != "growth")
                Fail(where, "there is a \"" + one + "\" already");
        if (type == "mask")
            Fail(where, "a mask is a material's own, not a sub-flow's");
        if (type == "layer" || type == "growth")
            d.look = true, d.growth = d.growth || type == "growth";
        else if (const auto inner = DefinitionOf(type, in)) {
            d.look = d.look || inner->look, d.growth = d.growth || inner->growth;
            for (size_t i = 0; i < inner->outputs.size(); ++i)
                if (inner->outputs[i].map)
                    maps.insert(inner->called(i, own));
        } else if (type != "value") {
            maps.insert(own);
            if (const char* second = detail::SecondMap(type))
                maps.insert(own + second);
        }
    }
    for (Definition::Output& o : d.outputs)
        o.map = maps.contains(o.expression);
}

// How a whole material as a stage names where it goes: an input beside its parameters.
constexpr const char* kWhere = "where";

// The mask of a material, which the renderer draws last, as the layer it comes to under another look.
Value AsLayer(const Value& mask) {
    const auto text = [&](const char* key) {
        const Value* v = mask.get(key);
        return v->type == Value::Number ? json::number(v->n) : v->s;
    };
    const std::string settled = "clamp01(" + text("placement") + " * " + text("noise") + " * ";
    Value layer = Value::object();
    layer.set("type", "layer"), layer.set("name", text("name"));
    const char* channels[] = {"albedo", "roughness", "metalness"};
    for (int c = 0; c < 3; ++c) {
        const Value& weight = mask.get("weight")->a[c];
        Value& channel = layer.set(channels[c], Value::object());
        channel.set("to", text(channels[c]));
        channel.set("mask", settled + In(weight.type == Value::Number ? json::number(weight.n) : weight.s) + ")");
    }
    return layer;
}

// A whole material's stages between a layer that starts a look of its own and one that puts it over what was there.
void ReadMaterial(Definition& d, const std::string& where) {
    d.material = std::make_shared<const MaterialChain>(MaterialChain::Parse(d.text));
    d.description = d.material->description;
    d.inputs.push_back(ReadInput(where, kWhere, json::parse(R"({"default": 1, "description": "where it goes over what is there, 0 to 1"})")));
    const Value written = json::parse(d.material->json());
    if (const Value* params = written.get("params"))
        for (const auto& [name, standard] : params->o) {
            if (name == kWhere)
                Fail(where, "a parameter called \"where\": that says where the material goes");
            d.inputs.push_back({name, {}, standard});
        }
    d.outputs.push_back({"mask", "clamp01($where)"});
    const auto layer = [](const char* key, Value v) {
        Value stage = Value::object();
        stage.set("type", "layer"), stage.set(key, std::move(v));
        return stage;
    };
    d.stages.push_back(layer("fresh", Value(true)));
    for (const Value& stage : written.get("stages")->a)
        d.stages.push_back(stage.get("type")->s == "mask" ? AsLayer(stage) : stage);
    d.stages.push_back(layer("over", "$where"));
}

std::shared_ptr<const Definition> ReadDefinition(const std::string& name, const std::string& text, bool builtin, const MaterialChain* in) {
    const std::string where = "sub-flow " + name;
    const BeingRead key{name, in};
    if (std::find(DefinitionsBeingRead().begin(), DefinitionsBeingRead().end(), key) != DefinitionsBeingRead().end())
        Fail(where, "it is made of itself");
    DefinitionsBeingRead().push_back(key);
    struct Close {
        ~Close() { DefinitionsBeingRead().pop_back(); }
    } close;
    const Value root = json::parse(text);
    if (root.type != Value::Object)
        Fail(where, "an object expected");
    auto d = std::make_shared<Definition>();
    d->name = name, d->text = text, d->builtin = builtin;
    if (root.get("params") || root.get("layers")) {
        ReadMaterial(*d, where);
        LookThroughStages(*d, where, d->material.get());
        return d;
    }
    for (const auto& [key, v] : root.o) {
        if (key == "description")
            d->description = v.s;
        else if (key == "inputs" && v.type == Value::Object) {
            for (const auto& [n, x] : v.o)
                d->inputs.push_back(ReadInput(where, n, x));
        } else if (key == "outputs" && v.type == Value::Object) {
            for (const auto& [n, x] : v.o) {
                CheckName(where + ": outputs", n);
                d->outputs.push_back({n, x.type == Value::Number ? json::number(x.n) : Trimmed(x.s)});
            }
        } else if (key == "stages" && v.type == Value::Array)
            d->stages = v.a;
        else if (key != "name")
            Fail(where, "\"" + key + "\" isn't known here, or isn't what it should be");
    }
    LookThroughStages(*d, where, in);
    return d;
}

} // namespace

namespace {

// (kept once read: it is the same in every material)
std::shared_ptr<const Definition> MaterialReadOnce(const std::string& name, const char* text) {
    static Mutex mutex;
    static std::map<std::string, std::shared_ptr<const Definition>> read;
    {
        const Locked lock(mutex);
        if (const auto it = read.find(name); it != read.end())
            return it->second;
    }
    auto d = ReadDefinition(name, text, true, nullptr);
    const Locked lock(mutex);
    return read.emplace(name, std::move(d)).first->second;
}

} // namespace

namespace {

bool IsWholeMaterial(const Value& definition) { return definition.get("params") || definition.get("layers"); }

// Puts into materials what they use of a shared library.
class LibraryUse {
public:
    explicit LibraryUse(const Value& shared) : m_shared(shared) {}

    // `only`: the types of stages to look for, in place of the material's own. Whether the material was changed.
    bool into(Value& material, const std::vector<std::string>* only = nullptr) {
        Scope scope;
        if (const Value* own = material.get("library"))
            scope.library = *own;
        if (only)
            for (const std::string& type : *only)
                use(type, scope);
        else {
            const std::vector<std::pair<std::string, Value>> own = scope.library.o;
            for (const auto& [name, definition] : own)
                use(name, scope);
            if (const Value* stages = material.get("stages"))
                useStages(*stages, scope);
        }
        if (scope.changed) {
            std::erase_if(material.o, [](const auto& member) { return member.first == "library"; });
            material.set("library", std::move(scope.library));
        }
        return scope.changed;
    }

private:
    // One material's names.
    struct Scope {
        Value library = Value::object();
        std::set<std::string> seen;
        bool changed = false;
    };

    void useStages(const Value& stages, Scope& scope) {
        for (const Value& stage : stages.a)
            if (const Value* type = stage.get("type"))
                use(type->s, scope);
    }

    void use(const std::string& type, Scope& scope) {
        if (!scope.seen.insert(type).second)
            return;
        if (const Value* own = scope.library.get(type)) {
            Value definition = *own;
            if (!IsWholeMaterial(definition))
                useStagesOf(definition, scope);
            else if (into(definition)) {
                for (auto& [name, was] : scope.library.o)
                    if (name == type)
                        was = definition;
                scope.changed = true;
            }
        } else if (const Value* shared = m_shared.get(type)) {
            Value definition = *shared;
            if (IsWholeMaterial(definition)) {
                if (!m_open.insert(type).second)
                    Fail("library: " + type, "it is made of itself");
                into(definition);
                m_open.erase(type);
            }
            scope.library.set(type, definition);
            scope.changed = true;
            if (!IsWholeMaterial(definition))
                useStagesOf(definition, scope);
        } else
            for (size_t i = 0; i < kBuiltinSubflowCount; ++i)
                if (type == kBuiltinSubflows[i].name)
                    useStagesOf(json::parse(kBuiltinSubflows[i].json), scope);
    }
    void useStagesOf(const Value& definition, Scope& scope) {
        if (const Value* stages = definition.get("stages"))
            useStages(*stages, scope);
    }

    const Value& m_shared;
    std::set<std::string> m_open;   // the shared whole materials that this one is in
};

} // namespace

std::string WithLibrary(const std::string& material, const Value& shared, const std::vector<std::string>* only) {
    if (shared.o.empty())
        return material;
    Value root = json::parse(material);
    return LibraryUse(shared).into(root, only) ? json::write(root) : material;
}

std::shared_ptr<const Definition> DefinitionOf(const std::string& name, const MaterialChain* in) {
    if (in)
        for (const auto& [own, text] : in->library)
            if (own == name)
                return ReadDefinition(name, text, false, in);
    for (size_t i = 0; i < kBuiltinSubflowCount; ++i)
        if (name == kBuiltinSubflows[i].name)
            return ReadDefinition(name, kBuiltinSubflows[i].json, true, in);
    for (size_t i = 0; i < kBuiltinMaterialCount; ++i)
        if (name == kBuiltinMaterials[i].name)
            return MaterialReadOnce(name, kBuiltinMaterials[i].json);
    return nullptr;
}

bool Grows(const MaterialChain& c) {
    return std::any_of(c.stages.begin(), c.stages.end(), [&](const Stage& s) {
        const auto* f = std::get_if<stage::Subflow>(&s.does);
        const auto d = f ? DefinitionOf(f->of, &c) : nullptr;
        return std::holds_alternative<stage::Growth>(s.does) || (d && d->growth);
    });
}

namespace {

// What the names in a stage's expressions stand for: at a texel, and in a stage that draws a map, which reads no values.
struct Names {
    std::map<std::string, std::string> texel, once, params, paramsOnce;
};
// What the part is in: each condition's text (at a texel; the part's), and its number where it is one.
struct Climate {
    std::map<std::string, std::string> texel, once;
    std::map<std::string, double> number;
};

class Expander {
public:
    Expander(const MaterialChain& c, bool alone, GrowthLook* look, bool transmission)
      : m_in(c), m_out(c), m_growthOnly(alone), m_look(look), m_transmission(transmission), m_named(c.name.empty() ? "material" : c.name) { }

    // Whether it is as plain as it stands: no sub-flow or growth, and nothing that reads a condition.
    bool plain() const {
        std::set<std::string> made, read;
        for (const Stage& s : m_in.stages) {
            if (std::holds_alternative<stage::Subflow>(s.does) || std::holds_alternative<stage::Growth>(s.does))
                return false;
            for (const std::string& n : Listed(s.name))
                made.insert(n);
            Stage copy = s;
            EachText(copy, [&](const char*, std::string& t) {
                for (const std::string& n : NamesIn(t))
                    read.insert(n);
            });
        }
        const auto reads = [&](const char* n) { return read.contains(n) && !made.contains(n); };
        return !reads("surfaceHumidity") && !reads("dewPoint") && !reads("frostPoint") &&
               std::none_of(Conditions().begin(), Conditions().end(), [&](const Condition& k) { return reads(k.name); });
    }

    MaterialChain run() {
        m_out.stages.clear(), m_out.library.clear(), m_out.conditions.clear();
        if (Grows(m_in))
            keep();
        Names names;
        const Climate climate = materialClimate();
        apply(climate, names);
        // (a material's own names come before a condition's)
        for (const Stage& s : m_in.stages)
            if (!std::holds_alternative<stage::Subflow>(s.does))
                for (const std::string& n : Listed(s.name))
                    names.texel.erase(n), names.once.erase(n);
        for (size_t i = 0; i < m_in.stages.size(); ++i)
            stage(m_in.stages[i], "", names, climate, m_growthOnly && i + 1 == m_in.stages.size(), m_in);
        for (std::string& d : m_out.debug)
            d = named(d, names);
        if (m_wholeMaterials)
            leaveOutDetail();
        renameInDetail(names);
        prune();
        return std::move(m_out);
    }

private:
    // With a growth: no runtime detail (the renderer would draw it over them); and one by itself, no film or mask either.
    void keep() {
        const Value more = m_in.more.empty() ? Value::object() : json::parse(m_in.more);
        Value kept = Value::object();
        for (const auto& [key, v] : more.o)
            if (key == "stock" || key == "images" || (key == "film" && !m_growthOnly))
                kept.set(key, v), m_film = m_film || key == "film";
        if (m_growthOnly) {
            Value map = Value::object();
            map.set("most", "1");
            kept.set("arrival", map);
        }
        m_out.more = kept.o.empty() ? "" : json::write(kept);
    }

    // (the renderer would draw it over the materials that lie on this one)
    void leaveOutDetail() {
        if (m_out.more.empty())
            return;
        Value kept = Value::object();
        for (const auto& [key, v] : json::parse(m_out.more).o)
            if (key != "detail" && key != "fineDetail")
                kept.set(key, v);
        m_out.more = kept.o.empty() ? "" : json::write(kept);
    }

    // What a material that lies on this one needs beside its stages: its stock, its film and its images, where this one has none
    // of its own; and its samples.
    void takeAlong(const MaterialChain& whole, Names& names) {
        m_wholeMaterials = true;
        m_out.samples = std::max(m_out.samples, whole.samples);
        const Value its = whole.more.empty() ? Value::object() : json::parse(whole.more);
        Value ours = m_out.more.empty() ? Value::object() : json::parse(m_out.more);
        if (const Value* stock = its.get("stock")) {
            if (const Value* shared = ours.get("stock"))
                names.texel["stock"] = names.once["stock"] = stockMoved(*shared, *stock);
            else
                ours.set("stock", *stock);
        }
        if (const Value* film = its.get("film"); film && !m_growthOnly) {
            m_film = true;
            if (!ours.get("film")) {
                Value brought = *film;
                for (auto& [key, v] : brought.o)
                    if (v.type == Value::String)
                        v.s = text(v.s, names);
                ours.set("film", brought);
            }
        }
        if (const Value* images = its.get("images")) {
            Value all = ours.get("images") ? *ours.get("images") : Value::object();
            for (const auto& [name, image] : images->o)
                if (!all.get(name))
                    all.set(name, image);
            ours.set("images", all);
        }
        m_out.more = ours.o.empty() ? "" : json::write(ours);
    }
    // The stock as a material sees it that was cut from it at another place than the one it lies on.
    static std::string stockMoved(const Value& shared, const Value& its) {
        std::string by;
        bool moved = false;
        for (int k = 0; k < 3; ++k) {
            const auto at = [&](const Value& stock) { return stock.get("at") ? stock.get("at")->a.at(k).n : 0.0; };
            const double d = at(its) - at(shared);
            moved = moved || d != 0;
            by += (k ? ", " : "") + (d < 0 ? "0 - " + json::number(-d) : json::number(d));
        }
        return moved ? "(stock + vec(" + by + "))" : "stock";
    }

    // The runtime detail's expressions read the material's values too, by the names they have now.
    void renameInDetail(const Names& names) {
        if (m_out.more.empty())
            return;
        Value more = json::parse(m_out.more);
        const auto rename = [&](Value& v) {
            if (v.type == Value::String)
                v.s = text(v.s, names);
        };
        for (auto& [key, detail] : more.o)
            for (auto& [part, given] : detail.o) {
                if (key == "detail" && part == "layers")
                    for (Value& layer : given.a)
                        for (auto& [property, v] : layer.o)
                            if (property == "field" || property == "bakedMask")
                                rename(v);
                if (key == "fineDetail" && part == "scratch")
                    for (auto& [property, v] : given.o)
                        if (property == "amount")
                            rename(v);
                if (key == "fineDetail" && part == "bakedValues")
                    for (auto& [value, v] : given.o)
                        value = named(value, names), rename(v);
            }
        m_out.more = json::write(more);
    }

    std::string named(const std::string& output, const Names& names) const {
        const auto it = names.texel.find(output);
        return it != names.texel.end() && Word(it->second) ? it->second : output;
    }
    std::string text(const std::string& s, const Names& n, bool map = false) const {
        return map ? Renamed(s, n.once, n.paramsOnce) : Renamed(s, n.texel, n.params);
    }
    // One of ours: left out again if nothing reads it.
    std::string value(const std::string& name, const std::string& expression) {
        m_out.stages.push_back({name, stage::Value{expression}});
        m_ours.insert(name);
        return name;
    }
    std::string param(const std::string& name, std::vector<float> v) {
        m_out.params.push_back({name, std::move(v)});
        m_ours.insert("$" + name);
        return "$" + name;
    }

    // ---- the conditions

    static double conditionNumber(const std::string& at, const std::string& key, const Value& v) {
        for (const Condition& k : Conditions())
            if (key == k.name) {
                if (v.type != Value::Number || !(v.n >= k.least && v.n <= k.most))
                    Fail(at + "." + key, "a number from " + json::number(k.least) + " to " + json::number(k.most) + " expected");
                return v.n;
            }
        Fail(at, "no condition \"" + key + "\"");
    }
    Climate materialClimate() {
        const std::string at = m_named + ": conditions";
        const Value given = m_in.conditions.empty() ? Value::object() : json::parse(m_in.conditions);
        Climate c;
        for (const Condition& k : Conditions())
            c.number[k.name] = k.standard;
        struct Spot {
            std::string near;   // 1 at its middle to 0 at its radius
            std::map<std::string, double> values;
        };
        std::vector<Spot> spots;
        for (const auto& [key, v] : given.o) {
            if (key == "description")
                continue;
            if (key != "spots") {
                c.number[key] = conditionNumber(at, key, v);
                continue;
            }
            if (v.type != Value::Array || v.a.size() > 16)
                Fail(at + ".spots", "a list of at most 16 expected");
            for (const Value& s : v.a) {
                const Value *centre = s.get("at"), *radius = s.get("radius");
                if (!centre || centre->a.size() != 3 || !radius || radius->type != Value::Number || !(radius->n > 0))
                    Fail(at + ".spots", "\"at\" ([x, y, z]) and \"radius\" (metres) expected");
                const auto vector = [](const Value& v) {
                    std::string text = "vec(";
                    for (int k = 0; k < 3; ++k)
                        text += (k ? ", " : "") + (v.a[k].n < 0 ? "0 - " + json::number(-v.a[k].n) : json::number(v.a[k].n));
                    return text + ")";
                };
                const std::string away = "position - " + vector(*centre);
                Spot spot{"smooth(0, 1, 1 - sqrt(dot(" + away + ", " + away + ")) / " + json::number(radius->n) + ")", {}};
                if (const Value* facing = s.get("facing")) {
                    const auto isNumber = [](const Value& v) { return v.type == Value::Number; };
                    const double length = facing->a.size() == 3 && std::all_of(facing->a.begin(), facing->a.end(), isNumber)
                                              ? std::hypot(facing->a[0].n, facing->a[1].n, facing->a[2].n) : 0;
                    if (!(length > 0))
                        Fail(at + ".spots", "\"facing\": a direction ([x, y, z]) expected");
                    spot.near += " * smooth(0.05, 0.4, dot(normal, " + vector(*facing) + ") / " + json::number(length) + ")";
                }
                for (const auto& [name, x] : s.o)
                    if (name != "at" && name != "radius" && name != "facing" && name != "description")
                        spot.values[name] = conditionNumber(at, name, x);
                spots.push_back(std::move(spot));
            }
        }
        for (const auto& [name, n] : c.number)
            c.texel[name] = c.once[name] = param("condition_" + name, {static_cast<float>(n)});
        for (const auto& [name, n] : c.number) {
            std::string t = c.once[name];
            for (const Spot& s : spots)
                if (const auto it = s.values.find(name); it != s.values.end())
                    t = "mix(" + t + ", " + (it->second < 0 ? "(0 - " + json::number(-it->second) + ")" : json::number(it->second)) + ", " + s.near + ")";
            if (t != c.once[name])
                c.texel[name] = value("condition_" + name + "_here", t);
        }
        derive(c, "condition_");
        return c;
    }
    // What the others make: how full of water the air is against the surface, at its temperature (over 1, dew forms), and
    // the air's dew and frost points (Magnus's formula, over water and over ice), where its own are numbers.
    void derive(Climate& c, const std::string& own) {
        const std::string t = In(c.texel["surfaceTemperature"]), a = In(c.texel["airTemperature"]);
        c.texel["surfaceHumidity"] = value(own + "surfaceHumidity", In(c.texel["humidity"]) + " * pow(2.7182818, 17.62 * " + a + " / (243.12 + " + a + ") - 17.62 * " + t + " / (243.12 + " + t + "))");
        c.once.erase("surfaceHumidity");
        for (const char* point : {"dewPoint", "frostPoint"})
            c.texel.erase(point), c.once.erase(point);
        const auto air = c.number.find("airTemperature"), humidity = c.number.find("humidity");
        if (air == c.number.end() || humidity == c.number.end())
            return;
        c.texel["dewPoint"] = c.once["dewPoint"] = param(own + "dewPoint", {static_cast<float>(Saturated(air->second, humidity->second, 17.62, 243.12))});
        c.texel["frostPoint"] = c.once["frostPoint"] = param(own + "frostPoint", {static_cast<float>(Saturated(air->second, humidity->second, 22.46, 272.62))});
    }
    static void apply(const Climate& c, Names& n) {
        for (const auto& [name, t] : c.texel)
            n.texel[name] = t;
        for (const auto& [name, t] : c.once)
            n.once[name] = t;
    }

    // ---- the stages

    // One stage as it is here: `own` goes before its name, `names` is what it can read (and gets what it makes); it may be a
    // sub-flow of the material `in`.
    void stage(Stage s, const std::string& own, Names& names, const Climate& climate, bool alone, const MaterialChain& in) {
        if (const auto* f = std::get_if<stage::Subflow>(&s.does))
            return subflow(s, *f, own, names, climate, alone, in);
        const std::vector<std::string> made = Listed(s.name);
        EachText(s, [&](const char*, std::string& t) { t = text(t, names, DrawsMap(s)); });
        if (const auto* g = std::get_if<stage::Growth>(&s.does))
            return growth(*g, own + s.name, alone);
        if (auto* l = std::get_if<stage::Layer>(&s.does); l && !m_transmission)
            l->transmission = l->haze = {};
        if (m_growthOnly) {
            if (std::holds_alternative<stage::Mask>(s.does))
                return;
            if (auto* l = std::get_if<stage::Layer>(&s.does))
                l->film = l->filmThickness = {};
        }
        if (!own.empty()) {
            s.name.clear();
            const bool layer = std::holds_alternative<stage::Layer>(s.does);
            for (const std::string& n : made) {
                s.name += (s.name.empty() ? "" : ", ") + own + n;
                if (layer)
                    continue;
                const auto call = [&](const std::string& as) {
                    names.texel[as] = own + as;
                    if (DrawsMap(s))
                        names.once[as] = own + as;
                    else
                        names.once.erase(as);
                };
                call(n);
                if (const char* second = detail::SecondMap(s.type()))
                    call(n + second);
            }
        }
        m_out.stages.push_back(std::move(s));
    }

    // A sub-flow as it is used at one place.
    struct Use {
        const Definition& of;
        const stage::Subflow& stage;
        std::string name, where;   // the stage's; and as an error names it
        std::string before, own;   // what goes before the names round it, and before those in it

        const stage::Subflow::Input* given(const std::string& input) const {
            for (const auto& i : stage.inputs)
                if (i.name == input)
                    return &i;
            return nullptr;
        }
    };
    using Numbers = std::map<std::string, Value>;   // the inputs that are numbers or colours, for a stage's own numbers: a radius

    void subflow(const Stage& s, const stage::Subflow& f, const std::string& before, Names& outer, const Climate& around, bool alone, const MaterialChain& in) {
        const auto d = DefinitionOf(f.of, &in);
        const std::string where = m_named + ": " + s.name;
        if (!d)
            Fail(where, "there is no \"" + f.of + "\" stage");
        if (before.size() > 200)
            Fail(where, "sub-flows too deep in each other");
        const Use flow{*d, f, s.name, where, before, before + s.name + "_"};
        const Climate climate = climateIn(flow, outer, around);
        Names names;
        apply(climate, names);
        const Numbers numbers = takeInputs(flow, outer, names);
        if (d->material)
            takeAlong(*d->material, names);
        const MaterialChain& home = d->material ? *d->material : in;
        for (size_t k = 0; k < d->stages.size(); ++k)
            stage(withNumbers(flow, d->stages[k], numbers, home), flow.own, names, climate, alone && k + 1 == d->stages.size(), home);
        giveOutputs(flow, names, outer);
    }

    // The conditions, where this one is told others.
    Climate climateIn(const Use& flow, const Names& outer, const Climate& around) {
        Climate climate = around;
        bool changed = false;
        for (const Condition& k : Conditions()) {
            const auto* i = flow.given(k.name);
            if (!i || std::any_of(flow.of.inputs.begin(), flow.of.inputs.end(), [&](const auto& x) { return x.name == k.name; }))
                continue;
            changed = true;
            if (i->value.size() == 1) {
                climate.number[k.name] = conditionNumber(flow.where, k.name, Value(double(i->value[0])));
                climate.texel[k.name] = climate.once[k.name] = param(flow.own + k.name, i->value);
            } else {
                climate.number.erase(k.name);
                climate.texel[k.name] = value(flow.own + k.name, text(i->expression, outer));
                climate.once[k.name] = In(text(i->expression, outer, true));
            }
        }
        if (changed)
            derive(climate, flow.own);
        return climate;
    }

    // Its inputs, "x" or "$x" inside: a number or a colour is a parameter, anything else a value worked out once.
    Numbers takeInputs(const Use& flow, const Names& outer, Names& names) {
        Numbers numbers;
        for (const Definition::Input& i : flow.of.inputs) {
            const auto* g = flow.given(i.name);
            std::vector<float> v = g ? g->value : std::vector<float>{};
            if (!g && i.standard.type == Value::Number)
                v = {static_cast<float>(i.standard.n)};
            else if (!g)
                for (const Value& x : i.standard.a)
                    v.push_back(static_cast<float>(x.n));
            std::string t, once;
            if (!v.empty()) {
                if (i.limited && v.size() == 1 && !(v[0] >= static_cast<float>(i.least) && v[0] <= static_cast<float>(i.most)))
                    Fail(flow.where + "." + i.name, "a number from " + json::number(i.least) + " to " + json::number(i.most) + " expected");
                Value n = v.size() == 1 ? Value(double(v[0])) : Value::array();
                for (size_t k = 0; v.size() > 1 && k < v.size(); ++k)
                    n.push(double(v[k]));
                numbers[i.name] = std::move(n);
                t = once = param(flow.own + i.name, std::move(v));
            } else {
                const std::string from = g ? g->expression : i.standard.s;
                const Names& reads = g ? outer : names;
                t = Trimmed(text(from, reads)), once = In(text(from, reads, true));
                if (!Plain(t))
                    t = value(flow.own + i.name, t);
            }
            names.params[i.name] = t, names.paramsOnce[i.name] = once;
            if (!flow.of.material)   // (a material's parameter is only ever $name: name may be a map, as contact is)
                names.texel[i.name] = t, names.once[i.name] = once;
        }
        return numbers;
    }

    // A stage of it, with the inputs that its own numbers are ("$radius") put in.
    Stage withNumbers(const Use& flow, Value v, const Numbers& numbers, const MaterialChain& in) const {
        const std::string type = v.get("type")->s;
        const bool handed = DefinitionOf(type, &in) != nullptr;
        for (auto& [key, x] : v.o)
            if (x.type == Value::String && x.s.starts_with("$") && (handed || !IsExpression(type, key))) {
                const auto it = numbers.find(x.s.substr(1));   // (handed on as the number it is, for a radius further in)
                if (it == numbers.end() && handed)
                    continue;
                if (it == numbers.end())
                    Fail(flow.where, "its " + key + " takes a number, not an expression");
                x = it->second;
            }
        return ReadStage(type, v, flow.where, &in);
    }

    void giveOutputs(const Use& flow, const Names& names, Names& outer) {
        for (size_t k = 0; k < flow.of.outputs.size(); ++k) {
            const Definition::Output& o = flow.of.outputs[k];
            const std::string as = flow.of.called(k, flow.name), t = Trimmed(text(o.expression, names));
            outer.texel[as] = Word(t) ? t : value(flow.before + as + (flow.before.empty() ? "" : "_out"), t);
            outer.once[as] = o.map ? outer.texel[as] : In(text(o.expression, names, true));
        }
    }

    void growth(const stage::Growth& g, const std::string& name, bool alone) {
        const std::string where = m_named + ": " + name;
        std::string own;
        for (const char ch : name.empty() ? "growth" + std::to_string(m_out.stages.size()) : name)
            own += std::isalnum(static_cast<unsigned char>(ch)) ? ch : '_';
        std::string arrival = "clamp01(" + g.arrival + ")";
        if (Trimmed(g.where) != "1")
            arrival = "mix(1, " + arrival + ", clamp01(" + g.where + "))";
        const std::string reached = alone ? "1" : value(own + "_reached", "clamp01(" + g.amount + ")");
        // (since it arrived, of what there could have been: 0 to 1; by itself, all of it)
        const std::map<std::string, std::string> grown = {{"grown", alone ? "1" : "clamp01((" + reached + " - " + arrival + ") / max(0.001, 1 - " + arrival + "))"}};
        const auto of = [&](const std::string& t) { return Renamed(t, grown, {}); };
        const std::string mask = alone ? "" : "smooth(" + arrival + ", " + arrival + " + " + In(g.soft) + ", " + reached + ")";
        const std::string share = "clamp01(" + In(of(g.thickness)) + " / max(0.000001, " + g.thickest + "))";   // of the thickest
        stage::Layer layer;
        layer.albedo = {of(g.albedo), mask}, layer.roughness = {of(g.roughness), mask}, layer.metalness = {of(g.metalness), mask};
        layer.height = {"below + " + share + " * " + In(g.thickest) + (alone ? "" : " * " + mask), {}};
        if (alone)
            layer.arrival = {arrival, {}}, layer.thickness = {share, {}};   // (the image has the share: GrowthLook::thickest is its metres)
        else if (m_film)
            layer.film = {"0", mask};
        if (m_transmission && Trimmed(g.transmission) != "0")   // (a layer that says nothing stops it all)
            layer.transmission = {"below * clamp01(" + of(g.transmission) + ")", mask};
        if (m_transmission && Trimmed(g.haze) != "0")
            layer.haze = {"max(below, " + of(g.haze) + ")", mask};
        m_out.stages.push_back({name, layer});
        if (alone && m_look) {
            const auto number = [&](const std::string& t, const char* key) { return Evaluated(t, m_out, where + "." + key); };
            *m_look = {1, number(g.soft, "soft"), number(g.thickest, "thickest")};
            try {
                m_look->amount = std::clamp(number(once(g.amount), "amount"), 0.0f, 1.0f);
            } catch (const std::runtime_error&) {   // (it isn't the same all over: as its texels have it, not known here)
            }
        }
    }
    // An expression of the parameters alone, of one that reads values of ours made of nothing else.
    std::string once(std::string t) const {
        for (int k = 0; k < 16; ++k) {
            std::map<std::string, std::string> values;
            for (const Stage& s : m_out.stages)
                if (const auto* v = std::get_if<stage::Value>(&s.does); v && m_ours.contains(s.name))
                    values[s.name] = In(v->expression);
            const std::string next = Renamed(t, values, {});
            if (next == t)
                break;
            t = next;
        }
        return t;
    }

    // What we made and nothing reads: left out (so that a condition that changes nothing changes no key).
    void prune() {
        for (bool again = true; again;) {
            std::set<std::string> read(m_out.debug.begin(), m_out.debug.end());
            for (Stage& s : m_out.stages)
                EachText(s, [&](const char*, std::string& t) {
                    for (const std::string& n : NamesIn(t))
                        read.insert(n);
                });
            if (!m_out.more.empty())
                for (const std::string& n : NamesIn(m_out.more))
                    read.insert(n);
            again = std::erase_if(m_out.stages, [&](const Stage& s) {
                return std::holds_alternative<stage::Value>(s.does) && m_ours.contains(s.name) && !read.contains(s.name);
            }) > 0;
            if (!again)
                std::erase_if(m_out.params, [&](const MaterialChain::Param& p) { return m_ours.contains("$" + p.name) && !read.contains("$" + p.name); });
        }
    }

    const MaterialChain& m_in;
    MaterialChain m_out;
    const bool m_growthOnly;
    GrowthLook* const m_look;
    const bool m_transmission;   // (else left out: a text, and so a key, is as it was before layers said anything of light)
    const std::string m_named;
    bool m_film = false, m_wholeMaterials = false;
    std::set<std::string> m_ours;   // the values and ($) the parameters made here
};

} // namespace

MaterialChain Expand(const MaterialChain& c, bool alone, GrowthLook* look, bool transmission) {
    Expander e(c, alone, look, transmission);
    if (!e.plain())
        return e.run();
    MaterialChain out = c;
    out.library.clear(), out.conditions.clear();
    return out;
}

} // namespace detail

std::vector<SubflowType> SubflowTypes(const MaterialChain* material) {
    std::vector<std::string> names;
    if (material)
        for (const auto& [name, text] : material->library)
            names.push_back(name);
    for (size_t i = 0; i < detail::kBuiltinSubflowCount; ++i)
        if (std::find(names.begin(), names.end(), detail::kBuiltinSubflows[i].name) == names.end())
            names.push_back(detail::kBuiltinSubflows[i].name);
    for (const std::string& name : Material::Builtins())
        if (std::find(names.begin(), names.end(), name) == names.end())
            names.push_back(name);
    std::vector<SubflowType> out;
    for (const std::string& name : names) {
        const auto d = detail::DefinitionOf(name, material);
        SubflowType t{{name, d->look ? "layer" : "value", d->description, {}}, {}, d->growth, d->builtin, d->material != nullptr, d->text};
        const auto add = [&](const std::string& n, const std::string& about, const Value& standard, bool limited, double least, double most) {
            StageType::Property p{.name = n, .kind = "expression", .description = about, .standard = json::write(standard)};
            while (!p.standard.empty() && p.standard.back() == '\n')
                p.standard.pop_back();
            p.limited = limited, p.least = static_cast<float>(least), p.most = static_cast<float>(most);
            t.type.properties.push_back(std::move(p));
        };
        for (const auto& i : d->inputs)
            add(i.name, i.description, i.standard, i.limited, i.least, i.most);
        for (const auto& o : d->outputs)
            t.outputs.push_back(o.name);
        out.push_back(std::move(t));
    }
    return out;
}

} // namespace patina
