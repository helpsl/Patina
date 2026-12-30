#include "stages_impl.hpp"

#include "material_impl.hpp"
#include "surface.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace patina {

namespace {

using json::Value;

[[noreturn]] void Fail(const std::string& where, const std::string& what) { throw std::runtime_error(where + ": " + what); }

// ---- What each stage's properties are: the one place that says so. A visitor reads, writes or lists them.

template <class V>
void Fields(V& v, stage::Scratches& s) {
    v.expression("amount", s.amount, "how many, 1 as usual: of the parameters only");
    v.expression("density", s.density, "where, 0 to 1");
    v.number("width", s.width, 0.00001f, 0.01f, "of a deep one in its middle, metres: finer than a texel it is as faint as it covers little");
}
template <class V>
void Fields(V& v, stage::Exposure& s) {
    v.direction(s.direction, true, true, "toward what");
    v.number("cone", s.cone, 0, 90, "half the angle looked over, degrees");
    v.number("reach", s.reach, 0.001f, 100, "how far away something still covers it, metres");
    v.integer("rays", s.rays, 1, 1024, "looked along from each texel");
}
template <class V>
void Fields(V& v, stage::Facing& s) {
    v.direction(s.direction, false, true, "toward what");
    v.toggle("side", s.side, "how far on its side instead: 1 for a wall, 0 for a floor or a ceiling");
}
template <class V>
void Fields(V& v, stage::Flow& s) {
    v.expression("source", s.source, "where drops start, 0 to 1");
    v.direction(s.direction, false, false, "the way they run; down if not given");
    v.number("seeds", s.seeds, 0, 1000, "drops per square centimetre where the source is 1");
    v.number("length", s.length, 0.001f, 10, "how far they run, metres");
    v.number("width", s.width, 0, 0.1f, "of a trail, metres; 0: a texel or so");
    v.number("meander", s.meander, 0, 2, "how much they wander");
    v.number("spread", s.spread, 0, 0.1f, "of the pool where one stops, metres");
}
template <class V>
void Fields(V& v, stage::Flecks& s) {
    v.expression("amount", s.amount, "how many, 1 as usual: of the parameters only");
    v.expression("density", s.density, "where, 0 to 1");
    v.range("size", s.smallest, s.largest, 0.1f, "[smallest, largest], metres across");
    v.number("smear", s.smear, 0, 4, "how far drawn out, in their own sizes");
    v.direction(s.direction, false, false, "the way they are smeared");
}
template <class V>
void Fields(V& v, stage::Branches& s) {
    v.expression("source", s.source, "where stems start, 0 to 1");
    v.expression("amount", s.amount, "stems a square centimetre where the source is 1: of the parameters only");
    v.expression("imperfections", s.imperfections, "scratches, pits, dirt, 0 to 1: they fork there, turn to them and run along them");
    v.number("follow", s.follow, 0, 1, "how much the imperfections rule: 1, no fork without one");
    v.expression("growth", s.growth, "how fast they grow there, 0 to 1: how cold, how wet; the slower, the later and the less far");
    v.direction(s.direction, false, false, "the way they set out; away from where the source is, if not given");
    v.range("length", s.shortest, s.longest, 1, "of a stem, [shortest, longest], metres");
    v.integer("splits", s.splits, 0, 32, "branches of each stem");
    v.integer("twigs", s.twigs, 0, 16, "twigs of each branch");
    v.number("side", s.side, 0, 1, "how long a branch is, of what is left of what it leaves");
    v.number("angle", s.angle, 0, 180, "a branch leaves at, degrees");
    v.number("width", s.width, 0.00001f, 0.05f, "of a stem where it starts, metres");
    v.number("wander", s.wander, 0, 6, "how much they bend, and differ: 0 for a feather's, 1 or more for a root's");
    v.number("jagged", s.jagged, 0, 2, "how far they stray from their line, at every scale: 0 for smooth curves");
    v.number("spread", s.spread, 0, 1, "how unevenly they set out; 1: any way");
}
template <class V>
void Fields(V& v, stage::Blur& s) {
    v.expression("source", s.source, "what is blurred", true);
    v.number("radius", s.radius, 0, 0.05f, "metres");
}
template <class V>
void Fields(V& v, stage::Value& s) {
    v.expression("expression", s.expression, "its value at each texel", true);
}
template <class V>
void Fields(V& v, stage::Layer& s) {
    v.channel("albedo", s.albedo, "its colour, linear");
    v.channel("roughness", s.roughness, "0 to 1");
    v.channel("metalness", s.metalness, "0 to 1");
    v.channel("height", s.height, "metres, outward: the normal map");
    v.channel("film", s.film, "how much of the material's clear film, whose colour goes with the angle, 0 to 1");
    v.channel("filmThickness", s.filmThickness, "that film's, nm");
    v.channel("arrival", s.arrival, "when a growth arrives, 0 to 1");
    v.channel("thickness", s.thickness, "how thick a growth gets, metres");
}
template <class V>
void Fields(V& v, stage::Mask& s) {
    v.value("placement", s.placement, "the value that depends on where the part is");
    v.value("noise", s.noise, "the value that is the part's own");
    v.number("noiseMax", s.noiseMax, 1e-6f, 1e6f, "the most that value comes to", true);
    v.expression("albedo", s.albedo, "its colour, linear: of the parameters only", true);
    v.expression("roughness", s.roughness, "of the parameters only", true);
    v.expression("metalness", s.metalness, "of the parameters only", true);
    v.three("weight", s.weight, "how strongly it covers the albedo, the roughness and the metalness: of the parameters only");
}

template <class V>
void Fields(V& v, stage::Growth& s) {
    v.expression("arrival", s.arrival, "the amount at which it gets here, 0 to 1 (1: never)", true);
    v.expression("where", s.where, "where it may grow, 0 to 1");
    v.expression("amount", s.amount, "how far it has got, 0 to 1");
    v.expression("soft", s.soft, "how gradually it covers, of the amount");
    v.expression("albedo", s.albedo, "its colour, linear; may read grown");
    v.expression("roughness", s.roughness, "0 to 1");
    v.expression("metalness", s.metalness, "0 to 1");
    v.expression("thickness", s.thickness, "metres; may read grown");
    v.expression("thickest", s.thickest, "the most that comes to, metres: of the parameters only");
}

struct Kind {
    const char *type, *makes, *description;
    decltype(Stage::does) standard;
};
const std::vector<Kind>& Kinds() {   // (in the variant's order)
    static const std::vector<Kind> kinds = {
        {"scratches", "map", "Fine scratches", stage::Scratches{}},
        {"exposure", "map", "How open the surface is toward something: the sky, the rain, all round", stage::Exposure{}},
        {"facing", "map", "How squarely the surface faces a way", stage::Facing{}},
        {"flow", "map", "Water running over the surface: where it was wet, and what it left (NAMEDeposit)", stage::Flow{}},
        {"flecks", "map", "Flecks and splashes, round or smeared", stage::Flecks{}},
        {"blur", "map", "The mean of an expression round each texel, over the solid", stage::Blur{}},
        {"branches", "map", "Stems that start somewhere and branch: frost, cracks, roots, veins. 1 where one starts, falling to 0 at its ends, so a threshold makes them grow; and how often each texel is covered (NAMECover), 0 to 2, lines finer than a texel by their share", stage::Branches{}},
        {"value", "value", "A value worked out at each texel", stage::Value{}},
        {"layer", "layer", "A layer painted over those before it", stage::Layer{}},
        {"mask", "layer", "The last layer, drawn by the renderer over a bake that a part's copies share", stage::Mask{}},
        {"growth", "layer", "Something that spreads over what is below it as its amount goes up: moss, frost, dust", stage::Growth{}},
    };
    return kinds;
}
const Kind* KindOf(const std::string& type) {
    for (const Kind& k : Kinds())
        if (type == k.type)
            return &k;
    return nullptr;
}

// ---- To and from JSON

// A float as the shortest number that is read as it.
Value Number(float f) {
    char text[64] = "";
    const auto r = std::to_chars(text, text + sizeof text - 1, f);
    if (r.ec != std::errc() || !std::isfinite(f))
        throw std::runtime_error("a number that isn't one");
    return Value(std::strtod(text, nullptr));
}
// An expression; one that is only a number, as it.
Value Text(const std::string& s) {
    double d = 0;
    if (!s.empty() && (std::isdigit(static_cast<unsigned char>(s[0])) || s[0] == '-' || s[0] == '.')) {
        char* end = nullptr;
        d = std::strtod(s.c_str(), &end);
        if (end == s.c_str() + s.size() && std::isfinite(d) && s.find_first_of("xX") == std::string::npos)
            return Value(d);
    }
    return Value(s);
}
std::string TextOf(const Value& v, const std::string& where) {
    if (v.type == Value::String)
        return v.s;
    if (v.type != Value::Number)
        Fail(where, "an expression (a string) or a number expected");
    return json::number(v.n);
}
bool Numbers(const Value& v, size_t n) {
    return v.type == Value::Array && v.a.size() == n && std::all_of(v.a.begin(), v.a.end(), [](const Value& x) { return x.type == Value::Number; });
}
std::vector<std::string> Ways(bool normal) {
    std::vector<std::string> out = {"up", "rain", "sun"};
    if (normal)
        out.push_back("normal");
    return out;
}

struct Reader {
    const Value& from;
    const std::string& where;
    std::set<std::string> known = {"type", "name", "description"};

    const Value* get(const char* key, bool needed) {
        known.insert(key);
        const Value* v = from.get(key);
        if (!v && needed)
            Fail(where, std::string("\"") + key + "\" expected");
        return v;
    }
    std::string at(const char* key) const { return where + "." + key; }
    float within(const Value& v, const char* key, float least, float most) const {
        const float f = v.type == Value::Number ? static_cast<float>(v.n) : NAN;
        if (!(f >= least && f <= most))
            Fail(at(key), "a number from " + json::number(Number(least).n) + " to " + json::number(Number(most).n) + " expected");
        return f;
    }

    void expression(const char* key, std::string& s, const char*, bool needed = false) {
        if (const Value* v = get(key, needed))
            s = TextOf(*v, at(key));
    }
    void value(const char* key, std::string& s, const char*) {
        const Value* v = get(key, true);
        if (v->type != Value::String || v->s.empty())
            Fail(at(key), "a value's name expected");
        s = v->s;
    }
    void number(const char* key, float& f, float least, float most, const char*, bool needed = false) {
        if (const Value* v = get(key, needed))
            f = within(*v, key, least, most);
    }
    void integer(const char* key, int& i, int least, int most, const char*) {
        if (const Value* v = get(key, false))
            i = static_cast<int>(within(*v, key, float(least), float(most)));
    }
    void toggle(const char* key, bool& b, const char*) {
        if (const Value* v = get(key, false)) {
            if (v->type != Value::Bool)
                Fail(at(key), "true or false expected");
            b = v->b;
        }
    }
    void range(const char* key, float& least, float& most, float limit, const char*) {
        if (const Value* v = get(key, false)) {
            if (!Numbers(*v, 2) || !(v->a[0].n > 0) || v->a[1].n < v->a[0].n || static_cast<float>(v->a[1].n) > limit)
                Fail(at(key), "[least, most] expected, up to " + json::number(Number(limit).n));
            least = static_cast<float>(v->a[0].n), most = static_cast<float>(v->a[1].n);
        }
    }
    void direction(stage::Direction& d, bool normal, bool needed, const char*) {
        const Value* v = get("direction", needed);
        const Value* frame = get("frame", false);
        const std::vector<std::string> ways = Ways(normal);
        if (v && v->type == Value::String && std::find(ways.begin(), ways.end(), v->s) != ways.end())
            d.toward = v->s;
        else if (v && Numbers(*v, 3)) {
            d.toward = "vector";
            d.vector = {float(v->a[0].n), float(v->a[1].n), float(v->a[2].n)};
        } else if (v)
            Fail(at("direction"), normal ? "\"up\", \"rain\", \"sun\", \"normal\" or [x, y, z] expected" : "\"up\", \"rain\", \"sun\" or [x, y, z] expected");
        if (frame) {
            if (d.toward != "vector")
                Fail(at("frame"), "only with a [x, y, z] direction");
            if (frame->type != Value::String || (frame->s != "body" && frame->s != "part"))
                Fail(at("frame"), "\"body\" or \"part\" expected");
            d.ofPart = frame->s == "part";
        }
    }
    void channel(const char* key, stage::Channel& c, const char*) {
        const Value* v = get(key, false);
        if (!v)
            return;
        if (v->type != Value::Object) {
            c.to = TextOf(*v, at(key));
            return;
        }
        const Value *to = v->get("to"), *mask = v->get("mask");
        if (!to || !mask || v->o.size() != 2)
            Fail(at(key), "\"to\" and \"mask\" expected");
        c.to = TextOf(*to, at(key) + ".to"), c.mask = TextOf(*mask, at(key) + ".mask");
    }
    void three(const char* key, std::array<std::string, 3>& s, const char*) {
        const Value* v = get(key, true);
        if (v->type != Value::Array || v->a.size() != 3)
            Fail(at(key), "three expected: the albedo's, the roughness's and the metalness's");
        for (int i = 0; i < 3; ++i)
            s[i] = TextOf(v->a[i], at(key));
    }
};

struct Writer {
    Value out = Value::object();

    void expression(const char* key, const std::string& s, const char*, bool = false) {
        if (!s.empty())
            out.set(key, Text(s));
    }
    void value(const char* key, const std::string& s, const char*) { out.set(key, s); }
    void number(const char* key, float f, float, float, const char*, bool = false) { out.set(key, Number(f)); }
    void integer(const char* key, int i, int, int, const char*) { out.set(key, i); }
    void toggle(const char* key, bool b, const char*) { out.set(key, b); }
    void range(const char* key, float least, float most, float, const char*) {
        Value& v = out.set(key, Value::array());
        v.push(Number(least)), v.push(Number(most));
    }
    void direction(const stage::Direction& d, bool, bool, const char*) {
        if (d.toward != "vector") {
            if (!d.toward.empty())
                out.set("direction", d.toward);
            return;
        }
        Value v = Value::array();
        v.push(Number(d.vector.x)), v.push(Number(d.vector.y)), v.push(Number(d.vector.z));
        out.set("direction", std::move(v));
        if (d.ofPart)
            out.set("frame", "part");
    }
    void channel(const char* key, const stage::Channel& c, const char*) {
        if (c.to.empty())
            return;
        if (c.mask.empty()) {
            out.set(key, Text(c.to));
            return;
        }
        Value& v = out.set(key, Value::object());
        v.set("to", Text(c.to)), v.set("mask", Text(c.mask));
    }
    void three(const char* key, const std::array<std::string, 3>& s, const char*) {
        Value& v = out.set(key, Value::array());
        for (const std::string& t : s)
            v.push(Text(t));
    }
};
Value Given(const stage::Subflow::Input& i) {
    if (i.value.empty())
        return Text(i.expression);
    if (i.value.size() == 1)
        return Number(i.value[0]);
    Value v = Value::array();
    for (const float x : i.value)
        v.push(Number(x));
    return v;
}
// `does` visited by one of these, but for a sub-flow, which has inputs of its own.
template <class V>
void Visit(V& v, decltype(Stage::does)& does) {
    std::visit([&](auto& s) {
        if constexpr (!std::is_same_v<std::decay_t<decltype(s)>, stage::Subflow>)
            Fields(v, s);
    }, does);
}
Value Settings(decltype(Stage::does) does) {
    Writer w;
    Visit(w, does);
    if (const auto* s = std::get_if<stage::Subflow>(&does))
        for (const stage::Subflow::Input& i : s->inputs)
            w.out.set(i.name, Given(i));
    return std::move(w.out);
}

struct Lister {
    std::vector<StageType::Property> out = {};
    StageType::Property& add(const char* name, const char* kind, const char* description, bool needed = false) {
        out.push_back({.name = name, .kind = kind, .description = description, .standard = {}, .needed = needed});
        return out.back();
    }
    void expression(const char* key, std::string&, const char* d, bool needed = false) { add(key, "expression", d, needed); }
    void value(const char* key, std::string&, const char* d) { add(key, "value", d, true); }
    void number(const char* key, float&, float least, float most, const char* d, bool needed = false) {
        StageType::Property& p = add(key, "number", d, needed);
        p.limited = true, p.least = least, p.most = most;
    }
    void integer(const char* key, int&, int least, int most, const char* d) {
        StageType::Property& p = add(key, "integer", d);
        p.limited = true, p.least = float(least), p.most = float(most);
    }
    void toggle(const char* key, bool&, const char* d) { add(key, "toggle", d); }
    void range(const char* key, float&, float&, float limit, const char* d) {
        StageType::Property& p = add(key, "range", d);
        p.limited = true, p.most = limit;
    }
    void direction(stage::Direction&, bool normal, bool needed, const char* d) {
        add("direction", "direction", d, needed).choices = Ways(normal);
        add("frame", "choice", "whose a [x, y, z] direction is: the scene's (\"body\") or the part's own (\"part\")").choices = {"body", "part"};
        out.back().standard = "\"body\"";
    }
    void channel(const char* key, stage::Channel&, const char* d) { add(key, "channel", d); }
    void three(const char* key, std::array<std::string, 3>&, const char* d) { add(key, "expressions", d, true); }
};

// ---- What reads what

// Every text of a stage that names others, by the property it is.
struct Texts {
    std::vector<std::pair<std::string, std::string>> out = {};
    void expression(const char* key, const std::string& s, const char*, bool = false) { out.push_back({key, s}); }
    void value(const char* key, const std::string& s, const char*) { out.push_back({key, s}); }
    void number(const char*, float, float, float, const char*, bool = false) {}
    void integer(const char*, int, int, int, const char*) {}
    void toggle(const char*, bool, const char*) {}
    void range(const char*, float, float, float, const char*) {}
    void direction(const stage::Direction&, bool, bool, const char*) {}
    void channel(const char* key, const stage::Channel& c, const char*) {
        out.push_back({c.mask.empty() ? key : std::string(key) + ".to", c.to});
        out.push_back({std::string(key) + ".mask", c.mask});
    }
    void three(const char* key, const std::array<std::string, 3>& s, const char*) {
        for (const std::string& t : s)
            out.push_back({key, t});
    }
};
std::vector<std::pair<std::string, std::string>> TextsOf(decltype(Stage::does) does) {
    Texts t;
    Visit(t, does);
    if (const auto* s = std::get_if<stage::Subflow>(&does))
        for (const stage::Subflow::Input& i : s->inputs)
            if (i.value.empty())
                t.out.push_back({i.name, i.expression});
    return std::move(t.out);
}
struct Changer {
    const std::function<void(const char*, std::string&)>& change;
    void expression(const char* key, std::string& s, const char*, bool = false) { change(key, s); }
    void value(const char* key, std::string& s, const char*) { change(key, s); }
    void number(const char*, float, float, float, const char*, bool = false) {}
    void integer(const char*, int, int, int, const char*) {}
    void toggle(const char*, bool, const char*) {}
    void range(const char*, float, float, float, const char*) {}
    void direction(const stage::Direction&, bool, bool, const char*) {}
    void channel(const char* key, stage::Channel& c, const char*) { change(key, c.to), change(key, c.mask); }
    void three(const char* key, std::array<std::string, 3>& s, const char*) {
        for (std::string& t : s)
            change(key, t);
    }
};

} // namespace

namespace detail {

void EachText(Stage& s, const std::function<void(const char*, std::string&)>& change) {
    Changer c{change};
    Visit(c, s.does);
    if (auto* f = std::get_if<stage::Subflow>(&s.does))
        for (stage::Subflow::Input& i : f->inputs)
            if (i.value.empty())
                change(i.name.c_str(), i.expression);
}
bool IsExpression(const std::string& type, const std::string& key) {
    const Kind* k = KindOf(type);
    if (!k)
        return true;   // (a sub-flow's inputs)
    Lister l;
    auto does = k->standard;
    Visit(l, does);
    for (const StageType::Property& p : l.out)
        if (p.name == key)
            return p.kind == "expression" || p.kind == "expressions" || p.kind == "channel" || p.kind == "value";
    return true;
}
std::vector<std::string> NamesIn(const std::string& text) {
    const auto letter = [&](size_t i) { return i < text.size() && (std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_'); };
    std::vector<std::string> out;
    for (size_t i = 0; i < text.size();) {
        const size_t from = i;
        const bool number = std::isdigit(static_cast<unsigned char>(text[i])) || (text[i] == '.' && letter(i + 1));
        i += text[i] == '$' || text[i] == '.';
        while (letter(i))
            ++i;
        if (i == from || number) {
            i = std::max(i, from + 1);
            continue;
        }
        const size_t next = text.find_first_not_of(" \t\n", i);
        const std::string name = text.substr(from, i - from);
        if ((next == std::string::npos || text[next] != '(') && std::find(out.begin(), out.end(), name) == out.end())
            out.push_back(name);
    }
    return out;
}
std::vector<std::string> Listed(const std::string& text) {
    std::vector<std::string> out;
    std::stringstream names(text);
    for (std::string n; std::getline(names, n, ',');) {
        const size_t a = n.find_first_not_of(" \t"), b = n.find_last_not_of(" \t");
        out.push_back(a == std::string::npos ? "" : n.substr(a, b - a + 1));
    }
    return out;
}
bool DrawsMap(const Stage& s) { return s.does.index() < 7; }

} // namespace detail

namespace {

using detail::DrawsMap;
using detail::NamesIn;

std::shared_ptr<const detail::Definition> DefinitionOf(const MaterialChain& c, const Stage& s) {
    const auto* f = std::get_if<stage::Subflow>(&s.does);
    if (!f)
        return nullptr;
    auto d = detail::DefinitionOf(f->of, &c);
    if (!d)
        Fail(s.name, "there is no \"" + f->of + "\" stage");
    return d;
}
// The names it gives others to read; whether it paints.
std::vector<std::string> OutputsOf(const MaterialChain& c, const Stage& s) {
    if (const auto d = DefinitionOf(c, s)) {
        std::vector<std::string> out;
        for (size_t i = 0; i < d->outputs.size(); ++i)
            out.push_back(d->called(i, s.name));
        return out;
    }
    if (const char* second = detail::SecondMap(s.type()))
        return {s.name, s.name + second};
    return std::holds_alternative<stage::Value>(s.does) ? detail::Listed(s.name) : DrawsMap(s) ? std::vector<std::string>{s.name} : std::vector<std::string>{};
}
bool Paints(const MaterialChain& c, const Stage& s) {
    const auto d = DefinitionOf(c, s);
    return d ? d->look : std::string(KindOf(s.type())->makes) == "layer";
}
bool MakesMap(const MaterialChain& c, const Stage& s, const std::string& name) {
    if (const auto d = DefinitionOf(c, s)) {
        for (size_t i = 0; i < d->outputs.size(); ++i)
            if (d->called(i, s.name) == name)
                return d->outputs[i].map;
        return false;
    }
    return DrawsMap(s);
}
std::string Where(const MaterialChain& c, size_t i) {
    const Stage& s = c.stages[i];
    return (c.name.empty() ? "material" : c.name) + ": " + (s.name.empty() ? std::string(s.type()) + " (stage " + std::to_string(i + 1) + ")" : s.name);
}

struct Read {
    int from;            // the stage; -1: the surface
    std::string output;
    size_t to;
    std::string input;
};
// What each stage reads of those before it. Fails where one can't have what it names.
std::vector<Read> ReadsOf(const MaterialChain& c) {
    std::map<std::string, int> made;   // by which stage
    for (const char* m : detail::kSurfaceMaps)
        made[m] = -1;
    std::set<std::string> flows;
    for (size_t i = 0; i < c.stages.size(); ++i) {
        const Stage& s = c.stages[i];
        if (std::holds_alternative<stage::Subflow>(s.does) && !flows.insert(s.name).second)
            Fail(Where(c, i), "there is a \"" + s.name + "\" already");
        for (const std::string& n : OutputsOf(c, s)) {
            if (n.empty())
                Fail(Where(c, i), "a name expected");
            if (!made.emplace(n, static_cast<int>(i)).second)
                Fail(Where(c, i), "there is a \"" + n + "\" already");
        }
    }
    std::vector<Read> out;
    for (size_t i = 0; i < c.stages.size(); ++i)
        for (const auto& [input, text] : TextsOf(c.stages[i].does))
            for (const std::string& n : NamesIn(text)) {
                const auto it = made.find(n);
                if (it == made.end())
                    continue;   // (a parameter, "below", ...: the material's parser knows)
                if (it->second >= static_cast<int>(i))
                    Fail(Where(c, i) + "." + input, "\"" + n + "\" comes after it");
                if (it->second >= 0 && DrawsMap(c.stages[i]) && !MakesMap(c, c.stages[it->second], n))
                    Fail(Where(c, i) + "." + input, "\"" + n + "\" is a value: a stage that draws a map reads only maps and parameters");
                out.push_back({it->second, n, i, input});
            }
    return out;
}

Value WriteStage(const Stage& s, bool type) {
    Value out = Value::object();
    if (type)
        out.set("type", s.type());
    if (!s.name.empty())
        out.set("name", s.name);
    if (!s.description.empty())
        out.set("description", s.description);
    const Value standard = std::holds_alternative<stage::Subflow>(s.does) ? Value::object() : Settings(Kinds()[s.does.index()].standard);
    for (const auto& [key, v] : Settings(s.does).o) {
        const Value* usual = standard.get(key);
        const bool needed = std::holds_alternative<stage::Mask>(s.does);
        if (needed || !usual || json::write(*usual) != json::write(v))
            out.set(key, v);
    }
    return out;
}

// All but the stages.
Value Head(const MaterialChain& c) {
    Value out = Value::object();
    if (!c.name.empty())
        out.set("name", c.name);
    if (!c.description.empty())
        out.set("description", c.description);
    if (!c.params.empty()) {
        Value& params = out.set("params", Value::object());
        for (const MaterialChain::Param& p : c.params) {
            if (p.value.size() == 1) {
                params.set(p.name, Number(p.value[0]));
                continue;
            }
            Value& v = params.set(p.name, Value::array());
            for (const float x : p.value)
                v.push(Number(x));
        }
    }
    if (c.samples != 1)
        out.set("samples", c.samples);
    if (!c.debug.empty()) {
        Value& debug = out.set("debug", Value::array());
        for (const std::string& d : c.debug)
            debug.push(d);
    }
    if (!c.conditions.empty())
        out.set("conditions", json::parse(c.conditions));
    if (!c.subflows.empty()) {
        Value& flows = out.set("subflows", Value::object());
        for (const auto& [name, text] : c.subflows)
            flows.set(name, json::parse(text));
    }
    if (!c.more.empty()) {
        const Value more = json::parse(c.more);
        for (const auto& [key, v] : more.o) {
            if (key != "stock" && key != "detail" && key != "fine" && key != "film" && key != "arrival")
                Fail(c.name.empty() ? "material" : c.name, "unknown key \"" + key + "\"");
            out.set(key, v);
        }
    }
    return out;
}

MaterialChain ChainOf(const Value& root) {
    if (root.type != Value::Object)
        Fail("material", "an object expected");
    MaterialChain c;
    Value more = Value::object();
    if (const Value* n = root.get("name"); n && n->type == Value::String)
        c.name = n->s;
    const std::string where = c.name.empty() ? "material" : c.name;
    const auto items = [&](const char* key) {
        const Value* v = root.get(key);
        if (v && v->type != Value::Array)
            Fail(where + ": " + key, "a list expected");
        return v ? v->a : std::vector<Value>{};
    };
    const bool chained = root.get("stages");
    for (const auto& [key, v] : root.o) {
        if (key == "name" || key == "stages" || key == "debug")
            continue;
        if (chained && (key == "generators" || key == "let" || key == "layers" || key == "mask"))
            Fail(where, "\"" + key + "\" beside \"stages\": one or the other");
        if (key == "description")
            c.description = v.s;
        else if (key == "params") {
            for (const auto& [name, p] : v.o) {
                if (p.type != Value::Number && !Numbers(p, 3))
                    Fail(where + ": params." + name, "a number or a colour [r, g, b] expected");
                MaterialChain::Param param{name, {}};
                if (p.type == Value::Number)
                    param.value = {float(p.n)};
                for (const Value& x : p.a)
                    param.value.push_back(float(x.n));
                c.params.push_back(std::move(param));
            }
        } else if (key == "samples") {
            if (v.type != Value::Number || !(v.n == 1 || v.n == 2 || v.n == 3 || v.n == 4))
                Fail(where + ": samples", "1, 2, 3 or 4 expected");
            c.samples = static_cast<int>(v.n);
        } else if (key == "stock" || key == "detail" || key == "fine" || key == "film" || key == "arrival")
            more.set(key, v);
        else if (chained && (key == "conditions" || key == "subflows")) {
            if (v.type != Value::Object)
                Fail(where + ": " + key, "an object expected");
            if (key == "conditions")
                c.conditions = json::write(v);
            else
                for (const auto& [name, d] : v.o) {
                    if (KindOf(name))
                        Fail(where + ": subflows." + name, "a stage is called that");
                    c.subflows.push_back({name, json::write(d)});
                }
        } else if (key != "generators" && key != "let" && key != "layers" && key != "mask")
            Fail(where, "unknown key \"" + key + "\"");
    }
    if (!more.o.empty())
        c.more = json::write(more);
    for (const Value& d : items("debug"))
        c.debug.push_back(d.s);

    const auto add = [&](const char* list, const std::vector<Value>& from, const char* type) {
        for (size_t i = 0; i < from.size(); ++i) {
            const std::string at = where + ": " + list + "[" + std::to_string(i) + "]";
            const Value* t = from[i].get("type");
            if (!type && (!t || t->type != Value::String))
                Fail(at, "a type expected");
            c.stages.push_back(detail::ReadStage(type ? type : t->s, from[i], at, &c));
        }
    };
    add("stages", items("stages"), nullptr);
    add("generators", items("generators"), nullptr);
    if (const Value* lets = root.get("let"))
        for (const auto& [name, v] : lets->o)
            c.stages.push_back({name, stage::Value{TextOf(v, where + ": let." + name)}});
    add("layers", items("layers"), "layer");
    if (const Value* mask = root.get("mask")) {
        Value named = *mask;
        for (auto& [key, v] : named.o)
            if (key == "layer")
                key = "name";
        add("mask", {named}, "mask");
    }
    return c;
}

} // namespace

namespace detail {

Stage ReadStage(const std::string& type, const Value& v, const std::string& where, const MaterialChain* in) {
    const Kind* kind = KindOf(type);
    if (const auto d = kind ? nullptr : DefinitionOf(type, in)) {
        const Value* n = v.get("name");
        if (!n || n->type != Value::String || n->s.empty())
            Fail(where, "a name expected");
        Stage s{n->s, stage::Subflow{type}};
        const std::string at = where + " (" + s.name + ")";
        for (const auto& [key, x] : v.o) {
            if (key == "type" || key == "name")
                continue;
            if (key == "description") {
                s.description = x.s;
                continue;
            }
            const auto& inputs = d->inputs;
            const auto& conditions = Conditions();
            if (std::none_of(inputs.begin(), inputs.end(), [&](const auto& i) { return i.name == key; }) &&
                !(d->growth && std::any_of(conditions.begin(), conditions.end(), [&](const auto& k) { return k.name == key; })))
                Fail(at, "unknown key \"" + key + "\"");
            stage::Subflow::Input input{key, {}};
            if (Numbers(x, 3))
                input.value = {float(x.a[0].n), float(x.a[1].n), float(x.a[2].n)};
            else if (x.type == Value::Number)
                input.value = {float(x.n)};
            else if (x.type == Value::String)
                input.expression = x.s;
            else
                Fail(at + "." + key, "an expression, a number or a colour [r, g, b] expected");
            std::get<stage::Subflow>(s.does).inputs.push_back(std::move(input));
        }
        return s;
    }
    if (!kind)
        Fail(where, "there is no \"" + type + "\" stage");
    Stage s{{}, kind->standard};
    if (const Value* n = v.get("name"); n && n->type == Value::String)
        s.name = n->s;
    if (const Value* d = v.get("description"); d && d->type == Value::String)
        s.description = d->s;
    if (s.name.empty() && type != "layer" && type != "growth")
        Fail(where, "a name expected");
    const std::string at = s.name.empty() ? where : where + " (" + s.name + ")";
    Reader r{v, at};
    Visit(r, s.does);
    for (const auto& [key, value] : v.o)
        if (!r.known.contains(key))
            Fail(at, "unknown key \"" + key + "\"");
    if (const auto* f = std::get_if<stage::Flecks>(&s.does); f && (f->smear > 0) == f->direction.toward.empty())
        Fail(at + ".direction", f->smear > 0 ? "a direction expected: they are smeared" : "only with a smear");
    return s;
}

Value ByKind(const Value& root) {
    const MaterialChain given = ChainOf(root);
    ReadsOf(given);   // (what is wrong is said of the stages as they were written)
    const MaterialChain c = Expand(given);
    ReadsOf(c);
    Value out = Head(c), generators = Value::array(), lets = Value::object(), layers = Value::array(), mask;
    for (size_t i = 0; i < c.stages.size(); ++i) {
        const Stage& s = c.stages[i];
        const bool layer = std::holds_alternative<stage::Layer>(s.does);
        if (mask.type != Value::Null && (layer || std::holds_alternative<stage::Mask>(s.does)))
            Fail(Where(c, i), "after the mask, which is drawn last");
        if (const auto* v = std::get_if<stage::Value>(&s.does))
            lets.set(s.name, Text(v->expression));
        else if (layer)
            layers.push(WriteStage(s, false));
        else if (DrawsMap(s))
            generators.push(WriteStage(s, true));
        else {
            mask = WriteStage(s, false);
            for (auto& [key, v] : mask.o)
                if (key == "name")
                    key = "layer";
        }
    }
    out.set("generators", std::move(generators));
    out.set("let", std::move(lets));
    out.set("layers", std::move(layers));
    if (mask.type != Value::Null)
        out.set("mask", std::move(mask));
    return out;
}

} // namespace detail

const char* Stage::type() const {
    if (const auto* f = std::get_if<stage::Subflow>(&does))
        return f->of.c_str();
    return Kinds()[does.index()].type;
}

const std::vector<StageType>& StageTypes() {
    static const std::vector<StageType> types = [] {
        std::vector<StageType> out;
        for (const Kind& k : Kinds()) {
            Lister l;
            auto does = k.standard;
            Visit(l, does);
            const Value standard = Settings(k.standard);
            for (StageType::Property& p : l.out)
                if (const Value* v = standard.get(p.name); v && !p.needed) {
                    p.standard = json::write(*v);
                    p.standard.pop_back();   // (its newline)
                }
            out.push_back({k.type, k.makes, k.description, std::move(l.out)});
        }
        return out;
    }();
    return types;
}

MaterialChain MaterialChain::Parse(const std::string& text) {
    try {
        return ChainOf(json::parse(text));
    } catch (const std::invalid_argument& e) {
        throw std::runtime_error(std::string("material: ") + e.what());
    }
}

MaterialChain MaterialChain::Load(const std::string& path) {
    std::ifstream in(path);
    if (!in)
        throw std::runtime_error(path + ": cannot be read");
    std::stringstream s;
    s << in.rdbuf();
    try {
        return Parse(s.str());
    } catch (const std::runtime_error& e) {
        throw std::runtime_error(path + ": " + e.what());
    }
}

MaterialChain MaterialChain::Builtin(const std::string& name) {
    for (size_t i = 0; i < detail::kBuiltinMaterialCount; ++i)
        if (name == detail::kBuiltinMaterials[i].name)
            return Parse(detail::kBuiltinMaterials[i].json);
    throw std::runtime_error("there is no built-in material \"" + name + "\"");
}

std::string MaterialChain::json() const {
    Value out = Head(*this);
    Value& list = out.set("stages", Value::array());
    for (const Stage& s : stages)
        list.push(WriteStage(s, true));
    return json::write(out);
}

MaterialChain MaterialChain::expanded() const { return detail::Expand(*this); }

Material MaterialChain::compile() const { return Material::Parse(json()); }

StageGraph MaterialChain::graph() const {
    const std::vector<Read> reads = ReadsOf(*this);
    StageGraph g;
    StageGraph::Node surface{"surface", -1, "surface", "Measured on the solid: edges, creases, how enclosed it is, where hands rest", "{}", {"solid"}, {}};
    for (const char* m : detail::kSurfaceMaps)
        surface.outputs.push_back(m);
    std::set<std::string> used = {"surface", "material"};
    // (a map's or a value's name is its own; a layer's gives way)
    for (const Stage& s : stages)
        if (!OutputsOf(*this, s).empty() || std::holds_alternative<stage::Subflow>(s.does))
            used.insert(s.name);
    g.nodes.push_back(std::move(surface));
    std::vector<std::string> ids;
    for (size_t i = 0; i < stages.size(); ++i) {
        const Stage& s = stages[i];
        StageGraph::Node n{s.name, static_cast<int>(i), s.type(), s.description, json::write(Settings(s.does)), OutputsOf(*this, s), {}};
        n.settings.pop_back();
        const bool named = !n.outputs.empty() || std::holds_alternative<stage::Subflow>(s.does);
        if (Paints(*this, s))
            n.outputs.push_back("look");
        if (!named) {
            const std::string base = s.name.empty() ? "layer" : s.name;
            n.id = base;
            for (int k = 2; !used.insert(n.id).second; ++k)
                n.id = base + " " + std::to_string(k);
        }
        for (const auto& [input, text] : TextsOf(s.does))
            for (const std::string& name : NamesIn(text))
                if (name[0] == '$' && std::find(n.params.begin(), n.params.end(), name.substr(1)) == n.params.end())
                    n.params.push_back(name.substr(1));
        ids.push_back(n.id);
        g.nodes.push_back(std::move(n));
    }
    std::string below;
    size_t next = 0;
    for (size_t i = 0; i < stages.size(); ++i) {
        if (DrawsMap(stages[i]))
            g.edges.push_back({"surface", "solid", ids[i], "surface"});
        for (; next < reads.size() && reads[next].to == i; ++next)
            g.edges.push_back({reads[next].from < 0 ? "surface" : ids[reads[next].from], reads[next].output, ids[i], reads[next].input});
        if (Paints(*this, stages[i])) {
            if (!below.empty())
                g.edges.push_back({below, "look", ids[i], "below"});
            below = ids[i];
        }
    }
    g.nodes.push_back({"material", -1, "material", "The finished textures", "{}", {}, {}});
    if (!below.empty())
        g.edges.push_back({below, "look", "material", "look"});
    for (const std::string& d : debug)
        for (size_t i = 0; i < stages.size(); ++i)
            if (const auto o = OutputsOf(*this, stages[i]); std::find(o.begin(), o.end(), d) != o.end())
                g.edges.push_back({ids[i], d, "material", "debug"});
    return g;
}

std::string StageGraph::json() const {
    const auto strings = [](const std::vector<std::string>& from) {
        Value v = Value::array();
        for (const std::string& s : from)
            v.push(s);
        return v;
    };
    Value out = Value::object();
    Value& n = out.set("nodes", Value::array());
    for (const Node& node : nodes) {
        Value& v = n.push(Value::object());
        v.set("id", node.id), v.set("stage", node.stage), v.set("type", node.type), v.set("description", node.description);
        v.set("settings", json::parse(node.settings)), v.set("outputs", strings(node.outputs)), v.set("params", strings(node.params));
    }
    Value& e = out.set("edges", Value::array());
    for (const Edge& edge : edges) {
        Value& v = e.push(Value::object());
        v.set("from", edge.from), v.set("output", edge.output), v.set("to", edge.to), v.set("input", edge.input);
    }
    return json::write(out);
}

} // namespace patina
