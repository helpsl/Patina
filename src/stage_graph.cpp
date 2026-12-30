// What reads what in a material's stages: checked, and as a graph to draw.

#include "stages_impl.hpp"

#include "surface.hpp"

#include <algorithm>
#include <set>

namespace patina {

using detail::Fail;
using json::Value;

namespace {

using detail::DrawsMap;
using detail::NamesIn;
using detail::PaintsLayer;
using detail::SettingsOf;
using detail::StageRead;
using detail::TextsOf;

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
    return d ? d->look : PaintsLayer(s);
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

} // namespace

namespace detail {

std::string PlaceOf(const MaterialChain& c, size_t i) {
    const Stage& s = c.stages[i];
    return (c.name.empty() ? "material" : c.name) + ": " + (s.name.empty() ? std::string(s.type()) + " (stage " + std::to_string(i + 1) + ")" : s.name);
}

std::vector<StageRead> ReadsOf(const MaterialChain& c) {
    std::map<std::string, int> made;   // by which stage
    for (const char* m : detail::kSurfaceMaps)
        made[m] = -1;
    std::set<std::string> flows;
    for (size_t i = 0; i < c.stages.size(); ++i) {
        const Stage& s = c.stages[i];
        if (std::holds_alternative<stage::Subflow>(s.does) && !flows.insert(s.name).second)
            Fail(PlaceOf(c, i), "there is a \"" + s.name + "\" already");
        for (const std::string& n : OutputsOf(c, s)) {
            if (n.empty())
                Fail(PlaceOf(c, i), "a name expected");
            if (!made.emplace(n, static_cast<int>(i)).second)
                Fail(PlaceOf(c, i), "there is a \"" + n + "\" already");
        }
    }
    std::vector<StageRead> out;
    for (size_t i = 0; i < c.stages.size(); ++i)
        for (const auto& [input, text] : TextsOf(c.stages[i].does))
            for (const std::string& n : NamesIn(text)) {
                const auto it = made.find(n);
                if (it == made.end())
                    continue;   // (a parameter, "below", ...: the material's parser knows)
                if (it->second >= static_cast<int>(i))
                    Fail(PlaceOf(c, i) + "." + input, "\"" + n + "\" comes after it");
                if (it->second >= 0 && DrawsMap(c.stages[i]) && !MakesMap(c, c.stages[it->second], n))
                    Fail(PlaceOf(c, i) + "." + input, "\"" + n + "\" is a value: a stage that draws a map reads only maps and parameters");
                out.push_back({it->second, n, i, input});
            }
    return out;
}

} // namespace detail

StageGraph MaterialChain::graph() const {
    const std::vector<StageRead> reads = detail::ReadsOf(*this);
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
        StageGraph::Node n{s.name, static_cast<int>(i), s.type(), s.description, json::write(SettingsOf(s.does)), OutputsOf(*this, s), {}};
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
