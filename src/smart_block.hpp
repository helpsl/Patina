#pragma once

// A smart block's JSON: a material, what it is told, and what grows on it.

#include <patina/bake.hpp>
#include <patina/growth.hpp>
#include <patina/patina.h>
#include <patina/stages.hpp>

#include "json.hpp"

#include <memory>
#include <string>

namespace patina::detail {

struct SmartBlock {
    Look look;                 // its material: a built-in, one kept from a file, or `ownMaterial`
    std::string materialName;
    std::string materialPath;  // the file it is read from ("": none)
    std::string inlineText;    // its JSON, if that is in the block itself (else "")
    std::string grownText;     // its JSON with the block's growths and conditions in it ("": as it was written)
    std::shared_ptr<const Material> ownMaterial = {};   // made for this block, of grownText or inlineText
    double texel = 0.00125;    // metres
    bool focus = false, normals = false, height = false;
    GrowthLook growthLook;     // of a growth baked by itself

    // The material's JSON without the block's growths.
    std::string writtenText() const;
};

// `materialDir`: where files are looked for (null: the current folder). Throws std::exception.
SmartBlock ParseSmartBlock(const std::string& text, const char* materialDir);
// A part's, or a tile's, with the host's images that its material names. Throws for one that is no image.
SmartBlock SmartBlockOf(const PatinaPartDesc& part);
SmartBlock SmartBlockOf(const PatinaTileDesc& tile);

// What the block's material is called ("worn_paint" if it has none).
std::string MaterialNameOf(const json::Value& block);

// A material's stages, given a built-in's name, a file's, its JSON, or a smart block.
MaterialChain ParseMaterialChain(const std::string& given, const char* materialDir);
// A material's, or a smart block's (or only its "library"), with every entry of the library, used or not: to list them.
MaterialChain ParseWithAllOfLibrary(const std::string& given);

} // namespace patina::detail
