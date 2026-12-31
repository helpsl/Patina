#include "material_impl.hpp"

#include "json.hpp"
#include "stages_impl.hpp"
#include "surface.hpp"
#include "threads.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace patina {

namespace {

using detail::Expr;
using detail::ExprNames;
using detail::Fail;

// An expression from a string, or a number written as one.
Expr Compile(const json::Value& v, const ExprNames& names, const std::string& where) {
    std::string text;
    if (v.type == json::Value::String)
        text = v.s;
    else if (v.type == json::Value::Number)
        text = json::number(v.n);
    else
        Fail(where, "an expression (a string) or a number expected");
    try {
        return Expr::Compile(text, names);
    } catch (const std::runtime_error& e) {
        Fail(where, e.what());
    }
}

void OnlyKeys(const json::Value& v, std::initializer_list<const char*> keys, const std::string& where) {
    for (const auto& [key, value] : v.o) {
        bool known = false;
        for (const char* k : keys)
            known = known || key == k;
        if (!known)
            Fail(where, "unknown key \"" + key + "\"");
    }
}

std::string Trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// Reads a material's JSON. The keys are read in an order that lets each use the names of those before it.
class MaterialReader {
public:
    explicit MaterialReader(const json::Value& root)
      : root(root) { }

    Material::Impl read() {
        if (root.type != json::Value::Object)
            Fail("material", "an object expected");
        OnlyKeys(root, {"name", "description", "params", "generators", "let", "layers", "mask", "debug", "detail", "fineDetail", "samples", "stock", "images", "film", "arrival"}, "material");
        if (const json::Value* name = root.get("name"); name && name->type == json::Value::String)
            m.name = name->s;
        where = m.name.empty() ? "material" : m.name;
        film = root.get("film"), arrival = root.get("arrival");

        readIfGiven("params", &MaterialReader::readParams);
        for (const char* map : detail::kSurfaceMaps)
            names.maps.push_back(map);
        readIfGiven("samples", &MaterialReader::readSamples);
        readIfGiven("images", &MaterialReader::readImages);
        readIfGiven("stock", &MaterialReader::readStock);
        readIfGiven("generators", &MaterialReader::readGenerators);
        readIfGiven("let", &MaterialReader::readLets);
        if (film || arrival)
            readFilmOrArrival();
        readIfGiven("layers", &MaterialReader::readLayers);
        readIfGiven("mask", &MaterialReader::readMask);
        readIfGiven("detail", &MaterialReader::readDetail);
        readIfGiven("fineDetail", &MaterialReader::readFineDetail);
        readIfGiven("debug", &MaterialReader::readDebug);
        return std::move(m);
    }

private:
    const json::Value& root;
    const json::Value *film = nullptr, *arrival = nullptr;
    Material::Impl m;
    ExprNames names;     // what an expression may use so far
    std::string where;   // for errors
    int looksOpen = 0;   // "fresh" layers without their "over" yet

    void readIfGiven(const char* key, void (MaterialReader::*readValue)(const json::Value&)) {
        if (const json::Value* given = root.get(key))
            (this->*readValue)(*given);
    }
    // For an expression worked out once, from the parameters alone.
    ExprNames parameterNames() const {
        ExprNames out = names;
        out.texel = false;
        return out;
    }
    void addParam(Material::Param param) {
        detail::Val val{};
        val.n = static_cast<uint8_t>(param.value.size());
        for (size_t k = 0; k < param.value.size(); ++k)
            val.v[k] = param.value[k];
        names.params.push_back(param.name);
        names.paramSizes.push_back(val.n);
        m.defaults.push_back(val);
        m.params.push_back(std::move(param));
    }
    // The index of the last let's value of that name (-1: none).
    int findLet(const std::string& name) const {
        for (size_t i = names.lets.size(); i-- > 0;)
            if (names.lets[i] == name)
                return static_cast<int>(i);
        return -1;
    }

    void readParams(const json::Value& params) {
        for (const auto& [key, v] : params.o) {
            Material::Param p{key, {}};
            if (v.type == json::Value::Number)
                p.value = {v.n};
            else if (v.type == json::Value::Array && v.a.size() == 3)
                for (const json::Value& x : v.a) {
                    if (x.type != json::Value::Number)
                        Fail(where + ": params." + key, "numbers expected");
                    p.value.push_back(x.n);
                }
            else
                Fail(where + ": params." + key, "a number or a colour [r, g, b] expected");
            addParam(std::move(p));
        }
    }

    void readSamples(const json::Value& samples) {
        if (samples.type != json::Value::Number || !(samples.n == 1 || samples.n == 2 || samples.n == 3 || samples.n == 4))
            Fail(where + ": samples", "1, 2, 3 or 4 expected");
        m.samples = static_cast<int>(samples.n);
    }

    void readImages(const json::Value& images) {
        const std::string at = where + ": images";
        if (images.type != json::Value::Object)
            Fail(at, "an object expected: {\"name\": {}, ...}");
        for (const auto& [name, given] : images.o) {
            const std::string here = at + "." + name;
            const bool word = !name.empty() && !std::isdigit(static_cast<unsigned char>(name[0])) &&
                              std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; });
            if (!word)
                Fail(here, "a name of letters, digits and _ expected");
            if (given.type != json::Value::Object)
                Fail(here, "an object expected");
            OnlyKeys(given, {"description", "linear", "repeats"}, here);
            const auto isOn = [&](const char* key) {
                const json::Value* v = given.get(key);
                if (v && v->type != json::Value::Bool)
                    Fail(here + "." + key, "true or false expected");
                return v && v->b;
            };
            m.images.push_back({name, isOn("linear"), isOn("repeats")});
            names.images.push_back(name);
        }
    }

    // The solid the part was cut from: its frame becomes four more parameters.
    void readStock(const json::Value& stock) {
        if (stock.type != json::Value::Object)
            Fail(where + ": stock", "an object expected");
        OnlyKeys(stock, {"description", "at", "axis", "along", "scale"}, where + ": stock");
        m.stock = static_cast<int>(m.params.size());
        names.stock = true;
        const std::pair<const char*, std::vector<double>> frame[] = {
            {"at", {0, 0, 0}}, {"axis", {0, 0, 1}}, {"along", {1, 0, 0}}, {"scale", {1}}};
        for (const auto& [key, standard] : frame) {
            std::string param = std::string("stock") + key;
            param[5] = static_cast<char>(std::toupper(static_cast<unsigned char>(param[5])));
            Material::Param p{param, standard};
            if (const json::Value* v = stock.get(key)) {
                p.value.clear();
                if (v->type == json::Value::Number)
                    p.value.push_back(v->n);
                else if (v->type == json::Value::Array)
                    for (const json::Value& x : v->a)
                        p.value.push_back(x.type == json::Value::Number ? x.n : 0);
                if (p.value.size() != standard.size())
                    Fail(where + ": stock." + key, standard.size() == 1 ? "a number expected" : "[x, y, z] expected");
            }
            if (std::find(names.params.begin(), names.params.end(), param) != names.params.end())
                Fail(where + ": params." + param, "the stock's own parameter");
            addParam(std::move(p));
        }
    }

    void readGenerators(const json::Value& generators) {
        for (size_t i = 0; i < generators.a.size(); ++i)
            readGenerator(generators.a[i], where + ": generators[" + std::to_string(i) + "]");
    }

    void readGenerator(const json::Value& given, const std::string& at) {
        const json::Value* type = given.get("type");
        // (its properties, limits and defaults: stages.cpp)
        const Stage s = detail::ReadStage(type ? type->s : "", given, at);
        Material::Impl::Generator gen;
        gen.type = detail::GeneratorTypeOf(s);
        gen.name = s.name;
        const auto toward = [&](const stage::Direction& d) { gen.direction = d.toward, gen.vector = d.vector, gen.partFrame = d.ofPart; };
        const auto expression = [&](const char* key, const std::string& text, bool texel) {
            ExprNames own = names;
            own.texel = own.texel && texel;
            Expr e = Compile(json::Value(text), own, at + "." + key);
            if (e.size() != 1)
                Fail(at + "." + key, "a number expected");
            return e;
        };
        if (const auto* d = std::get_if<stage::Scratches>(&s.does)) {
            gen.width = d->width;
            gen.amount = expression("amount", d->amount, false), gen.density = expression("density", d->density, true);
        } else if (const auto* d = std::get_if<stage::Flecks>(&s.does)) {
            gen.amount = expression("amount", d->amount, false), gen.density = expression("density", d->density, true);
            gen.sizeMin = d->smallest, gen.sizeMax = d->largest, gen.smear = d->smear;
            toward(d->direction);
        } else if (const auto* d = std::get_if<stage::Flow>(&s.does)) {
            gen.density = expression("source", d->source, true);
            gen.seeds = d->seeds, gen.length = d->length, gen.width = d->width, gen.meander = d->meander, gen.spread = d->spread;
            toward(d->direction);
        } else if (const auto* d = std::get_if<stage::Branches>(&s.does)) {
            gen.amount = expression("amount", d->amount, false), gen.density = expression("source", d->source, true);
            gen.sizeMin = d->shortest, gen.sizeMax = d->longest, gen.width = d->width, gen.meander = d->wander;
            gen.angle = d->angle, gen.uneven = d->spread, gen.sideways = d->side, gen.jagged = d->jagged, gen.splits = d->splits, gen.twigs = d->twigs;
            if (!d->imperfections.empty())
                gen.imperfections = expression("imperfections", d->imperfections, true), gen.follow = d->follow;
            if (!d->growth.empty())
                gen.growth = expression("growth", d->growth, true);
            toward(d->direction);
        } else if (const auto* d = std::get_if<stage::Blur>(&s.does)) {
            gen.density = expression("source", d->source, true), gen.radius = d->radius;
        } else if (const auto* d = std::get_if<stage::Exposure>(&s.does)) {
            gen.cone = d->cone, gen.reach = d->reach, gen.rays = d->rays;
            toward(d->direction);
        } else if (const auto* d = std::get_if<stage::Facing>(&s.does)) {
            gen.side = d->side;
            toward(d->direction);
        } else
            Fail(at, "a stage that draws a map expected");
        names.maps.push_back(gen.name);
        if (const char* second = detail::SecondMap(NameOf(gen.type)))
            names.maps.push_back(gen.name + second); // the bake adds it next
        m.generators.push_back(std::move(gen));
    }

    void readLets(const json::Value& lets) {
        for (const auto& [key, v] : lets.o) {
            const std::string at = where + ": let." + key;
            std::vector<std::string> bound;
            std::stringstream s(key);
            for (std::string part; std::getline(s, part, ',');)
                bound.push_back(Trim(part));
            if (bound.empty() || bound.size() > 2)
                Fail(at, "one name, or two for a pair");
            Material::Impl::Let let{Compile(v, names, at), m.letCount, static_cast<int>(bound.size())};
            if ((bound.size() == 2) != (let.expr.size() == 2))
                Fail(at, bound.size() == 2 ? "two names, but not a pair" : "a pair (specks) needs two names");
            for (const std::string& b : bound) {
                names.lets.push_back(b);
                names.letSizes.push_back(let.count == 2 ? 1 : static_cast<uint8_t>(let.expr.size()));
            }
            m.letCount += let.count;
            m.lets.push_back(std::move(let));
        }
    }

    void readFilmOrArrival() {
        const std::string at = where + (film ? ": film" : ": arrival");
        if (film && arrival)
            Fail(where, "a film or a growth's arrival, not both");
        if (arrival && (root.get("detail") || root.get("fineDetail")))
            Fail(at, "not beside a runtime detail (\"detail\" or \"fineDetail\"): the renderer would draw it over the growth");
        const json::Value& from = film ? *film : *arrival;
        if (from.type != json::Value::Object)
            Fail(at, "an object expected");
        film ? OnlyKeys(from, {"description", "index", "least", "most"}, at) : OnlyKeys(from, {"description", "most"}, at);
        m.extra.what = film ? Material::Impl::SecondLook::Film : Material::Impl::SecondLook::Growth;
        const ExprNames once = parameterNames();
        const auto number = [&](const char* key, double otherwise) {
            const json::Value* v = from.get(key);
            Expr e = Compile(v ? *v : json::Value(otherwise), once, at + "." + key);
            if (e.size() != 1)
                Fail(at + "." + key, "a number expected");
            return e;
        };
        m.extra.index = number("index", 1.3), m.extra.least = number("least", film ? 100 : 0), m.extra.most = number("most", film ? 400 : 0.01);
    }

    void readLayers(const json::Value& layers) {
        for (size_t i = 0; i < layers.a.size(); ++i)
            readLayer(layers.a[i], "layers[" + std::to_string(i) + "]");
        if (looksOpen)
            Fail(where, "a \"fresh\" layer, and none after it with an \"over\"");
    }

    void readLayer(const json::Value& l, const std::string& unnamed) {
        const char* channels[] = {"albedo", "roughness", "metalness", "height", arrival ? "arrival" : "film", arrival ? "thickness" : "filmThickness", "transmission", "haze"};
        const int sizes[] = {3, 1, 1, 1, 1, 1, 1, 1};
        Material::Impl::Layer layer;
        if (const json::Value* name = l.get("name"))
            layer.name = name->s;
        const std::string at = where + ": " + (layer.name.empty() ? unnamed : layer.name);
        OnlyKeys(l, {"name", "description", "fresh", "over", "albedo", "roughness", "metalness", "height", channels[4], channels[5], "transmission", "haze"}, at);
        if (!film && !arrival && (l.get("film") || l.get("filmThickness")))
            Fail(at, "a film's channel, but the material has no \"film\" (its index, least and most)");
        if (const json::Value* fresh = l.get("fresh"); fresh && fresh->b) {
            layer.fresh = true;
            if (++looksOpen > Material::Impl::kLooksInLooks)
                Fail(at, "looks too deep in each other");
        }
        for (int c = 0; c < Material::Impl::kChannels; ++c)
            if (const json::Value* v = l.get(channels[c]))
                layer.ops.push_back(readChannel(*v, static_cast<Material::Impl::Channel>(c), sizes[c], at + "." + channels[c]));
        if (!l.get("transmission"))
            stopLight(layer);
        if (const json::Value* over = l.get("over")) {
            if (--looksOpen < 0)
                Fail(at + ".over", "no \"fresh\" layer before it");
            layer.puts = true;
            layer.over = Compile(*over, names, at + ".over");
            if (layer.over.size() != 1)
                Fail(at + ".over", "a number expected");
        }
        m.layers.push_back(std::move(layer));
    }

    // What a layer paints lets no light through, unless it says.
    void stopLight(Material::Impl::Layer& layer) const {
        const auto albedo = std::find_if(layer.ops.begin(), layer.ops.end(), [](const auto& op) { return op.channel == Material::Impl::Albedo; });
        if (albedo == layer.ops.end())
            return;
        Material::Impl::Op stopped = *albedo;
        stopped.channel = Material::Impl::Transmission;
        stopped.to = Expr::Compile("0", names);
        layer.ops.push_back(std::move(stopped));
    }

    Material::Impl::Op readChannel(const json::Value& given, Material::Impl::Channel channel, int size, const std::string& at) {
        ExprNames here = names;
        here.belowSize = size;
        Material::Impl::Op op;
        op.channel = channel;
        if (given.type == json::Value::Object) {
            OnlyKeys(given, {"to", "mask"}, at);
            const json::Value* to = given.get("to");
            const json::Value* mask = given.get("mask");
            if (!to || !mask)
                Fail(at, "\"to\" and \"mask\" expected");
            op.to = Compile(*to, here, at + ".to");
            op.mask = Compile(*mask, here, at + ".mask");
            op.blend = true;
            if (op.mask.size() != 1)
                Fail(at + ".mask", "a number expected");
        } else {
            op.to = Compile(given, here, at);
        }
        if (op.to.size() != 1 && op.to.size() != size)
            Fail(at, size == 3 ? "a colour or a number expected" : "a number expected");
        m.hasHeight = m.hasHeight || channel == Material::Impl::Height;
        m.readsUnder = m.readsUnder || op.to.readsUnder() || (op.blend && op.mask.readsUnder());
        return op;
    }

    void readMask(const json::Value& mask) {
        const std::string at = where + ": mask";
        OnlyKeys(mask, {"description", "layer", "placement", "noise", "noiseMax", "albedo", "roughness", "metalness", "weight"}, at);
        Material::Impl::Mask& mk = m.mask;
        auto str = [&](const char* key) {
            const json::Value* v = mask.get(key);
            if (!v || v->type != json::Value::String || v->s.empty())
                Fail(at + "." + key, "a name expected");
            return v->s;
        };
        const std::string layerName = str("layer"), placement = str("placement"), noise = str("noise");
        auto letIndex = [&](const std::string& n, const char* key) {
            for (size_t i = 0; i < names.lets.size(); ++i)
                if (names.lets[i] == n) {
                    if (names.letSizes[i] != 1)
                        Fail(at + "." + key, "a number let expected");
                    return static_cast<int>(i);
                }
            Fail(at + "." + key, "one of its lets expected");
            return -1;
        };
        mk.placement = letIndex(placement, "placement");
        mk.noise = letIndex(noise, "noise");
        if (const json::Value* v = mask.get("noiseMax"); v && v->type == json::Value::Number && v->n > 0)
            mk.noiseMax = v->n;
        else
            Fail(at + ".noiseMax", "a number above 0 expected (the noise let's largest value)");
        for (const Material::Impl::Layer& l : m.layers)
            if (l.name == layerName)
                Fail(at + ".layer", "a new layer's name expected (the mask adds it, last)");
        const ExprNames once = parameterNames();
        const char* channels[] = {"albedo", "roughness", "metalness"};
        const int sizes[] = {3, 1, 1};
        Expr* targets[] = {&mk.albedo, &mk.roughness, &mk.metalness};
        const json::Value* weight = mask.get("weight");
        if (!weight || weight->type != json::Value::Array || weight->a.size() != 3)
            Fail(at + ".weight", "three expected: the albedo's, the roughness's and the metalness's");
        Material::Impl::Layer layer;
        layer.name = layerName;
        for (int c = 0; c < 3; ++c) {
            const json::Value* v = mask.get(channels[c]);
            if (!v)
                Fail(at, std::string("\"") + channels[c] + "\" expected");
            *targets[c] = Compile(*v, once, at + "." + channels[c]);
            if (targets[c]->size() != 1 && targets[c]->size() != sizes[c])
                Fail(at + "." + channels[c], sizes[c] == 3 ? "a colour expected" : "a number expected");
            mk.weight[c] = Compile(weight->a[c], once, at + ".weight");
            if (mk.weight[c].size() != 1)
                Fail(at + ".weight", "numbers expected");
            ExprNames here = names;
            here.belowSize = sizes[c];
            Material::Impl::Op op;
            op.channel = static_cast<Material::Impl::Channel>(c);
            op.to = Compile(*v, here, at + "." + channels[c]);
            op.mask = Compile(json::Value("clamp01((" + mk.weight[c].text() + ") * (" + placement + " * " + noise + "))"),
                              here, at + ".weight");
            op.blend = true;
            layer.ops.push_back(std::move(op));
        }
        stopLight(layer);
        mk.layer = static_cast<int>(m.layers.size());
        m.layers.push_back(std::move(layer));
        mk.on = true;
    }

    void readDetail(const json::Value& detail) {
        const std::string at = where + ": detail";
        OnlyKeys(detail, {"description", "noise", "layers"}, at);
        const json::Value* noise = detail.get("noise");
        const json::Value* layers = detail.get("layers");
        if (!noise || noise->type != json::Value::Array || noise->a.empty())
            Fail(at + ".noise", "its octave groups expected: [{frequency, octaves, amount}, ...]");
        for (const json::Value& n : noise->a) {
            OnlyKeys(n, {"frequency", "octaves", "amount"}, at + ".noise");
            Material::Impl::DetailNoise dn;
            const json::Value *f = n.get("frequency"), *o = n.get("octaves"), *a = n.get("amount");
            if (!f || !o || !a || f->type != json::Value::Number || o->type != json::Value::Number || a->type != json::Value::Number)
                Fail(at + ".noise", "frequency, octaves and amount (numbers) expected");
            dn.frequency = f->n, dn.octaves = static_cast<int>(o->n), dn.amount = a->n;
            m.detailNoise.push_back(dn);
        }
        if (!layers || layers->type != json::Value::Array || layers->a.empty() || layers->a.size() > 2)
            Fail(at + ".layers", "one or two layers expected");
        const ExprNames once = parameterNames();
        for (const json::Value& l : layers->a) {
            OnlyKeys(l, {"layer", "field", "bakedMask", "at", "albedo", "roughness", "metalness", "film", "filmThickness"}, at + ".layers");
            if (!film && (l.get("film") || l.get("filmThickness")))
                Fail(at + ".layers", "a film's channel, but the material has no \"film\"");
            Material::Impl::DetailLayer dl;
            const json::Value* name = l.get("layer");
            for (size_t i = 0; name && i < m.layers.size(); ++i)
                if (m.layers[i].name == name->s)
                    dl.layer = static_cast<int>(i);
            if (dl.layer < 0)
                Fail(at + ".layers", "\"layer\": the name of one of its layers expected");
            const std::string here = at + "." + name->s;
            auto need = [&](const char* key, const ExprNames& n, int size) {
                const json::Value* v = l.get(key);
                if (!v)
                    Fail(here, std::string("\"") + key + "\" expected");
                Expr e = Compile(*v, n, here + "." + key);
                if (e.size() != 1 && e.size() != size)
                    Fail(here + "." + key, size == 3 ? "a colour expected" : "a number expected");
                return e;
            };
            dl.field = need("field", names, 1);
            dl.bakedMask = need("bakedMask", names, 1);
            if (const json::Value* a = l.get("at"); a && a->type == json::Value::Number)
                dl.at = a->n;
            else
                Fail(here + ".at", "a number expected");
            dl.albedo = need("albedo", once, 3);
            dl.roughness = need("roughness", once, 1);
            dl.metalness = need("metalness", once, 1);
            const auto orNone = [&](const char* key) { return l.get(key) ? need(key, once, 1) : Compile(json::Value(0.0), once, here + "." + key); };
            dl.film = orNone("film"), dl.thickness = orNone("filmThickness");
            m.detailLayers.push_back(std::move(dl));
        }
    }

    void readFineDetail(const json::Value& given) {
        const std::string at = where + ": fineDetail";
        if (!m.detailLayers.empty())
            Fail(at, "a material has chip layers (\"detail\") or a fine detail, not both");
        OnlyKeys(given, {"description", "brush", "grain", "scratches", "roughness", "albedo", "scratch", "anisotropy", "bakedValues", "normals"}, at);
        Material::Impl::FineDetail& fine = m.fineDetail;
        fine.on = true;
        auto number = [&](const json::Value& o, const char* key, const std::string& here, bool need) -> double {
            const json::Value* v = o.get(key);
            if (!v) {
                if (need)
                    Fail(here, std::string("\"") + key + "\" expected");
                return 0;
            }
            if (v->type != json::Value::Number)
                Fail(here + "." + key, "a number expected");
            return v->n;
        };
        auto range = [&](const json::Value& o, const char* key, const std::string& here, double out[2]) {
            const json::Value* v = o.get(key);
            if (!v)
                return;
            if (v->type != json::Value::Array || v->a.size() != 2 || v->a[0].type != json::Value::Number ||
                v->a[1].type != json::Value::Number)
                Fail(here + "." + key, "[least, most] expected");
            out[0] = v->a[0].n, out[1] = v->a[1].n;
        };
        const ExprNames once = parameterNames();
        auto expr = [&](const json::Value* o, const char* key, const std::string& here, const ExprNames& n, double otherwise) {
            const json::Value* v = o ? o->get(key) : nullptr;
            if (!v) {
                json::Value d;
                d.type = json::Value::Number;
                d.n = otherwise;
                return Compile(d, n, here + "." + key);
            }
            Expr e = Compile(*v, n, here + "." + key);
            if (e.size() != 1)
                Fail(here + "." + key, "a number expected");
            return e;
        };
        if (const json::Value* b = given.get("brush")) {
            OnlyKeys(*b, {"frequency", "octaves", "stretch"}, at + ".brush");
            fine.brushFrequency = number(*b, "frequency", at + ".brush", true);
            fine.brushOctaves = std::max(1, static_cast<int>(number(*b, "octaves", at + ".brush", true)));
            if (b->get("stretch"))
                fine.brushStretch = number(*b, "stretch", at + ".brush", true);
        }
        if (const json::Value* g = given.get("grain")) {
            OnlyKeys(*g, {"frequency", "octaves"}, at + ".grain");
            fine.grainFrequency = number(*g, "frequency", at + ".grain", true);
            fine.grainOctaves = std::max(1, static_cast<int>(number(*g, "octaves", at + ".grain", true)));
        }
        if (const json::Value* s = given.get("scratches")) {
            OnlyKeys(*s, {"count", "length", "width"}, at + ".scratches");
            fine.scratchCount = std::max(0, static_cast<int>(number(*s, "count", at + ".scratches", true)));
            range(*s, "length", at + ".scratches", fine.scratchLength);
            range(*s, "width", at + ".scratches", fine.scratchWidth);
        }
        const json::Value *r = given.get("roughness"), *a = given.get("albedo"), *sc = given.get("scratch");
        if (r)
            OnlyKeys(*r, {"brush", "grain"}, at + ".roughness");
        if (a)
            OnlyKeys(*a, {"brush", "grain"}, at + ".albedo");
        if (sc)
            OnlyKeys(*sc, {"amount", "albedo", "add", "roughness", "strength", "film", "transmission", "haze"}, at + ".scratch");
        fine.roughBrush = expr(r, "brush", at + ".roughness", once, 0);
        fine.roughGrain = expr(r, "grain", at + ".roughness", once, 0);
        fine.albedoBrush = expr(a, "brush", at + ".albedo", once, 0);
        fine.albedoGrain = expr(a, "grain", at + ".albedo", once, 0);
        fine.scratchAlbedo = expr(sc, "albedo", at + ".scratch", once, 1);
        fine.scratchAdd = expr(sc, "add", at + ".scratch", once, 0);
        fine.scratchRough = expr(sc, "roughness", at + ".scratch", once, 1);
        fine.scratchStrength = expr(sc, "strength", at + ".scratch", once, 1);
        fine.scratchFilm = expr(sc, "film", at + ".scratch", once, 1);
        fine.scratchTransmission = expr(sc, "transmission", at + ".scratch", once, 1);
        fine.scratchHaze = expr(sc, "haze", at + ".scratch", once, 0);
        fine.amount = expr(sc, "amount", at + ".scratch", names, 0);
        fine.anisotropy = expr(&given, "anisotropy", at, once, 0);
        if (const json::Value* s = given.get("bakedValues")) {
            for (const auto& [key, v] : s->o) {
                const int found = findLet(key);
                int let = -1;
                for (size_t i = 0; found >= 0 && i < m.lets.size(); ++i)
                    if (m.lets[i].first == found && m.lets[i].count == 1)
                        let = static_cast<int>(i);
                if (let < 0)
                    Fail(at + ".bakedValues", "no let that is a number named \"" + key + "\"");
                Expr e = Compile(v, names, at + ".bakedValues." + key);
                if (e.size() != m.lets[let].expr.size())
                    Fail(at + ".bakedValues." + key, "not the let's size");
                fine.bakedValues.emplace_back(let, std::move(e));
            }
        }
        if (const json::Value* n = given.get("normals"))
            fine.normals = n->type == json::Value::Bool ? n->b : n->n != 0;
    }

    void readDebug(const json::Value& debug) {
        if (debug.a.size() > 3)
            Fail(where + ": debug", "three lets at most (R, G, B)");
        for (size_t k = 0; k < debug.a.size(); ++k) {
            const std::string& name = debug.a[k].s;
            const int found = findLet(name);
            if (found < 0 || names.letSizes[found] != 1)
                Fail(where + ": debug", "no let that is a number named \"" + name + "\"");
            m.debug[k] = found;
        }
    }
};

Material::Impl Build(const json::Value& given) {
    const json::Value root = given.get("stages") ? detail::AsGeneratorsLetsLayers(given) : given;
    Material::Impl m = MaterialReader(root).read();
    const json::Value* own = given.get("params");
    for (size_t i = 0; i < m.params.size(); ++i)
        if (const bool ofStock = m.stock >= 0 && i >= size_t(m.stock) && i < size_t(m.stock) + 4; ofStock || (own && own->get(m.params[i].name)))
            m.ownParams.push_back(m.params[i]);
    return m;
}

} // namespace

Material Material::Parse(const std::string& text) {
    json::Value root;
    try {
        root = json::parse(text);
    } catch (const std::invalid_argument& e) {
        throw std::runtime_error(std::string("material: ") + e.what());
    }
    Material m;
    m.m_impl = std::make_shared<const Impl>(Build(root));
    return m;
}

Material Material::Load(const std::string& path) {
    std::ifstream in(path);
    if (!in)
        throw std::runtime_error(path + ": cannot be read");
    std::stringstream s;
    s << in.rdbuf();
    try {
        return Parse(s.str());
    } catch (const std::runtime_error& e) {
        throw std::runtime_error(path + ": " + e.what());
    }
}

Material Material::Of(std::shared_ptr<const Impl> impl) {
    Material out;
    out.m_impl = std::move(impl);
    return out;
}

const Material* Material::Builtin(const std::string& name) {
    // each parsed once, when first asked for
    static detail::Mutex mutex;
    static std::map<std::string, std::unique_ptr<const Material>> builtins;
    const detail::Locked lock(mutex);
    if (const auto it = builtins.find(name); it != builtins.end())
        return it->second.get();
    for (size_t i = 0; i < detail::kBuiltinMaterialCount; ++i)
        if (name == detail::kBuiltinMaterials[i].name)
            return builtins.emplace(name, std::make_unique<const Material>(Parse(detail::kBuiltinMaterials[i].json))).first->second.get();
    return nullptr;
}

std::vector<std::string> Material::Builtins() {
    std::vector<std::string> out;
    for (size_t i = 0; i < detail::kBuiltinMaterialCount; ++i)
        out.push_back(detail::kBuiltinMaterials[i].name);
    return out;
}

const std::string& Material::name() const { return m_impl->name; }
const std::vector<Material::Param>& Material::params() const { return m_impl->ownParams; }
float Material::reach() const {
    float r = 0;
    for (const Impl::Generator& g : m_impl->generators)
        if (g.type == detail::GeneratorType::Exposure)
            r = std::max(r, g.reach);
        else if (g.type == detail::GeneratorType::Flow)
            r = std::max(r, g.length);
    return r;
}

} // namespace patina
