#pragma once

// The stages' JSON, for the material's parser, and what sub-flows are made of (subflows.cpp).

#include <patina/growth.hpp>
#include <patina/stages.hpp>

#include "json.hpp"

#include <functional>
#include <map>

namespace patina::detail {

// One stage of `type` from its JSON, its numbers within their limits; `in`: the material whose sub-flows it may be.
Stage ReadStage(const std::string& type, const json::Value& v, const std::string& where, const MaterialChain* in = nullptr);
// A material's JSON with "stages" as one with "generators", "let", "layers" and "mask".
json::Value ByKind(const json::Value& root);

// The names in an expression ("$": a parameter's), each once; not a function's, nor a part of a vector (.x).
std::vector<std::string> NamesIn(const std::string& text);
// Every text of a stage that is an expression or names a value, to be changed.
void EachText(Stage& s, const std::function<void(const char* key, std::string&)>& change);
// Whether it draws a map.
bool DrawsMap(const Stage& s);
// The names in "a, b".
std::vector<std::string> Listed(const std::string& names);
// Whether a property of a stage's JSON is an expression (else a number, a direction... as it stands).
bool IsExpression(const std::string& type, const std::string& key);

// A sub-flow's definition.
struct Definition {
    struct Input {
        std::string name, description;
        json::Value standard;
        bool limited = false;
        double least = 0, most = 0;
    };
    struct Output {
        std::string name, expression;
        bool map = false;   // it is a map as it stands, which stages that draw maps can read
    };
    std::string name, description, text;
    std::vector<Input> inputs;
    std::vector<Output> outputs;
    std::vector<json::Value> stages;
    bool look = false, growth = false, builtin = false;

    // What the rest of a material reads an output by.
    std::string called(size_t output, const std::string& stage) const { return output == 0 ? stage : stage + "_" + outputs[output].name; }
};
// Of that name, for this material (its own first); null: there is none. Throws if it is wrong, or is made of itself.
std::shared_ptr<const Definition> DefinitionOf(const std::string& name, const MaterialChain* in);

// `alone`: the last stage's growth by itself, as an "arrival" material (growth.hpp).
MaterialChain Expand(const MaterialChain& c, bool alone = false, GrowthLook* look = nullptr);
// Whether something grows in it, by its stages or its sub-flows'.
bool Grows(const MaterialChain& c);

} // namespace patina::detail
