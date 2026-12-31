#include "smart_block.hpp"

#include "material_impl.hpp"
#include "stages_impl.hpp"
#include "threads.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <variant>
#include <vector>

namespace patina::detail {

namespace {

// "" if there is none of that name.
std::string BuiltinText(const std::string& name) {
    for (size_t i = 0; i < kBuiltinMaterialCount; ++i)
        if (name == kBuiltinMaterials[i].name)
            return kBuiltinMaterials[i].json;
    return {};
}

std::string FileContents(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error(path + ": can't be read");
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Kept, as a host bakes many parts with one; by its contents too, so an edited file is read again.
const Material& FileMaterial(const std::string& path) {
    static Mutex mutex;
    static std::map<std::string, std::unique_ptr<Material>> loaded;
    const std::string contents = FileContents(path);
    const Locked lock(mutex);
    auto& material = loaded[path + '\n' + contents];
    if (!material)
        material = std::make_unique<Material>(Material::Load(path));
    return *material;
}

std::string FileIn(const char* materialDir, const std::string& name) {
    return (std::filesystem::path(materialDir ? materialDir : ".") / name).lexically_normal().string();
}

// The sub-flows and materials that the block's materials share, by name: given in it, or in a file.
json::Value LibraryOf(const json::Value& block, const char* materialDir) {
    const json::Value* given = block.get("library");
    if (!given)
        return json::Value::object();
    const json::Value library = given->type == json::Value::String ? json::parse(FileContents(FileIn(materialDir, given->s))) : *given;
    if (library.type != json::Value::Object)
        throw std::runtime_error("\"library\": {name: definition} or a file's name expected");
    return library;
}

// A smart block, not a material by itself (which can have a "library" too).
bool IsBlock(const json::Value& given) { return given.get("material") || given.get("growths") || given.get("growth"); }

// A growth's definition: the name of one in the library or a built-in one, or the JSON of one given in the block or in a file.
std::string GrowthDefinition(const json::Value& given, const json::Value& library, const char* materialDir) {
    if (given.type == json::Value::Object)
        return json::write(given);
    if (given.type != json::Value::String)
        throw std::runtime_error("\"growth\": a name or a definition expected");
    if (library.get(given.s))
        return given.s;
    for (size_t i = 0; i < kBuiltinSubflowCount; ++i)
        if (given.s == kBuiltinSubflows[i].name)
            return given.s;
    return FileContents(FileIn(materialDir, given.s));
}

GrowthRequest ReadGrowth(const json::Value& given, const json::Value& library, const char* materialDir) {
    if (given.type == json::Value::String)
        return {GrowthDefinition(given, library, materialDir), ""};
    const json::Value* growth = given.get("growth");
    if (!growth)
        throw std::runtime_error("a growth: its name, or {\"growth\": name, ...its parameters} expected");
    json::Value settings = json::Value::object();
    for (const auto& [key, value] : given.o)
        if (key != "growth")
            settings.set(key, value);
    return {GrowthDefinition(*growth, library, materialDir), json::write(settings)};
}

// Whether the material is baked as it is written: no sub-flow or growth in it, and no conditions that change it.
bool IsPlain(const std::string& material, const json::Value* conditions) {
    if (material.find("\"stages\"") == std::string::npos)
        return true;
    const MaterialChain chain = MaterialChain::Parse(material);
    const bool grows = std::any_of(chain.stages.begin(), chain.stages.end(), [](const Stage& s) {
        return std::holds_alternative<stage::Subflow>(s.does) || std::holds_alternative<stage::Growth>(s.does);
    });
    return chain.conditions.empty() && !grows &&
           (!conditions || WithGrowths(material, {}, json::write(*conditions)) == WithGrowths(material, {}, ""));
}

// The types of stages that a growth will be, or has in it.
std::vector<std::string> TypesOf(const GrowthRequest& request) {
    if (request.definition.find('{') == std::string::npos)
        return {request.definition};
    std::vector<std::string> types;
    const json::Value definition = json::parse(request.definition);
    if (const json::Value* stages = definition.get("stages"))
        for (const json::Value& stage : stages->a)
            if (const json::Value* type = stage.get("type"))
                types.push_back(type->s);
    return types;
}

// The block's material as the plain stages it stands for, with the block's growths and conditions ("" if it is plain).
std::string GrownText(const json::Value& block, const std::string& material, const json::Value& library, const char* materialDir, bool transmission, GrowthLook* look = nullptr) {
    const json::Value *growths = block.get("growths"), *alone = block.get("growth"), *conditions = block.get("conditions");
    if (growths && growths->type != json::Value::Array)
        throw std::runtime_error("\"growths\": a list expected");
    std::vector<GrowthRequest> requests;
    for (size_t i = 0; growths && i < growths->a.size(); ++i)
        requests.push_back(ReadGrowth(growths->a[i], library, materialDir));
    if (alone)
        requests.push_back(ReadGrowth(*alone, library, materialDir));
    if (requests.empty() && IsPlain(material, conditions))
        return {};
    std::vector<std::string> types;
    for (const GrowthRequest& request : requests)
        for (std::string& type : TypesOf(request))
            types.push_back(std::move(type));
    return WithGrowths(WithLibrary(material, library, &types), requests, conditions ? json::write(*conditions) : std::string(), alone, look, transmission);
}

void ReadMaterial(SmartBlock& smart, const json::Value& block, const json::Value& library, const char* materialDir) {
    const auto itself = [&](const std::string& text) {
        smart.inlineText = text;
        smart.ownMaterial = std::make_shared<const Material>(Material::Parse(text));
        smart.look.material = smart.ownMaterial.get();
    };
    const json::Value* given = block.get("material");
    if (given && given->type == json::Value::Object)
        itself(WithLibrary(json::write(*given), library));
    else if (const json::Value* shared = library.get(smart.materialName))
        itself(WithLibrary(json::write(*shared), library));
    else
        smart.look.material = Material::Builtin(smart.materialName);
    if (!smart.look.material) {
        const std::string path = FileIn(materialDir, smart.materialName), text = FileContents(path), whole = WithLibrary(text, library);
        if (whole != text) {
            itself(whole);
            return;
        }
        smart.materialPath = path;
        smart.look.material = &FileMaterial(smart.materialPath);
    }
}

bool IsOn(const json::Value& v) { return v.type == json::Value::Bool ? v.b : v.n != 0; }

// One of the block's own settings, or else a parameter of its material.
void ReadSetting(SmartBlock& smart, const std::string& key, const json::Value& value) {
    if (key == "texel") {
        if (value.type != json::Value::Number || !std::isfinite(value.n) || !(value.n > 0))
            throw std::runtime_error(smart.materialName + ": \"texel\" is metres, over 0");
        smart.texel = value.n;
    } else if (key == "detail")
        smart.look.detail = IsOn(value);
    else if (key == "focus")
        smart.focus = IsOn(value);
    else if (key == "normals")
        smart.normals = IsOn(value);
    else if (key == "height")
        smart.height = IsOn(value);
    else if (key == "transmission")
        smart.look.transmission = IsOn(value);
    else {
        std::vector<double>& numbers = smart.look.params[key];
        const auto add = [&](const json::Value& v) {
            if (v.type != json::Value::Number)
                throw std::runtime_error(smart.materialName + ": \"" + key + "\" is not a number or a colour");
            numbers.push_back(v.n);
        };
        if (value.type == json::Value::Array)
            std::for_each(value.a.begin(), value.a.end(), add);
        else
            add(value);
    }
}

void TakeImages(SmartBlock& smart, const PatinaInputImage* images, uint32_t count) {
    if (count && !images)
        throw std::runtime_error("images counted but not given");
    for (const Material::Impl::InputImage& wanted : smart.look.material->impl().images)
        for (uint32_t i = 0; i < count; ++i) {
            const auto& [name, image] = images[i];
            if (!name || name != wanted.name || !image.rgba)
                continue;
            if (!image.width || !image.height || image.width > 8192 || image.height > 8192)
                throw std::runtime_error("the image \"" + wanted.name + "\": 1 to 8192 pixels along a side expected");
            smart.look.images[wanted.name] = {image.width, image.height, std::vector<uint8_t>(image.rgba, image.rgba + 4 * size_t(image.width) * image.height)};
        }
}

} // namespace

std::string SmartBlock::writtenText() const {
    return !inlineText.empty()     ? inlineText
           : !materialPath.empty() ? FileContents(materialPath)
                                   : BuiltinText(materialName);
}

std::string MaterialNameOf(const json::Value& block) {
    const json::Value* material = block.get("material");
    if (material && material->type == json::Value::String)
        return material->s;
    if (material && material->type == json::Value::Object) {
        const json::Value* name = material->get("name");
        return name && name->type == json::Value::String && !name->s.empty() ? name->s : "material";
    }
    return "worn_paint";
}

SmartBlock ParseSmartBlock(const std::string& text, const char* materialDir) {
    const json::Value block = json::parse(text);
    if (block.type != json::Value::Object)
        throw std::runtime_error("the smart block is not an object");
    SmartBlock smart;
    smart.materialName = MaterialNameOf(block);
    const json::Value library = LibraryOf(block, materialDir);
    ReadMaterial(smart, block, library, materialDir);
    for (const auto& [key, value] : block.o)
        if (key != "material" && key != "library" && key != "growths" && key != "growth" && key != "conditions")
            ReadSetting(smart, key, value);
    smart.grownText = GrownText(block, smart.writtenText(), library, materialDir, smart.look.transmission, &smart.growthLook);
    if (!smart.grownText.empty()) {
        smart.ownMaterial = std::make_shared<const Material>(Material::Parse(smart.grownText));
        smart.look.material = smart.ownMaterial.get();
        // (a material that something grows on has lost its detail, which the renderer would draw over the growth)
        const Material::Impl& grown = smart.ownMaterial->impl();
        smart.look.detail = smart.look.detail && (!grown.detailLayers.empty() || grown.fineDetail.on);
    }
    return smart;
}

SmartBlock SmartBlockOf(const PatinaPartDesc& part) {
    SmartBlock smart = ParseSmartBlock(part.smart, part.materialDir);
    TakeImages(smart, part.images, part.imageCount);
    return smart;
}

SmartBlock SmartBlockOf(const PatinaTileDesc& tile) {
    SmartBlock smart = ParseSmartBlock(tile.smart ? tile.smart : "{}", tile.materialDir);
    TakeImages(smart, tile.images, tile.imageCount);
    return smart;
}

MaterialChain ParseMaterialChain(const std::string& given, const char* materialDir) {
    const size_t first = given.find_first_not_of(" \t\r\n");
    if (first != std::string::npos && given[first] == '{') {
        const json::Value block = json::parse(given);
        if (!IsBlock(block))
            return MaterialChain::Parse(given);
        const json::Value* material = block.get("material");
        const json::Value library = LibraryOf(block, materialDir);
        const std::string name = MaterialNameOf(block);
        const json::Value* shared = library.get(name);
        const std::string text = material && material->type == json::Value::Object ? WithLibrary(json::write(*material), library)
                                 : shared                                          ? WithLibrary(json::write(*shared), library)
                                 : !BuiltinText(name).empty()                      ? BuiltinText(name)
                                                                                   : WithLibrary(FileContents(FileIn(materialDir, name)), library);
        if (!block.get("growths") && !block.get("growth"))
            return MaterialChain::Parse(text);
        const json::Value* transmission = block.get("transmission");
        const std::string grown = GrownText(block, text, library, materialDir, transmission && IsOn(*transmission));
        return MaterialChain::Parse(!grown.empty() ? grown : text);
    }
    return !BuiltinText(given).empty() ? MaterialChain::Builtin(given)
                                       : MaterialChain::Load(FileIn(materialDir, given));
}

MaterialChain ParseWithAllOfLibrary(const std::string& given) {
    const json::Value block = json::parse(given);
    if (!IsBlock(block) && !(block.get("library") && !block.get("stages")))
        return MaterialChain::Parse(given);
    const json::Value library = LibraryOf(block, nullptr);
    const json::Value* material = block.get("material");
    std::vector<std::string> names;
    for (const auto& [name, definition] : library.o)
        names.push_back(name);
    return MaterialChain::Parse(WithLibrary(material && material->type == json::Value::Object ? json::write(*material) : R"({"stages": []})", library, &names));
}

} // namespace patina::detail
