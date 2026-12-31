#include <patina/growth.hpp>

#include "stages_impl.hpp"

#include <algorithm>
#include <stdexcept>

namespace patina {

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

std::string WithGrowths(const std::string& material, const std::vector<GrowthRequest>& growths, const std::string& conditions, bool alone, GrowthLook* look, bool transmission) {
    MaterialChain c = MaterialChain::Parse(material);
    const std::string named = c.name.empty() ? "material" : c.name;
    if (!conditions.empty()) {   // (over the material's own)
        const json::Value given = json::parse(conditions);
        json::Value all = given;
        if (given.type != json::Value::Object)
            throw std::runtime_error(named + ": conditions: an object expected");
        if (!c.conditions.empty())
            for (const auto& [key, v] : json::parse(c.conditions).o)
                if (!given.get(key))
                    all.set(key, v);
        c.conditions = json::write(all);
    }
    for (size_t i = 0; i < growths.size(); ++i) {
        const std::string name = "growth" + std::to_string(i + 1);
        std::string of = growths[i].definition;
        if (of.find('{') != std::string::npos) {   // (its JSON itself)
            c.subflows.push_back({name + "_flow", of});
            of = name + "_flow";
        }
        json::Value stage = growths[i].settings.empty() ? json::Value::object() : json::parse(growths[i].settings);
        if (stage.type != json::Value::Object)
            throw std::runtime_error(named + ": " + of + ": an object expected");
        stage.set("name", name);
        Stage made = detail::ReadStage(of, stage, named + ": " + of, &c);
        const auto mask = std::find_if(c.stages.begin(), c.stages.end(), [](const Stage& s) { return std::holds_alternative<stage::Mask>(s.does); });
        c.stages.insert(alone && i + 1 == growths.size() ? c.stages.end() : mask, std::move(made));   // (a mask is drawn last)
    }
    if (alone && !detail::Grows(c))
        throw std::runtime_error(named + ": \"growth\": nothing grows in it");
    return detail::Expand(c, alone, look, transmission).json();
}

} // namespace patina
