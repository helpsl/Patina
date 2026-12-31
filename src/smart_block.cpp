#include "smart_block.hpp"

#include "material_impl.hpp"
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

// A growth's definition: a built-in sub-flow's name, or the JSON of one given in the block or in a file.
std::string GrowthDefinition(const json::Value& given, const char* materialDir) {
    if (given.type == json::Value::Object)
        return json::write(given);
    if (given.type != json::Value::String)
        throw std::runtime_error("\"growth\": a name or a definition expected");
    for (size_t i = 0; i < kBuiltinSubflowCount; ++i)
        if (given.s == kBuiltinSubflows[i].name)
            return given.s;
    return FileContents((std::filesystem::path(materialDir ? materialDir : ".") / given.s).lexically_normal().string());
}

GrowthRequest ReadGrowth(const json::Value& given, const char* materialDir) {
    if (given.type == json::Value::String)
        return {GrowthDefinition(given, materialDir), ""};
    const json::Value* growth = given.get("growth");
    if (!growth)
        throw std::runtime_error("a growth: its name, or {\"growth\": name, ...its parameters} expected");
    json::Value settings = json::Value::object();
    for (const auto& [key, value] : given.o)
        if (key != "growth")
            settings.set(key, value);
    return {GrowthDefinition(*growth, materialDir), json::write(settings)};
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

// The block's material as the plain stages it stands for, with the block's growths and conditions ("" if it is plain).
std::string GrownText(const json::Value& block, const std::string& material, const char* materialDir, bool transmission, GrowthLook* look = nullptr) {
    const json::Value *growths = block.get("growths"), *alone = block.get("growth"), *conditions = block.get("conditions");
    if (growths && growths->type != json::Value::Array)
        throw std::runtime_error("\"growths\": a list expected");
    std::vector<GrowthRequest> requests;
    for (size_t i = 0; growths && i < growths->a.size(); ++i)
        requests.push_back(ReadGrowth(growths->a[i], materialDir));
    if (alone)
        requests.push_back(ReadGrowth(*alone, materialDir));
    if (requests.empty() && IsPlain(material, conditions))
        return {};
    return WithGrowths(material, requests, conditions ? json::write(*conditions) : std::string(), alone, look, transmission);
}

void ReadMaterial(SmartBlock& smart, const json::Value& block, const char* materialDir) {
    const json::Value* given = block.get("material");
    if (given && given->type == json::Value::Object) {
        smart.inlineText = json::write(*given);
        smart.ownMaterial = std::make_shared<const Material>(Material::Parse(smart.inlineText));
        smart.look.material = smart.ownMaterial.get();
    } else
        smart.look.material = Material::Builtin(smart.materialName);
    if (!smart.look.material) {
        smart.materialPath = (std::filesystem::path(materialDir ? materialDir : ".") / smart.materialName).lexically_normal().string();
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
    ReadMaterial(smart, block, materialDir);
    for (const auto& [key, value] : block.o)
        if (key != "material" && key != "growths" && key != "growth" && key != "conditions")
            ReadSetting(smart, key, value);
    smart.grownText = GrownText(block, smart.writtenText(), materialDir, smart.look.transmission, &smart.growthLook);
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
        if (!block.get("growths") && !block.get("growth"))
            return MaterialChain::Parse(given);
        const json::Value* material = block.get("material");
        const std::string name = MaterialNameOf(block);
        const std::string text = material && material->type == json::Value::Object ? json::write(*material)
                                 : !BuiltinText(name).empty()                      ? BuiltinText(name)
                                                                                   : FileContents((std::filesystem::path(materialDir ? materialDir : ".") / name).string());
        const json::Value* transmission = block.get("transmission");
        const std::string grown = GrownText(block, text, materialDir, transmission && IsOn(*transmission));
        return MaterialChain::Parse(!grown.empty() ? grown : given);
    }
    return !BuiltinText(given).empty() ? MaterialChain::Builtin(given)
                                       : MaterialChain::Load((std::filesystem::path(materialDir ? materialDir : ".") / given).string());
}

} // namespace patina::detail
