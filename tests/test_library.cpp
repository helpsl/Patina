// The material library: every material, preset, film and growth bakes, and a growth or a film changes nothing it shouldn't.
#include "baked_part.hpp"

#include "json.hpp"
#include "material_impl.hpp"
#include <patina/growth.hpp>
#include <patina/stages.hpp>

#include <cstring>
#include <set>

using patina::json::Value;



namespace {

std::string Smart(const Value& block) { return patina::json::write(block); }
Value Block(const std::string& material, double texel = 0.002) {
    Value v = Value::object();
    v.set("material", material), v.set("texel", texel), v.set("normals", true);
    return v;
}
std::string Key(const std::string& smart, int mode = PATINA_SPLIT) {
    static const Part part;
    PatinaPartDesc d{};
    d.name = "part";
    d.mesh = {part.positions.data(), part.normals.data(), part.uvs.data(), uint32_t(part.positions.size() / 3),
              part.indices.data(), uint32_t(part.indices.size()), part.faces.data(), uint32_t(part.faces.size() / 2)};
    d.pose.rotation[0] = d.pose.rotation[4] = d.pose.rotation[8] = d.pose.scale = 1;
    d.smart = smart.c_str(), d.materialDir = "", d.mode = mode;
    char key[65] = "", error[400] = "";
    if (!patina_part_key(&d, key, error, sizeof error))
        return std::string("error: ") + error;
    return key;
}
// The mean of an image's channel, 0 to 255.
double Mean(const PatinaImage& i, int channel) {
    double sum = 0;
    for (size_t k = 0; k < size_t(i.width) * i.height; ++k)
        sum += i.rgba[4 * k + channel];
    return i.rgba ? sum / (double(i.width) * i.height) : -1;
}
bool Equal(const PatinaImage& a, const PatinaImage& b) {
    return a.width == b.width && a.height == b.height && a.rgba && b.rgba && std::equal(a.rgba, a.rgba + size_t(a.width) * a.height * 4, b.rgba);
}

} // namespace

int main() {
    Use("cpu");
    const Value catalogue = patina::json::parse(patina_catalogue());
    const Value *groups = catalogue.get("groups"), *extras = catalogue.get("materials"), *growths = catalogue.get("growths");
    if (!groups) {
        std::printf("Built without the library: skipped\n");
        return 77;
    }
    // Every built-in is in one group, and every name in the catalogue is one.
    std::set<std::string> builtins, grouped;
    for (uint32_t i = 0; i < patina_builtin_count(); ++i)
        builtins.insert(patina_builtin_name(i));
    for (const Value& g : groups->a)
        for (const Value& m : g.get("materials")->a)
            CHECK(grouped.insert(m.s).second);
    CHECK(grouped == builtins);

    // The presets: parameters the material has, of their sizes; each bakes, and is unlike the others.
    size_t presets = 0;
    for (const auto& [name, extra] : extras->o) {
        CHECK(builtins.contains(name));
        std::set<std::string> keys;
        for (const auto& [preset, p] : extra.get("presets")->o) {
            Value block = Block(name, 0.004);
            for (const auto& [param, v] : p.get("params")->o)
                block.set(param, v);
            const Baked b = Bake(Smart(block), "", PATINA_INTRINSIC);
            if (!b.baked) {
                std::fprintf(stderr, "%s, %s: %s\n", name.c_str(), preset.c_str(), b.error.c_str());
                ++g_failures;
            }
            CHECK(keys.insert(Key(Smart(block))).second);
            ++presets;
        }
    }

    // A film: in an image of its own, the roughness image's spare channels left white; worn off where hands rest; none elsewhere.
    size_t films = 0;
    for (const std::string& name : builtins) {
        PatinaFilmLook film;
        const std::string smart = Smart(Block(name));
        const bool has = patina_film_look(smart.c_str(), "", &film);
        const Baked b = Bake(smart, "", PATINA_POSED);
        CHECK(b.baked && (b.image(PATINA_FILM).rgba != nullptr) == has);
        if (!has)
            continue;
        ++films;
        CHECK(film.index > 1 && film.most > film.least);
        CHECK(Mean(b.image(PATINA_PBR), 0) == 255 && Mean(b.image(PATINA_PBR), 3) == 255);
        CHECK(Mean(b.image(PATINA_FILM), 0) > 2);
        Value without = Block(name);
        without.set("amount", 0);
        CHECK(Mean(Bake(Smart(without), "", PATINA_POSED).image(PATINA_FILM), 0) == 0);
    }
    CHECK(films == 7);
    CHECK(!Bake(R"({"material": {"layers": [{"film": 1}]}})", "", PATINA_POSED).baked);   // (no "film")

    // A film beside a runtime detail: each in channels of its own, and what a chip or a scratch leaves of the film told.
    const std::string chips = std::string("{\"material\": ") + kFilmChips + ", \"normals\": true, \"height\": true, \"texel\": 0.002";
    const Baked whole = Bake(chips + "}", "", PATINA_POSED), cut = Bake(chips + ", \"detail\": true}", "", PATINA_POSED);
    CHECK(whole.baked && cut.baked && cut.image(PATINA_FILM).rgba);
    PatinaDetailLook detail;
    CHECK(patina_detail_look((chips + ", \"detail\": true, \"least\": 50}").c_str(), "", &detail) && detail.layerCount == 1);
    CHECK(detail.film[0] == 0.2f && detail.filmThickness[0] == 60);
    if (whole.baked && cut.baked) {
        const PatinaImage pbr = cut.image(PATINA_PBR), without = whole.image(PATINA_PBR), film = cut.image(PATINA_FILM), filmed = whole.image(PATINA_FILM);
        size_t field = 0, spare = 0, more = 0, less = 0;
        for (size_t i = 0; i < size_t(pbr.width) * pbr.height; ++i) {
            field += pbr.rgba[4 * i] != 255, spare += without.rgba[4 * i] != 255 || pbr.rgba[4 * i + 3] != 255;
            more += film.rgba[4 * i] > filmed.rgba[4 * i], less += film.rgba[4 * i] < filmed.rgba[4 * i];
        }
        CHECK(field > 0 && spare == 0 && more > 0 && less == 0);   // (uncut: what is under the chips)
        // The heights: with the chips' (they stay), and what they are made of.
        const Heights high(cut, 0), same(whole, 0);
        CHECK(high.values && same.values && high.width == pbr.width && high.height == pbr.height);
        CHECK(high.least > -0.0004 && high.least < -0.00005 && high.most > 0.0002 && high.most < 0.0004);
        CHECK(high.values && *std::min_element(high.values, high.values + size_t(high.width) * high.height) == 0);
        CHECK(high.values && *std::max_element(high.values, high.values + size_t(high.width) * high.height) == 65535);
    }
    CHECK(patina_detail_look(R"({"material": "titanium_heat", "detail": true})", "", &detail) && detail.fine && detail.fineScratchFilm == 0.1f);
    CHECK(!Heights(Bake(R"({"material": "worn_paint", "normals": true, "texel": 0.004})", "", PATINA_POSED), 0).values);   // (not asked for)
    CHECK(!Bake(R"({"material": {"arrival": {"most": 0.01}, "fine": {}, "layers": [{"arrival": 1}]}})", "", PATINA_POSED).baked);

    // Growths: none where nothing lets them, and then the material's own bytes; some where the catalogue's sample does.
    const std::string plain = Smart(Block("worn_paint"));
    const Baked bare = Bake(plain, "", PATINA_POSED);
    const std::string key = Key(plain);
    for (const auto& [name, extra] : growths->o) {
        Value block = Block("worn_paint"), list = Value::array();
        list.push(name);
        block.set("growths", list);
        const Baked none = Bake(Smart(block), "", PATINA_POSED);
        if (!none.baked)
            std::fprintf(stderr, "%s: %s\n", name.c_str(), none.error.c_str());
        CHECK(none.baked);
        for (const int kind : {PATINA_ALBEDO, PATINA_NORMAL})
            if (none.baked && !Equal(bare.image(kind), none.image(kind)))
                std::fprintf(stderr, "%s grows with no conditions (image %d)\n", name.c_str(), kind), ++g_failures;
        block.set("conditions", *extra.get("sample"));
        const Baked some = Bake(Smart(block), "", PATINA_POSED);
        CHECK(some.baked && !Equal(bare.image(PATINA_ALBEDO), some.image(PATINA_ALBEDO)));
        CHECK(Key(Smart(block)) != key);

        // By itself: when it arrives, how thick; its amount no part of the part's own bake.
        for (const auto& [preset, p] : extra.get("presets")->o) {
            Value alone = Block("worn_paint"), growth = Value::object();
            growth.set("growth", name);
            for (const auto& [param, v] : p.get("params")->o)
                growth.set(param, v);
            alone.set("growth", growth), alone.set("conditions", *extra.get("sample"));
            PatinaGrowthLook look{};
            CHECK(patina_growth_look(Smart(alone).c_str(), "", &look) && look.amount > 0.05 && look.amount <= 1 && look.soft > 0 && look.thickest > 0);
            const Baked by = Bake(Smart(alone), "", PATINA_POSED);
            if (!by.baked)
                std::fprintf(stderr, "%s, %s: %s\n", name.c_str(), preset.c_str(), by.error.c_str());
            CHECK(by.baked);
            const PatinaImage map = by.image(PATINA_GROWTH);
            CHECK(map.rgba && Mean(map, 0) > 1 && Mean(map, 0) < 250 && Mean(map, 1) > 0);
            std::printf("%-10s %-16s amount %.2f, arrives at %.0f of 255, thickness %.0f of 255\n", name.c_str(), preset.c_str(), look.amount, Mean(map, 0), Mean(map, 1));
        }
        // Over a solid, over a film (which it covers), and two at once.
        for (const char* under : {"granite", "nacre_pearl", "fabric"}) {
            Value on = Block(under, 0.004), two = Value::array();
            two.push(name), two.push("dust");
            on.set("growths", two), on.set("conditions", *extra.get("sample"));
            for (const int mode : {PATINA_POSED, PATINA_INTRINSIC, PATINA_SPLIT})
                CHECK(Bake(Smart(on), "", mode).baked);
        }
        char error[400] = "";
        char* stages = patina_material_stages(Smart(block).c_str(), "", error, sizeof error);
        CHECK(stages && std::strstr(stages, "growth1_amount"));
        patina_free(stages);
    }
    // Spots: frost only where one end is cold. Conditions nothing reads change no key.
    {
        Value block = Block("bare_metal"), growth = Value::object();
        growth.set("growth", "frost"), growth.set("amount", 1), block.set("growth", growth);
        block.set("conditions", patina::json::parse(R"({"humidity": 0.9, "airTemperature": 5, "surfaceTemperature": 5, "spots": [{"at": [0, 0.06, 0.03], "radius": 0.08, "surfaceTemperature": -20}]})"));
        const PatinaImage map = Bake(Smart(block), "", PATINA_INTRINSIC).image(PATINA_GROWTH);
        CHECK(map.width);
    }
    {
        Value a = Block("worn_paint"), list = Value::array();
        list.push("dust"), a.set("growths", list);
        Value b = a;
        a.set("conditions", patina::json::parse(R"({"days": 100})")), b.set("conditions", patina::json::parse(R"({"days": 100, "light": 1})"));
        CHECK(Key(Smart(a)) == Key(Smart(b)));
    }
    const auto error = [](const char* smart) { return Bake(smart, "", PATINA_POSED).error; };
    CHECK(error(R"({"growths": ["no_such"]})").size());
    CHECK(error(R"({"growths": [{"growth": "frost", "nedle": 1}]})").find("nedle") != std::string::npos);
    CHECK(error(R"({"growths": ["frost"], "conditions": {"humidity": 80}})").find("humidity") != std::string::npos);

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("%zu materials, %zu presets, %zu films, %zu growths\n", builtins.size(), presets, films, growths->o.size());
    return 0;
}
