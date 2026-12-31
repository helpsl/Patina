#pragma once

// The stages' JSON, for the material's parser, and what sub-flows are made of (subflows.cpp).

#include <patina/growth.hpp>
#include <patina/stages.hpp>

#include "json.hpp"
#include "material_impl.hpp"

#include <functional>
#include <map>
#include <memory>

namespace patina::detail {

// One stage of `type` from its JSON, its numbers within their limits; `in`: the material whose sub-flows it may be.
Stage ReadStage(const std::string& type, const json::Value& v, const std::string& where, const MaterialChain* in = nullptr);
// A material's JSON with "stages" as one with "generators", "let", "layers" and "mask".
json::Value AsGeneratorsLetsLayers(const json::Value& root);
// A stage's properties as JSON.
json::Value SettingsOf(decltype(Stage::does) does);

// The names in an expression ("$": a parameter's), each once; not a function's, nor a part of a vector (.x).
std::vector<std::string> NamesIn(const std::string& text);
// Every text of a stage that is an expression or names a value, to be changed.
void EachText(Stage& s, const std::function<void(const char* key, std::string&)>& change);
// Those texts, each with the property it is.
std::vector<std::pair<std::string, std::string>> TextsOf(decltype(Stage::does) does);
bool DrawsMap(const Stage& s);
GeneratorType GeneratorTypeOf(const Stage& s);   // (of one that draws a map)
bool PaintsLayer(const Stage& s);
// The names in "a, b".
std::vector<std::string> Listed(const std::string& names);
// Whether a property of a stage's JSON is an expression (else a number, a direction... as it stands).
bool IsExpression(const std::string& type, const std::string& key);

// What a stage reads of another before it.
struct StageRead {
    int from;            // the stage; -1: the surface
    std::string output;
    size_t to;
    std::string input;
};
// All of them. Throws where a stage can't have what it names.
std::vector<StageRead> ReadsOf(const MaterialChain& c);
// Stage i as an error names it.
std::string PlaceOf(const MaterialChain& c, size_t i);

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
    // Of a whole material as a stage: that material, whose own sub-flows its stages can be, and whose parameters are the inputs.
    std::shared_ptr<const MaterialChain> material;

    // What the rest of a material reads an output by.
    std::string called(size_t output, const std::string& stage) const { return output == 0 ? stage : stage + "_" + outputs[output].name; }
};
// A material's JSON with what it uses of a library that others share ({name: definition}) in its own; as it was, if that is
// nothing. Its own go before those, and those before the built-in ones. `only`: the types
// to look for, in place of all that its stages use.
std::string WithLibrary(const std::string& material, const json::Value& shared, const std::vector<std::string>* only = nullptr);

// Of that name, for this material: its own, then a built-in one, then a built-in material. Null: there is none. Throws if it
// is wrong, or is made of itself.
std::shared_ptr<const Definition> DefinitionOf(const std::string& name, const MaterialChain* in);

// `alone`: the last stage's growth by itself, as an "arrival" material (growth.hpp).
MaterialChain Expand(const MaterialChain& c, bool alone = false, GrowthLook* look = nullptr, bool transmission = true);
// Whether something grows in it, by its stages or its sub-flows'.
bool Grows(const MaterialChain& c);

} // namespace patina::detail
