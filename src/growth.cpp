#include <patina/growth.hpp>
#include <patina/stages.hpp>

#include "expr.hpp"
#include "json.hpp"
#include "stages_impl.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>

namespace patina {

namespace {

using json::Value;

[[noreturn]] void Fail(const std::string& where, const std::string& what) { throw std::runtime_error(where + ": " + what); }

Value Object(const std::string& text, const std::string& where) {
    Value v;
    try {
        v = text.empty() ? Value::object() : json::parse(text);
    } catch (const std::invalid_argument& e) {
        Fail(where, e.what());
    }
    if (v.type != Value::Object)
        Fail(where, "an object expected");
    return v;
}
std::string Text(const Value& v, const std::string& where) {
    if (v.type == Value::String)
        return v.s;
    if (v.type != Value::Number)
        Fail(where, "an expression (a string) or a number expected");
    return json::number(v.n);
}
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

// Whether `name` is read (not as a part of another).
bool Reads(const std::string& text, const std::string& name) { return Renamed(text, {{name, "\x01"}}, {}).find('\x01') != std::string::npos; }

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

} // namespace

const std::vector<Condition>& Conditions() {
    static const std::vector<Condition> all = {
        {"surfaceTemperature", "the part's own, degrees C", 20, -80, 100},
        {"airTemperature", "the air's round it, degrees C", 20, -80, 60},
        {"humidity", "of the air: 0 dry, 1 full (relative, at the air's temperature)", 0.4, 0, 1},
        {"wetness", "how much of the time water lies or runs on it, 0 to 1", 0, 0, 1},
        {"light", "0 dark, 1 open daylight", 0.5, 0, 1},
        {"nutrient", "what there is on it to live on: 0 clean glass, 1 food or damp paper", 0.4, 0, 1},
        {"days", "how long it has been like this", 0, 0, 100000},
        {"airflow", "past it, metres a second", 0.3, 0, 30},
    };
    return all;
}

std::string WithGrowths(const std::string& material, const std::vector<GrowthRequest>& growths, const std::string& conditions, bool alone, GrowthLook* look) {
    MaterialChain c = MaterialChain::Parse(material);
    if (growths.empty())
        return c.json();
    const std::string named = c.name.empty() ? "material" : c.name;

    // The rest of the material: no runtime detail (the renderer would draw it over the growths); by itself, no film either.
    Value more = Object(c.more, named), kept = Value::object();
    bool film = false;
    for (auto& [key, v] : more.o)
        if (key == "stock" || (key == "film" && !alone))
            kept.set(key, v), film = film || key == "film";
    if (alone) {
        std::erase_if(c.stages, [](const Stage& s) { return std::holds_alternative<stage::Mask>(s.does); });
        for (Stage& s : c.stages)
            if (auto* l = std::get_if<stage::Layer>(&s.does))
                l->film = l->filmThickness = {};
    }

    // The conditions: a parameter each, and a value at each texel where spots differ.
    const std::string at = named + ": conditions";
    const Value given = Object(conditions, at);
    std::map<std::string, double> now;
    for (const Condition& k : Conditions())
        now[k.name] = k.standard;
    const auto within = [&](const std::string& key, const Value& v) {
        for (const Condition& k : Conditions())
            if (key == k.name) {
                if (v.type != Value::Number || !(v.n >= k.least && v.n <= k.most))
                    Fail(at + "." + key, "a number from " + json::number(k.least) + " to " + json::number(k.most) + " expected");
                return v.n;
            }
        Fail(at, "no condition \"" + key + "\"");
    };
    struct Spot {
        std::string near;   // 1 at its middle to 0 at its radius
        std::map<std::string, double> values;
    };
    std::vector<Spot> spots;
    for (const auto& [key, v] : given.o) {
        if (key == "description")
            continue;
        if (key != "spots") {
            now[key] = within(key, v);
            continue;
        }
        if (v.type != Value::Array || v.a.size() > 16)
            Fail(at + ".spots", "a list of at most 16 expected");
        for (const Value& s : v.a) {
            const Value *centre = s.get("at"), *radius = s.get("radius");
            if (!centre || centre->a.size() != 3 || !radius || radius->type != Value::Number || !(radius->n > 0))
                Fail(at + ".spots", "\"at\" ([x, y, z]) and \"radius\" (metres) expected");
            std::string away = "position - vec(";
            for (int k = 0; k < 3; ++k)
                away += (k ? ", " : "") + Text(centre->a[k], at + ".spots");
            away += ")";
            Spot spot{"smooth(0, 1, 1 - sqrt(dot(" + away + ", " + away + ")) / " + json::number(radius->n) + ")", {}};
            for (const auto& [name, value] : s.o)
                if (name != "at" && name != "radius" && name != "description")
                    spot.values[name] = within(name, value);
            spots.push_back(std::move(spot));
        }
    }
    // (worked out of the air's, the same all over the part)
    now["dewPoint"] = Saturated(now["airTemperature"], now["humidity"], 17.62, 243.12);
    now["frostPoint"] = Saturated(now["airTemperature"], now["humidity"], 22.46, 272.62);

    // (before the mask, which is last)
    const auto end = [&] {
        size_t i = c.stages.size();
        while (i > 0 && std::holds_alternative<stage::Mask>(c.stages[i - 1].does))
            --i;
        return c.stages.begin() + static_cast<std::ptrdiff_t>(i);
    };
    const auto add = [&](const std::string& name, const std::string& expression) { c.stages.insert(end(), Stage{name, stage::Value{expression}}); };

    std::map<std::string, std::string> here, whole;   // a condition's name at a texel, and the part's
    for (const auto& [name, value] : now) {
        c.params.push_back({"condition_" + name, {static_cast<float>(value)}});
        here[name] = whole[name] = "$condition_" + name;
    }

    for (const auto& [name, value] : now) {
        std::string text = whole[name];
        for (const Spot& s : spots)
            if (const auto it = s.values.find(name); it != s.values.end())
                text = "mix(" + text + ", " + json::number(it->second) + ", " + s.near + ")";
        if (text != whole[name])
            add("condition_" + name + "_here", text), here[name] = "condition_" + name + "_here";
    }
    // How full of water the air is against the surface, at its temperature: over 1, dew forms.
    {
        const std::string t = here["surfaceTemperature"], a = here["airTemperature"];
        add("condition_surfaceHumidity", here["humidity"] + " * pow(2.7182818, 17.62 * " + a + " / (243.12 + " + a + ") - 17.62 * " + t + " / (243.12 + " + t + "))");
        here["surfaceHumidity"] = "condition_surfaceHumidity";
    }

    for (size_t g = 0; g < growths.size(); ++g) {
        const Value d = Object(growths[g].definition, "growth"), settings = Object(growths[g].settings, "growth");
        const Value* n = d.get("name");
        const std::string name = n && n->type == Value::String && !n->s.empty() ? n->s : "growth", where = named + ": " + name;
        const std::string own = "growth" + std::to_string(g + 1) + "_";
        for (const auto& [key, v] : d.o) {
            static const std::set<std::string> known = {"name", "description", "params", "generators", "let", "amount", "arrival", "soft", "thickness", "thickest", "look"};
            if (!known.contains(key))
                Fail(where, "unknown key \"" + key + "\"");
        }
        std::map<std::string, std::string> params, atTexel = here, once = whole;
        std::set<std::string> taken = {"amount", "growth"};
        if (const Value* p = d.get("params"))
            for (const auto& [key, standard] : p->o) {
                const Value* v = settings.get(key);
                const bool same = !v || (v->type == standard.type && v->a.size() == standard.a.size());
                if (!same)
                    Fail(where + "." + key, standard.type == Value::Number ? "a number expected" : "a colour [r, g, b] expected");
                MaterialChain::Param made{own + key, {}};
                const Value& value = v ? *v : standard;
                if (value.type == Value::Number)
                    made.value = {static_cast<float>(value.n)};
                for (const Value& x : value.a)
                    made.value.push_back(static_cast<float>(x.n));
                if (made.value.size() != 1 && made.value.size() != 3)
                    Fail(where + ": params." + key, "a number or a colour [r, g, b] expected");
                params[key] = "$" + made.name;
                taken.insert(key);
                c.params.push_back(std::move(made));
            }
        for (const auto& [key, v] : settings.o)
            if (!taken.contains(key))
                Fail(where, "no parameter \"" + key + "\"");

        const auto part = [&](const char* key, const char* otherwise) {
            const Value* v = d.get(key);
            if (!v && !otherwise)
                Fail(where, std::string("\"") + key + "\" expected");
            return v ? Text(*v, where + "." + key) : std::string(otherwise);
        };
        // Its maps. (Theirs read no values, so the part's conditions, not a spot's.)
        std::vector<Stage> maps;
        if (const Value* gens = d.get("generators"))
            for (Value v : gens->a) {
                const Value *type = v.get("type"), *called = v.get("name");
                if (!type || type->type != Value::String || !called || called->type != Value::String)
                    Fail(where + ": generators", "a type and a name expected");
                const std::string old = called->s;
                for (auto& [key, x] : v.o)
                    if (key == "name")
                        x.s = own + old;
                    else if ((key == "density" || key == "amount" || key == "source") && x.type == Value::String)
                        x.s = Renamed(x.s, once, params);
                maps.push_back(detail::ReadStage(type->s, v, where + ": generators"));
                atTexel[old] = once[old] = own + old;
                if (type->s == "flow")
                    atTexel[old + "Deposit"] = once[old + "Deposit"] = own + old + "Deposit";
            }
        c.stages.insert(c.stages.begin() + std::count_if(c.stages.begin(), c.stages.end(), [](const Stage& s) { return s.does.index() < 6; }), maps.begin(), maps.end());
        if (const Value* lets = d.get("let"))
            for (const auto& [key, v] : lets->o) {
                const std::string text = Renamed(Text(v, where + ": let." + key), atTexel, params);
                std::string made;   // ("a, b": a pair's)
                for (size_t from = 0; from <= key.size();) {
                    const size_t to = std::min(key.find(',', from), key.size());
                    std::string one = key.substr(from, to - from);
                    one.erase(std::remove(one.begin(), one.end(), ' '), one.end());
                    made += (made.empty() ? "" : ", ") + own + one;
                    atTexel[one] = own + one;
                    from = to + 1;
                }
                add(made, text);
            }

        // How far it has got: of the conditions, or as it is told.
        const Value* told = settings.get("amount");
        if (told && !(told->type == Value::Number && told->n >= 0 && told->n <= 1))
            Fail(where + ".amount", "a number from 0 to 1 expected");
        const std::string amountText = told ? json::number(told->n) : Renamed(part("amount", nullptr), whole, params);
        const float amount = std::clamp(Evaluated(amountText, c, where + ".amount"), 0.0f, 1.0f);
        const std::string soft = Renamed(part("soft", "0.05"), whole, params), thickest = Renamed(part("thickest", nullptr), whole, params);
        const std::string arrival = "clamp01(" + Renamed(part("arrival", nullptr), atTexel, params) + ")";
        c.params.push_back({own + "amount", {amount}});
        const std::string reached = "$" + own + "amount";
        const bool by = alone && g + 1 == growths.size();
        // (since it arrived, of what there could have been: 0 to 1; by itself, all of it)
        atTexel["grown"] = by ? "1" : "clamp01((" + reached + " - " + arrival + ") / max(0.001, 1 - " + arrival + "))";
        const std::string cover = "smooth(" + arrival + ", " + arrival + " + " + In(soft) + ", " + reached + ")";
        const Value* seen = d.get("look");
        if (!seen || seen->type != Value::Object)
            Fail(where, "\"look\" expected: its albedo, roughness and metalness");
        for (const auto& [key, v] : seen->o)
            if (key != "albedo" && key != "roughness" && key != "metalness")
                Fail(where + ".look", "unknown key \"" + key + "\"");
        const auto of = [&](const char* key, const char* otherwise) {
            const Value* v = seen->get(key);
            return Renamed(v ? Text(*v, where + ".look." + key) : std::string(otherwise), atTexel, params);
        };
        const std::string share = "clamp01(" + In(Renamed(part("thickness", nullptr), atTexel, params)) + " / " + In(thickest) + ")";   // of the thickest
        const std::string mask = by ? std::string() : cover;
        stage::Layer layer;
        layer.albedo = {of("albedo", "0.5"), mask}, layer.roughness = {of("roughness", "0.9"), mask}, layer.metalness = {of("metalness", "0"), mask};
        layer.height = {"below + " + share + " * " + In(thickest) + (by ? "" : " * " + cover), {}};
        if (by) {
            layer.arrival = {arrival, {}}, layer.thickness = {share, {}};   // (the image has the share: GrowthLook::thickest is its metres)
            Value map = Value::object();
            map.set("most", "1");
            kept.set("arrival", map);
        } else if (film)
            layer.film = {"0", mask};
        c.stages.insert(end(), Stage{"growth " + std::to_string(g + 1) + ": " + name, layer});
        if (look && g + 1 == growths.size())
            *look = {amount, Evaluated(soft, c, where + ".soft"), Evaluated(thickest, c, where + ".thickest")};
    }
    c.more = kept.o.empty() ? std::string() : json::write(kept);
    // What nothing reads: left out (so that a condition that changes nothing changes no key).
    for (bool again = true; again;) {
        again = false;
        std::string all;
        Value text = json::parse(c.json());
        const auto gather = [&](const auto& self, const Value& v, bool top) -> void {
            if (v.type == Value::String)
                all += v.s + "\n";
            for (const Value& x : v.a)
                self(self, x, false);
            for (const auto& [key, x] : v.o)
                if (!(top && key == "params") && key != "name" && key != "description" && key != "type")
                    self(self, x, false);
        };
        gather(gather, text, true);
        const auto unread = [&](const std::string& n) { return n.starts_with("condition_") && !Reads(all, n); };
        again = std::erase_if(c.stages, [&](const Stage& s) { return std::holds_alternative<stage::Value>(s.does) && unread(s.name); }) > 0;
        std::erase_if(c.params, [&](const MaterialChain::Param& p) {
            return p.name.starts_with("condition_") && Renamed(all, {}, {{p.name, "\x01"}}).find('\x01') == std::string::npos;
        });
    }
    return c.json();
}

} // namespace patina
