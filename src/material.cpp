#include "material_impl.hpp"

#include "json.hpp"
#include "surface.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>

namespace patina {

namespace {

using detail::Expr;
using detail::ExprNames;

[[noreturn]] void Fail(const std::string& where, const std::string& what) {
    throw std::runtime_error(where + ": " + what);
}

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

Material::Impl Build(const json::Value& root) {
    Material::Impl m;
    if (root.type != json::Value::Object)
        Fail("material", "an object expected");
    OnlyKeys(root, {"name", "description", "params", "generators", "let", "layers", "mask", "debug", "detail", "fine", "samples", "stock"}, "material");
    if (const json::Value* name = root.get("name"); name && name->type == json::Value::String)
        m.name = name->s;
    const std::string where = m.name.empty() ? "material" : m.name;

    ExprNames names;
    if (const json::Value* params = root.get("params")) {
        for (const auto& [key, v] : params->o) {
            Material::Param p{key, {}};
            detail::Val val{};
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
            val.n = static_cast<uint8_t>(p.value.size());
            for (size_t k = 0; k < p.value.size(); ++k)
                val.v[k] = p.value[k];
            names.params.push_back(key);
            names.paramSizes.push_back(val.n);
            m.params.push_back(std::move(p));
            m.defaults.push_back(val);
        }
    }
    for (const char* map : detail::kSurfaceMaps)
        names.maps.push_back(map);

    if (const json::Value* s = root.get("samples")) {
        if (s->type != json::Value::Number || !(s->n == 1 || s->n == 2 || s->n == 3 || s->n == 4))
            Fail(where + ": samples", "1, 2, 3 or 4 expected");
        m.samples = static_cast<int>(s->n);
    }
    if (const json::Value* stock = root.get("stock")) {
        if (stock->type != json::Value::Object)
            Fail(where + ": stock", "an object expected");
        OnlyKeys(*stock, {"description", "at", "axis", "along", "scale"}, where + ": stock");
        m.stock = static_cast<int>(m.params.size());
        names.stock = true;
        const std::pair<const char*, std::vector<double>> frame[] = {
            {"at", {0, 0, 0}}, {"axis", {0, 0, 1}}, {"along", {1, 0, 0}}, {"scale", {1}}};
        for (const auto& [key, standard] : frame) {
            std::string param = std::string("stock") + key;
            param[5] = static_cast<char>(std::toupper(static_cast<unsigned char>(param[5])));
            Material::Param p{param, standard};
            if (const json::Value* v = stock->get(key)) {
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
            detail::Val val{};
            val.n = static_cast<uint8_t>(p.value.size());
            for (size_t k = 0; k < p.value.size(); ++k)
                val.v[k] = p.value[k];
            names.params.push_back(param);
            names.paramSizes.push_back(val.n);
            m.defaults.push_back(val);
            m.params.push_back(std::move(p));
        }
    }

    if (const json::Value* generators = root.get("generators")) {
        for (size_t i = 0; i < generators->a.size(); ++i) {
            const json::Value& g = generators->a[i];
            const std::string at = where + ": generators[" + std::to_string(i) + "]";
            const json::Value* type = g.get("type");
            const json::Value* name = g.get("name");
            static const char* const kTypes[] = {"scratches", "exposure", "facing", "flow", "flecks", "blur"};
            if (!type || std::none_of(std::begin(kTypes), std::end(kTypes), [&](const char* t) { return type->s == t; }))
                Fail(at, "a type expected: \"scratches\", \"exposure\", \"facing\", \"flow\", \"flecks\" or \"blur\"");
            if (!name || name->type != json::Value::String || name->s.empty())
                Fail(at, "a name expected (the map it draws)");
            Material::Impl::Generator gen;
            gen.type = type->s;
            gen.name = name->s;
            auto number = [&](const char* key, double& out, double lo, double hi) {
                if (const json::Value* v = g.get(key)) {
                    if (v->type != json::Value::Number || v->n < lo || v->n > hi)
                        Fail(at + "." + key, "a number from " + json::number(lo) + " to " + json::number(hi) + " expected");
                    out = v->n;
                }
            };
            // A per-texel expression (a number), 1 if absent and `optional`.
            auto perTexel = [&](const char* key, bool optional) {
                const json::Value* v = g.get(key);
                if (!v && !optional)
                    Fail(at, std::string("a ") + key + " expected");
                const json::Value one(1.0);
                Expr e = Compile(v ? *v : one, names, at + "." + key);
                if (e.size() != 1)
                    Fail(at + "." + key, "a number expected");
                return e;
            };
            // The weather's up, rain or sun, or a vector; with `normal`, also "normal".
            auto direction = [&](bool normal) {
                const json::Value* d = g.get("direction");
                if (!d)
                    Fail(at, "a direction expected");
                if (d->type == json::Value::String &&
                    (d->s == "up" || d->s == "rain" || d->s == "sun" || (d->s == "normal" && normal)))
                    gen.direction = d->s;
                else if (d->type == json::Value::Array && d->a.size() == 3 && d->a[0].type == json::Value::Number &&
                         d->a[1].type == json::Value::Number && d->a[2].type == json::Value::Number) {
                    gen.direction = "vector";
                    gen.vector = {d->a[0].n, d->a[1].n, d->a[2].n};
                    if (const json::Value* f = g.get("frame")) {
                        if (f->type != json::Value::String || (f->s != "body" && f->s != "part"))
                            Fail(at + ".frame", "\"body\" or \"part\" expected");
                        gen.partFrame = f->s == "part";
                    }
                } else
                    Fail(at + ".direction", normal ? "\"up\", \"rain\", \"sun\", \"normal\" or [x, y, z] expected"
                                                   : "\"up\", \"rain\", \"sun\" or [x, y, z] expected");
                if (g.get("frame") && gen.direction != "vector")
                    Fail(at + ".frame", "only with a [x, y, z] direction");
            };
            if (gen.type == "scratches" || gen.type == "flecks") {
                if (gen.type == "scratches")
                    OnlyKeys(g, {"type", "name", "description", "amount", "density"}, at);
                else
                    OnlyKeys(g, {"type", "name", "description", "amount", "density", "size", "smear", "direction", "frame"}, at);
                ExprNames once = names;
                once.texel = false;
                const json::Value one(1.0);
                const json::Value* amount = g.get("amount");
                gen.amount = Compile(amount ? *amount : one, once, at + ".amount");
                if (gen.amount.size() != 1)
                    Fail(at + ".amount", "a number expected");
                gen.density = perTexel("density", true);
                if (gen.type == "flecks") {
                    if (const json::Value* size = g.get("size")) {
                        if (size->type != json::Value::Array || size->a.size() != 2 ||
                            size->a[0].type != json::Value::Number || size->a[1].type != json::Value::Number ||
                            !(size->a[0].n > 0) || size->a[1].n < size->a[0].n || size->a[1].n > 0.1)
                            Fail(at + ".size", "[smallest, largest] metres across expected");
                        gen.sizeMin = size->a[0].n;
                        gen.sizeMax = size->a[1].n;
                    }
                    number("smear", gen.smear, 0, 4);
                    if (gen.smear > 0)
                        direction(false);
                    else if (g.get("direction"))
                        Fail(at + ".direction", "only with a smear");
                }
            } else if (gen.type == "flow") {
                OnlyKeys(g, {"type", "name", "description", "source", "seeds", "length", "width", "meander", "spread",
                             "direction", "frame"},
                         at);
                if (g.get("direction"))
                    direction(false); // the way the drops run; default down
                gen.density = perTexel("source", true);
                number("seeds", gen.seeds, 0, 1000);
                number("length", gen.length, 0.001, 10);
                number("width", gen.width, 0, 0.1);
                number("meander", gen.meander, 0, 2);
                number("spread", gen.spread, 0, 0.1);
            } else if (gen.type == "blur") {
                OnlyKeys(g, {"type", "name", "description", "source", "radius"}, at);
                gen.density = perTexel("source", false);
                number("radius", gen.radius, 0, 0.05);
            } else {
                if (gen.type == "exposure")
                    OnlyKeys(g, {"type", "name", "description", "direction", "frame", "cone", "reach", "rays"}, at);
                else
                    OnlyKeys(g, {"type", "name", "description", "direction", "frame", "side"}, at);
                direction(gen.type == "exposure");
                if (const json::Value* side = g.get("side")) {
                    if (side->type != json::Value::Bool)
                        Fail(at + ".side", "true or false expected");
                    gen.side = side->b;
                }
                double rays = gen.rays;
                number("cone", gen.cone, 0, 90);
                number("reach", gen.reach, 0.001, 100);
                number("rays", rays, 1, 1024);
                gen.rays = static_cast<int>(rays);
            }
            names.maps.push_back(gen.name);
            if (gen.type == "flow")
                names.maps.push_back(gen.name + "Deposit"); // the bake adds it next
            m.generators.push_back(std::move(gen));
        }
    }

    if (const json::Value* lets = root.get("let")) {
        for (const auto& [key, v] : lets->o) {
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

    if (const json::Value* layers = root.get("layers")) {
        const char* channels[] = {"albedo", "roughness", "metalness", "height"};
        const int sizes[] = {3, 1, 1, 1};
        for (size_t i = 0; i < layers->a.size(); ++i) {
            const json::Value& l = layers->a[i];
            Material::Impl::Layer layer;
            if (const json::Value* name = l.get("name"))
                layer.name = name->s;
            const std::string at = where + ": " + (layer.name.empty() ? "layers[" + std::to_string(i) + "]" : layer.name);
            OnlyKeys(l, {"name", "description", "albedo", "roughness", "metalness", "height"}, at);
            for (int c = 0; c < Material::Impl::kChannels; ++c) {
                const json::Value* v = l.get(channels[c]);
                if (!v)
                    continue;
                ExprNames here = names;
                here.belowSize = sizes[c];
                Material::Impl::Op op;
                op.channel = static_cast<Material::Impl::Channel>(c);
                const std::string ch = at + "." + channels[c];
                if (v->type == json::Value::Object) {
                    OnlyKeys(*v, {"to", "mask"}, ch);
                    const json::Value* to = v->get("to");
                    const json::Value* mask = v->get("mask");
                    if (!to || !mask)
                        Fail(ch, "\"to\" and \"mask\" expected");
                    op.to = Compile(*to, here, ch + ".to");
                    op.mask = Compile(*mask, here, ch + ".mask");
                    op.blend = true;
                    if (op.mask.size() != 1)
                        Fail(ch + ".mask", "a number expected");
                } else {
                    op.to = Compile(*v, here, ch);
                }
                if (op.to.size() != 1 && op.to.size() != sizes[c])
                    Fail(ch, sizes[c] == 3 ? "a colour or a number expected" : "a number expected");
                m.hasHeight = m.hasHeight || c == Material::Impl::Height;
                layer.ops.push_back(std::move(op));
            }
            m.layers.push_back(std::move(layer));
        }
    }

    if (const json::Value* k = root.get("mask")) {
        const std::string at = where + ": mask";
        OnlyKeys(*k, {"description", "layer", "placement", "noise", "noiseMax", "albedo", "roughness", "metalness", "weight"}, at);
        Material::Impl::Mask& mk = m.mask;
        auto str = [&](const char* key) {
            const json::Value* v = k->get(key);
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
        if (const json::Value* v = k->get("noiseMax"); v && v->type == json::Value::Number && v->n > 0)
            mk.noiseMax = v->n;
        else
            Fail(at + ".noiseMax", "a number above 0 expected (the noise let's largest value)");
        for (const Material::Impl::Layer& l : m.layers)
            if (l.name == layerName)
                Fail(at + ".layer", "a new layer's name expected (the mask adds it, last)");
        ExprNames once = names;
        once.texel = false;
        const char* channels[] = {"albedo", "roughness", "metalness"};
        const int sizes[] = {3, 1, 1};
        Expr* targets[] = {&mk.albedo, &mk.roughness, &mk.metalness};
        const json::Value* weight = k->get("weight");
        if (!weight || weight->type != json::Value::Array || weight->a.size() != 3)
            Fail(at + ".weight", "three expected: the albedo's, the roughness's and the metalness's");
        Material::Impl::Layer layer;
        layer.name = layerName;
        for (int c = 0; c < 3; ++c) {
            const json::Value* v = k->get(channels[c]);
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
            op.mask = Compile(json::Value("clamp01((" + mk.weight[c].text() + ") * " + placement + " * " + noise + ")"),
                              here, at + ".weight");
            op.blend = true;
            layer.ops.push_back(std::move(op));
        }
        mk.layer = static_cast<int>(m.layers.size());
        m.layers.push_back(std::move(layer));
        mk.on = true;
    }

    if (const json::Value* d = root.get("detail")) {
        const std::string at = where + ": detail";
        OnlyKeys(*d, {"description", "noise", "layers"}, at);
        const json::Value* noise = d->get("noise");
        const json::Value* layers = d->get("layers");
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
        ExprNames once = names;
        once.texel = false;
        for (const json::Value& l : layers->a) {
            OnlyKeys(l, {"layer", "field", "others", "at", "albedo", "roughness", "metalness"}, at + ".layers");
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
            dl.others = need("others", names, 1);
            if (const json::Value* a = l.get("at"); a && a->type == json::Value::Number)
                dl.at = a->n;
            else
                Fail(here + ".at", "a number expected");
            dl.albedo = need("albedo", once, 3);
            dl.roughness = need("roughness", once, 1);
            dl.metalness = need("metalness", once, 1);
            m.detailLayers.push_back(std::move(dl));
        }
    }

    if (const json::Value* f = root.get("fine")) {
        const std::string at = where + ": fine";
        if (!m.detailLayers.empty())
            Fail(at, "a material has chip layers (\"detail\") or a fine detail, not both");
        OnlyKeys(*f, {"description", "brush", "grain", "scratches", "roughness", "albedo", "scratch", "anisotropy", "standIns", "normals"}, at);
        Material::Impl::Fine& fine = m.fine;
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
        ExprNames once = names;
        once.texel = false;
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
        if (const json::Value* b = f->get("brush")) {
            OnlyKeys(*b, {"frequency", "octaves", "stretch"}, at + ".brush");
            fine.brushFrequency = number(*b, "frequency", at + ".brush", true);
            fine.brushOctaves = std::max(1, static_cast<int>(number(*b, "octaves", at + ".brush", true)));
            if (b->get("stretch"))
                fine.brushStretch = number(*b, "stretch", at + ".brush", true);
        }
        if (const json::Value* g = f->get("grain")) {
            OnlyKeys(*g, {"frequency", "octaves"}, at + ".grain");
            fine.grainFrequency = number(*g, "frequency", at + ".grain", true);
            fine.grainOctaves = std::max(1, static_cast<int>(number(*g, "octaves", at + ".grain", true)));
        }
        if (const json::Value* s = f->get("scratches")) {
            OnlyKeys(*s, {"count", "length", "width"}, at + ".scratches");
            fine.scratchCount = std::max(0, static_cast<int>(number(*s, "count", at + ".scratches", true)));
            range(*s, "length", at + ".scratches", fine.scratchLength);
            range(*s, "width", at + ".scratches", fine.scratchWidth);
        }
        const json::Value *r = f->get("roughness"), *a = f->get("albedo"), *sc = f->get("scratch");
        if (r)
            OnlyKeys(*r, {"brush", "grain"}, at + ".roughness");
        if (a)
            OnlyKeys(*a, {"brush", "grain"}, at + ".albedo");
        if (sc)
            OnlyKeys(*sc, {"amount", "albedo", "add", "roughness", "strength"}, at + ".scratch");
        fine.roughBrush = expr(r, "brush", at + ".roughness", once, 0);
        fine.roughGrain = expr(r, "grain", at + ".roughness", once, 0);
        fine.albedoBrush = expr(a, "brush", at + ".albedo", once, 0);
        fine.albedoGrain = expr(a, "grain", at + ".albedo", once, 0);
        fine.scratchAlbedo = expr(sc, "albedo", at + ".scratch", once, 1);
        fine.scratchAdd = expr(sc, "add", at + ".scratch", once, 0);
        fine.scratchRough = expr(sc, "roughness", at + ".scratch", once, 1);
        fine.scratchStrength = expr(sc, "strength", at + ".scratch", once, 1);
        fine.amount = expr(sc, "amount", at + ".scratch", names, 0);
        fine.anisotropy = expr(f, "anisotropy", at, once, 0);
        if (const json::Value* s = f->get("standIns")) {
            for (const auto& [key, v] : s->o) {
                int found = -1;
                for (size_t i = 0; i < names.lets.size(); ++i)
                    if (names.lets[i] == key)
                        found = static_cast<int>(i);
                int let = -1;
                for (size_t i = 0; found >= 0 && i < m.lets.size(); ++i)
                    if (m.lets[i].first == found && m.lets[i].count == 1)
                        let = static_cast<int>(i);
                if (let < 0)
                    Fail(at + ".standIns", "no let that is a number named \"" + key + "\"");
                Expr e = Compile(v, names, at + ".standIns." + key);
                if (e.size() != m.lets[let].expr.size())
                    Fail(at + ".standIns." + key, "not the let's size");
                fine.standIns.emplace_back(let, std::move(e));
            }
        }
        if (const json::Value* n = f->get("normals"))
            fine.normals = n->type == json::Value::Bool ? n->b : n->n != 0;
    }

    if (const json::Value* debug = root.get("debug")) {
        if (debug->a.size() > 3)
            Fail(where + ": debug", "three lets at most (R, G, B)");
        for (size_t k = 0; k < debug->a.size(); ++k) {
            const std::string& name = debug->a[k].s;
            int found = -1;
            for (size_t i = 0; i < names.lets.size(); ++i)
                if (names.lets[i] == name)
                    found = static_cast<int>(i);
            if (found < 0 || names.letSizes[found] != 1)
                Fail(where + ": debug", "no let that is a number named \"" + name + "\"");
            m.debug[k] = found;
        }
    }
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

const Material* Material::Builtin(const std::string& name) {
    // parsed once, on first use
    static const std::map<std::string, Material> builtins = [] {
        std::map<std::string, Material> out;
        for (size_t i = 0; i < detail::kBuiltinMaterialCount; ++i)
            out.emplace(detail::kBuiltinMaterials[i].name, Parse(detail::kBuiltinMaterials[i].json));
        return out;
    }();
    const auto it = builtins.find(name);
    return it == builtins.end() ? nullptr : &it->second;
}

std::vector<std::string> Material::Builtins() {
    std::vector<std::string> out;
    for (size_t i = 0; i < detail::kBuiltinMaterialCount; ++i)
        out.push_back(detail::kBuiltinMaterials[i].name);
    return out;
}

const std::string& Material::name() const { return m_impl->name; }
const std::vector<Material::Param>& Material::params() const { return m_impl->params; }
double Material::reach() const {
    double r = 0;
    for (const Impl::Generator& g : m_impl->generators)
        if (g.type == "exposure")
            r = std::max(r, g.reach);
        else if (g.type == "flow")
            r = std::max(r, g.length);
    return r;
}

} // namespace patina
