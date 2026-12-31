// A material as stages: the same bake whichever way it is written, what its graph links, and what it won't take.

#include "baked_part.hpp"

#include <patina/stages.hpp>

#include "json.hpp"

#include <algorithm>
#include <functional>

using namespace patina;

namespace {

std::string Error(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}
bool Has(const std::string& text, const std::string& what) { return text.find(what) != std::string::npos; }

} // namespace

int main() {
    Use("cpu");
    // Every material, as its stages: written in the block itself, the same bytes.
    std::vector<std::string> names = Material::Builtins();
    for (const char* file : {"runs.json", "wood.json", "edges.json", "scratched.json", "specked.json"})
        names.push_back(file);
    for (const std::string& name : names) {
        char error[300] = "";
        char* stages = patina_material_stages(name.c_str(), PATINA_TEST_DIR, error, sizeof error);
        CHECK(stages);
        if (!stages) {
            std::fprintf(stderr, "%s: %s\n", name.c_str(), error);
            continue;
        }
        for (const char* detail : {"false", "true"}) {
            const std::string rest = std::string(", \"texel\": 0.002, \"normals\": true, \"detail\": ") + detail + "}";
            const Baked a = Bake("{\"material\": \"" + name + "\"" + rest, PATINA_TEST_DIR, PATINA_POSED);
            const Baked b = Bake(std::string("{\"material\": ") + stages + rest, "", PATINA_POSED);
            CHECK(a.baked && b.baked && Same(a, b));
        }
        const MaterialChain chain = MaterialChain::Parse(stages);
        CHECK(chain.json() == stages);
        // Each stage a node, in order, between the two that always are; every edge from an output there is to a later node.
        const StageGraph g = chain.graph();
        CHECK(g.nodes.size() == chain.stages.size() + 2 && g.nodes.front().id == "surface" && g.nodes.back().id == "material");
        const auto place = [&](const std::string& id) {
            return std::find_if(g.nodes.begin(), g.nodes.end(), [&](const StageGraph::Node& n) { return n.id == id; }) - g.nodes.begin();
        };
        for (const StageGraph::Edge& e : g.edges) {
            const size_t from = place(e.from), to = place(e.to);
            CHECK(from < to && to < g.nodes.size());
            if (from < g.nodes.size())
                CHECK(std::count(g.nodes[from].outputs.begin(), g.nodes[from].outputs.end(), e.output) == 1);
        }
        for (size_t i = 0; i < g.nodes.size(); ++i)
            CHECK(place(g.nodes[i].id) == std::ptrdiff_t(i));   // (no two alike)
        patina_free(stages);
    }

    const StageGraph worn = MaterialChain::Builtin("worn_paint").graph();
    const auto linked = [&](const char* from, const char* output, const char* to, const char* input) {
        return std::any_of(worn.edges.begin(), worn.edges.end(), [&](const StageGraph::Edge& e) {
            return e.from == from && e.output == output && e.to == to && e.input == input;
        });
    };
    CHECK(linked("surface", "contact", "scratched", "where"));
    CHECK(linked("scratched", "scratched", "chips", "scratches"));
    CHECK(linked("speck, bigSpeck", "bigSpeck", "chips", "metalToo"));
    CHECK(linked("handled", "handled_ring", "grease", "albedo.mask"));
    CHECK(linked("scratched", "look", "chips", "below"));
    CHECK(linked("dust", "look", "material", "look"));
    CHECK(linked("edgeMask", "edgeMask", "material", "debug"));
    char* json = patina_material_graph("worn_paint", nullptr, nullptr, 0);
    CHECK(json && json::parse(json).get("nodes")->a.size() == worn.nodes.size());
    patina_free(json);

    // A chain made of the structs, stages of a kind apart from one another.
    MaterialChain c{.name = "scuffed", .params = {{"paint", {0.4f, 0.1f, 0.1f}}}};
    c.stages = {{"scratch", stage::Scratches{.density = "0.2 + contact"}},
                {"worn", stage::Value{"smooth(0.1, 0.4, convex) + scratch"}},
                {"soft", stage::Blur{.source = "scratch", .radius = 0.003f}},
                {"paint", stage::Layer{.albedo = {"$paint"}, .roughness = {"0.6"}}},
                {"dulled", stage::Value{"soft * 0.5"}},
                {"metal", stage::Layer{.albedo = {"0.8", "worn"}, .roughness = {"0.3", "dulled"}, .metalness = {"1", "worn"}}}};
    CHECK(Error([&] { c.compile(); }).empty());
    CHECK(Bake("{\"material\": " + c.json() + ", \"paint\": [0.1, 0.2, 0.6]}", "", PATINA_SPLIT).baked);

    const auto refused = [&](const Stage& s, const char* why) {
        MaterialChain bad = c;
        bad.stages.push_back(s);
        const std::string e = Error([&] { bad.compile(); });
        if (!Has(e, why) || !Has(e, s.name))
            std::fprintf(stderr, "\"%s\", not \"%s\"\n", e.c_str(), why);
        CHECK(Has(e, why) && Has(e, s.name));
    };
    refused({"far", stage::Blur{.source = "worn"}}, "is a value");
    refused({"wide", stage::Blur{.source = "scratch", .radius = 1}}, "0 to 0.05");
    refused({"soft", stage::Value{"1"}}, "already");
    refused({"loop", stage::Value{"loop + 1"}}, "comes after it");
    refused({"lit", stage::Facing{}}, "direction");
    CHECK(Has(Error([] { Material::Parse(R"({"stages": [{"type": "polish", "name": "p"}]})"); }), "polish"));
    CHECK(Has(Error([] { Material::Parse(R"({"stages": [{"type": "blur", "name": "p", "source": 1, "radios": 1}]})"); }), "radios"));
    CHECK(Has(Error([] { Material::Parse(R"({"stages": [], "layers": []})"); }), "one or the other"));

    // What a host learns of each type: a stage of its defaults is written with none of them.
    CHECK(StageTypes().size() + 1 == std::variant_size_v<decltype(Stage::does)>);   // (a sub-flow is listed by SubflowTypes)
    char* types = patina_stage_types();
    CHECK(types && json::parse(types).a.size() == StageTypes().size());
    patina_free(types);
    for (const StageType& t : StageTypes())
        for (const StageType::Property& p : t.properties)
            CHECK(!p.kind.empty() && !p.description.empty() && (!p.limited || p.least < p.most));

    // An inline material's text is in the key.
    const auto key = [&](const std::string& smart) {
        static const Part part;
        PatinaPartDesc d{};
        d.name = "k";
        d.mesh = {part.positions.data(), part.normals.data(), part.uvs.data(), uint32_t(part.positions.size() / 3), part.indices.data(),
                  uint32_t(part.indices.size()), part.faces.data(), uint32_t(part.faces.size() / 2)};
        for (int i = 0; i < 9; i += 4)
            d.pose.rotation[i] = 1;
        d.pose.scale = 1;
        d.smart = smart.c_str();
        char out[65] = "";
        CHECK(patina_part_key(&d, out, nullptr, 0));
        return std::string(out);
    };
    const std::string before = key("{\"material\": " + c.json() + "}");
    CHECK(before == key("{\"material\": " + c.json() + "}"));
    std::get<stage::Blur>(c.stages[2].does).radius = 0.004f;
    CHECK(before != key("{\"material\": " + c.json() + "}"));

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::puts("All stage checks passed");
    return 0;
}
