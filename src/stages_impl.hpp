#pragma once

// The stages' JSON, for the material's parser.

#include <patina/stages.hpp>

#include "json.hpp"

namespace patina::detail {

// One stage of `type` from its JSON, its numbers within their limits.
Stage ReadStage(const std::string& type, const json::Value& v, const std::string& where);
// A material's JSON with "stages" as one with "generators", "let", "layers" and "mask".
json::Value ByKind(const json::Value& root);

} // namespace patina::detail
