// The material library: every material, preset, film and growth bakes, and a growth or a film changes nothing it shouldn't.
#include "baked_part.hpp"

#include "json.hpp"
#include "material_impl.hpp"
#include <patina/growth.hpp>
#include <patina/stages.hpp>

#include <cmath>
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

// A material made of sub-flows keeps its runtime detail, which can read what they make; one that something grows on doesn't.
void TestDetailOverSubflows() {
    const auto block = [](const std::string& stages, const std::string& detail, const std::string& more) {
        return R"j({"texel": 0.002, "material": {"name": "worn", "stages": [{"type": "edge_wear", "name": "wear"},
            {"type": "value", "name": "rough", "expression": "0.2 * fbm(300, 2, 3)"},
            {"type": "layer", "name": "paint", "albedo": 0.2, "roughness": "0.6 + rough"},
            {"type": "layer", "name": "metal", "albedo": {"to": 0.7, "mask": "smooth(0.4, 0.5, wear)"}, "metalness": {"to": 1, "mask": "smooth(0.4, 0.5, wear)"}})j" +
               stages + "], " + detail + "}" + more + "}";
    };
    const std::string chips = R"("detail": {"noise": [{"frequency": 700, "octaves": 2, "amount": 0.1}],
        "layers": [{"layer": "metal", "field": "wear", "bakedMask": "0.5 * wear_edge", "at": 0.45, "albedo": 0.7, "roughness": 0.4, "metalness": 1}]})";
    const std::string scratched = R"j("fineDetail": {"scratches": {"count": 20, "length": [0.003, 0.03], "width": [0.0001, 0.0002]},
        "scratch": {"amount": "clamp01(wear)"}, "bakedValues": {"rough": "0.5 * wear"}})j";
    const std::string moss = R"(, {"type": "moss", "name": "moss"})", on = ", \"detail\": true";
    PatinaDetailLook look;
    for (const std::string& detail : {chips, scratched}) {
        const Baked whole = Bake(block("", detail, ""), "", PATINA_POSED), cut = Bake(block("", detail, on), "", PATINA_POSED);
        CHECK(whole.baked && cut.baked && Key(block("", detail, "")) != Key(block("", detail, on)));
        CHECK(patina_detail_look(block("", detail, on).c_str(), "", &look) == 1);
        if (whole.baked && cut.baked) {
            const PatinaImage before = whole.image(PATINA_PBR), after = cut.image(PATINA_PBR);
            size_t field = 0, none = 0;
            for (size_t i = 0; i < size_t(after.width) * after.height; ++i)
                field += after.rgba[4 * i] != 255, none += before.rgba[4 * i] == 255;
            CHECK(field > 0 && none == size_t(before.width) * before.height);
        }
        CHECK(Key(block(moss, detail, on)).size() == 64 && Key(block(moss, detail, on)) == Key(block(moss, detail, "")));
        CHECK(patina_detail_look(block(moss, detail, on).c_str(), "", &look) == 0);
    }
}

// Scratched glass with the scratches left to the renderer: it is told what they do to the light, the bake has none of them.
void TestFineScratchesOnGlass() {
    const std::string scratchedOnly = R"({"material": "used_glass", "texel": 0.002, "transmission": true, "scratches": 1, "wipes": 0, "grease": 0, "grime": 0, "dust": 0)";
    PatinaDetailLook look;
    CHECK(patina_detail_look((scratchedOnly + R"(, "detail": true})").c_str(), "", &look) == 1);
    CHECK(look.fine && look.fineScratches[0] > 0 && look.fineScratchTransmission == 0.85f && look.fineScratchHaze == 1);
    const Baked whole = Bake(scratchedOnly + "}", "", PATINA_POSED), cut = Bake(scratchedOnly + R"(, "detail": true})", "", PATINA_POSED);
    CHECK(whole.baked && cut.baked);
    if (whole.baked && cut.baked) {
        const auto scattered = [](const PatinaImage& light) {
            size_t sum = 0;
            for (size_t i = 0; i < size_t(light.width) * light.height; ++i)
                sum += light.rgba[4 * i + 1];
            return sum;
        };
        CHECK(scattered(whole.image(PATINA_TRANSMISSION)) > 0 && scattered(cut.image(PATINA_TRANSMISSION)) == 0);
    }
    // (a metal's scratches leave the light as it is)
    CHECK(patina_detail_look(R"({"material": "bare_metal", "detail": true})", "", &look) && look.fineScratchTransmission == 1 && look.fineScratchHaze == 0);
}

PatinaBaked* BakeTile(const PatinaTileDesc& tile, char* error = nullptr, uint32_t errorSize = 0) { return patina_bake_repeating(&tile, error, errorSize); }
int TileKey(const PatinaTileDesc& tile, char* key, char* error = nullptr, uint32_t errorSize = 0) { return patina_repeating_key(&tile, key, error, errorSize); }

} // namespace

// A host's images: in the pixels where the material puts them, and in the key; one not named changes neither.
void TestInputImages() {
    const std::string smart = R"j({"material": {"name": "sign", "images": {"sign": {}}, "layers": [{"albedo": "vec(0.5, 0.5, 0.5)", "roughness": 1, "metalness": 0},
        {"albedo": {"to": "image(sign, position.x, position.z, 0.1)", "mask": "imageCover(sign, position.x, position.z, 0.1)"}}]}})j";
    // (its top left red, its top right green, its lower half blue)
    const uint8_t R[] = {255, 0, 0, 255}, G[] = {0, 255, 0, 255}, B[] = {0, 0, 255, 255};
    std::vector<uint8_t> pixels;
    for (int i = 0; i < 64; ++i)
        pixels.insert(pixels.end(), i >= 32 ? B : i % 8 < 4 ? R : G, (i >= 32 ? B : i % 8 < 4 ? R : G) + 4);
    const float positions[] = {-0.1f, 0, -0.1f, 0.1f, 0, -0.1f, 0.1f, 0, 0.1f, -0.1f, 0, 0.1f};
    const float normals[] = {0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0}, uvs[] = {0, 0, 0.2f, 0, 0.2f, 0.2f, 0, 0.2f};
    const uint32_t indices[] = {0, 2, 1, 0, 3, 2}, faces[] = {0, 6};
    const auto partWith = [&](const PatinaInputImage* images, uint32_t count) {
        PatinaPartDesc d{};
        d.name = "sign";
        d.mesh = {positions, normals, uvs, 4, indices, 6, faces, 1};
        d.pose.rotation[0] = d.pose.rotation[4] = d.pose.rotation[8] = d.pose.scale = 1;
        d.smart = smart.c_str();
        d.images = images, d.imageCount = count;
        return d;
    };
    const auto keyOf = [](const PatinaPartDesc& d) {
        char key[65] = "", error[256] = "";
        return patina_part_key(&d, key, error, sizeof error) ? std::string(key) : std::string(error);
    };
    const PatinaInputImage sign[] = {{"sign", {8, 8, pixels.data()}}, {"other", {8, 8, pixels.data()}}};
    const PatinaPartDesc with = partWith(sign, 1), without = partWith(nullptr, 0);
    char error[256] = "";
    PatinaBaked* baked = patina_bake_part(&with, error, sizeof error);
    PatinaBaked* bare = patina_bake_part(&without, error, sizeof error);
    CHECK(baked && bare);
    if (baked && bare) {
        // The texel over a point of the plate: by its corners' uvs, x and z running evenly between them.
        const auto at = [&](const PatinaBaked* b, float x, float z) {
            const float* uv = patina_baked_uvs(b);
            const float s = (x + 0.1f) / 0.2f, t = (z + 0.1f) / 0.2f;
            const PatinaImage image = patina_baked_image(b, PATINA_ALBEDO);
            const float u = uv[0] + s * (uv[2] - uv[0]) + t * (uv[6] - uv[0]), v = uv[1] + s * (uv[3] - uv[1]) + t * (uv[7] - uv[1]);
            const uint8_t* p = image.rgba + 4 * (size_t(v * image.height) * image.width + size_t(u * image.width));
            return std::array<int, 3>{p[0], p[1], p[2]};
        };
        const std::array<int, 3> red{255, 0, 0}, green{0, 255, 0}, blue{0, 0, 255}, bareGrey = at(bare, 0, 0);
        CHECK(at(baked, -0.025f, 0.025f) == red && at(baked, 0.025f, 0.025f) == green && at(baked, 0, -0.025f) == blue);
        CHECK(at(baked, 0.08f, 0.08f) == bareGrey && at(baked, 0, -0.08f) == bareGrey && bareGrey[0] > 180);
    }
    patina_baked_free(baked), patina_baked_free(bare);
    const std::string key = keyOf(with);
    CHECK(key.size() == 64 && key != keyOf(without) && key == keyOf(partWith(sign, 2)));
    pixels[0] = 254;
    CHECK(key != keyOf(with));
    const PatinaInputImage none[] = {{"sign", {0, 8, pixels.data()}}};
    CHECK(keyOf(partWith(none, 1)).find("pixels") != std::string::npos);
    for (const char* wrong : {R"j({"material": {"layers": [{"albedo": "image(sign, 0, 0, 1)"}]}})j", R"j({"material": {"images": {"a b": {}}, "layers": []}})j"}) {
        PatinaPartDesc d = partWith(nullptr, 0);
        d.smart = wrong;
        CHECK(keyOf(d).find("images") != std::string::npos);
    }
}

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

    // The light let through: none through what is painted, all through clean glass; grime stops it, dust and frost scatter it; and
    // nothing else changes for being asked.
    {
        struct Light {
            double straight = 0, scattered = 0;
        };
        const auto lightOf = [](const std::string& material, bool asked = true) {
            const Baked b = Bake(R"({"texel": 0.003, "transmission": )" + std::string(asked ? "true, " : "false, ") + material + "}", "", PATINA_POSED);
            CHECK(b.baked);
            Light mean;
            const PatinaImage image = b.image(PATINA_TRANSMISSION);
            CHECK(!image.rgba == !asked);
            const size_t n = size_t(image.width) * image.height;
            for (size_t i = 0; image.rgba && i < n; ++i)
                mean.straight += image.rgba[4 * i] / 255.0 / n, mean.scattered += image.rgba[4 * i + 1] / 255.0 / n;
            return mean;
        };
        const std::string glass = R"("material": "used_glass", "scratches": 0, "wipes": 0, "grease": 0, "grime": 0, "dust": 0)";
        const auto with = [&](const std::string& effect) { return lightOf(std::string(glass).replace(glass.find("\"" + effect + "\": 0"), effect.size() + 5, "\"" + effect + "\": 1")); };
        const Light clean = lightOf(glass), grime = with("grime"), dust = with("dust"), scratched = with("scratches"), wiped = with("wipes"), greasy = with("grease");
        CHECK(clean.straight > 0.99999 && clean.scattered == 0);
        CHECK(grime.straight < 0.98 && 1 - grime.straight - grime.scattered > 2 * grime.scattered);
        CHECK(dust.straight < 0.9 && dust.scattered > 0.03);
        for (const Light& l : {scratched, wiped, greasy})
            CHECK(l.straight < 0.999 && l.scattered > 1 - l.straight - l.scattered);
        const Light paint = lightOf(R"("material": "worn_paint")"), film = lightOf(R"("material": "titanium_heat")");
        CHECK(paint.straight == 0 && paint.scattered == 0 && film.straight == 0);
        const Light frosted = lightOf(glass + R"(, "growths": [{"growth": "frost", "amount": 1}], "conditions": {"surfaceTemperature": -10})");
        const Light mossy = lightOf(glass + R"(, "growths": [{"growth": "moss", "amount": 1}], "conditions": {"wetness": 1, "days": 1000})");
        CHECK(frosted.scattered > 0.2 && frosted.straight < 0.7 && mossy.straight < 1 && mossy.scattered < 0.01);
        lightOf(glass, false);
        const Baked asked = Bake(R"({"material": "titanium_heat", "texel": 0.003, "transmission": true})", "", PATINA_SPLIT), not_ = Bake(R"({"material": "titanium_heat", "texel": 0.003})", "", PATINA_SPLIT);
        for (int kind = PATINA_ALBEDO; kind <= PATINA_VARIANT_FILM; ++kind) {
            const PatinaImage a = asked.image(kind), b = not_.image(kind);
            CHECK(a.width == b.width && !a.rgba == !b.rgba && (!a.rgba || std::equal(a.rgba, a.rgba + 4 * size_t(a.width) * a.height, b.rgba)));
        }
    }

    // Frost: crystals that come one after another and stand up unevenly, on a flat face too; where hands rest if it is told to.
    {
        const auto frost = [](const std::string& settings) {
            return Bake(R"({"material": "bare_metal", "texel": 0.002, "growth": {"growth": "frost")" + settings + R"(}, "conditions": {"surfaceTemperature": -20, "airTemperature": 5, "humidity": 0.8}})", "", PATINA_POSED);
        };
        const Baked usual = frost(""), handled = frost(R"(, "touched": 0)");
        CHECK(usual.baked && handled.baked);
        const PatinaImage image = usual.image(PATINA_GROWTH);
        const size_t n = size_t(image.width) * image.height;
        for (int channel = 0; channel < 2; ++channel) {
            std::vector<uint8_t> sorted(n);
            for (size_t i = 0; i < n; ++i)
                sorted[i] = image.rgba[4 * i + channel];
            std::ranges::sort(sorted);
            CHECK(sorted[n * 9 / 10] - sorted[n / 10] > 30);
        }
        CHECK(Mean(handled.image(PATINA_GROWTH), 0) < Mean(image, 0));
    }

    // Limescale where a spot wets it: a spot that faces up leaves what faces down as it was. An even outline, so that only the
    // facing decides.
    {
        const auto wetted = [](const std::string& facing) {
            return Bake(R"json({"material": {"layers": [{"albedo": "vec(0, 0, 0)"}]}, "texel": 0.002, "growths": [{"growth": "limescale", "runs": 0, "irregular": 0}], "conditions": {"wetness": 0, "days": 900, "surfaceTemperature": 35,
                "spots": [{"at": [0, 0, 0], "radius": 0.2, "wetness": 1)json" + facing + "}]}}", "", PATINA_POSED);
        };
        const Baked all = wetted(""), up = wetted(R"(, "facing": [0, 2, 0])"), down = wetted(R"(, "facing": [0, -1, 0])");
        CHECK(all.baked && up.baked && down.baked);
        const double both = Mean(all.image(PATINA_ALBEDO), 0), above = Mean(up.image(PATINA_ALBEDO), 0), below = Mean(down.image(PATINA_ALBEDO), 0);
        CHECK(above > 5 && below > 5 && above < 0.9 * both && below < 0.9 * both);
        CHECK(!wetted(R"(, "facing": [0, 0, 0])").baked && !wetted(R"(, "facing": 1)").baked);
    }

    // Dust from where the air comes: on the sides that meet it, and with no up.
    {
        const auto dusty = [](const std::string& from) {
            return Bake(R"json({"material": {"layers": [{"albedo": "vec(0, 0, 0)"}]}, "texel": 0.002, "growths": [{"growth": "dust")json" + from + R"(}], "conditions": {"days": 900}})", "", PATINA_INTRINSIC);
        };
        const Baked settled = dusty(""), blown = dusty(R"(, "from": [1, 0, 0])"), harder = dusty(R"(, "from": [3, 0, 0])");
        CHECK(settled.baked && blown.baked && harder.baked);
        CHECK(Mean(settled.image(PATINA_ALBEDO), 0) == 0 && Mean(blown.image(PATINA_ALBEDO), 0) > 3 && Same(blown, harder));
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

    // Textures that repeat: each thing a pattern can be looked up by goes on at an edge from the opposite one as it does
    // anywhere else (an edge no rougher than the roughest of the rows, all of them smooth), at any size and any way round.
    const auto roughest = [&](const PatinaImage& m, bool edge) {
        int most = 0;
        const uint32_t n = m.width;
        for (int way = 0; way < 2; ++way)
            for (uint32_t i = edge ? n - 1 : 0; i < (edge ? n : n - 1); ++i)
                for (uint32_t j = 0; j < n; ++j) {
                    const uint32_t next = (i + 1) % n, one = way ? i * n + j : j * n + i, other = way ? next * n + j : j * n + next;
                    most = std::max(most, std::abs(m.rgba[4 * one + 1] - m.rgba[4 * other + 1]));
                }
        return most;
    };
    const char* const kLooked[] = {"fbm(30, 3, 1)", "fbm(20, 2, 1, 0.3, 1, 2.2)", "noise(stock, 40, 3, 2)", "noise(vec(stock.x + stock.y, stock.z * 0.3, stock.y), 40, 2, 2)",
        "noise(stock + 0.02 * (noise(position, 20, 2, 4) - 0.5), 30, 2, 2)", "0.5 + 0.5 * sin(61 * stock.z + 23 * stock.x)", "0.5 + 0.5 * wave(stock, 11.3, 7.1, 5.7)",
        "20 * grains(stock, 0.05, 3, 0.8).x", "12 * grains(stock, 0.05, 3, 0.2, 1, 0.9, 0.8, 0.3).y", "20 * grainEdge(vec(stock.x, stock.z, stock.y * 0.4), 0.05, 3, 0.8)",
        "pow(sin(3.14159265 * (stock.z / 0.013 - floor(stock.z / 0.013))), 2)", "sin(3.14159265 * layers(stock.z, 0.02, 0.8, 5).y)",
        "sin(3.14159265 * layers(stock.z, 0.02, 0.8, 5).y) * rand(layers(stock.z, 0.02, 0.8, 5).x, 6)", "specks(0.03, 0.6, 3)"};
    for (const char* looked : kLooked)
        for (const char* axis : {"[0, 0, 1]", "[0.3, 0.5, 0.8]"})
            for (const auto [metres, facing] : {std::pair{0.17, PATINA_FACING_Y}, {0.4, PATINA_FACING_Y}, {0.23, PATINA_FACING_X}, {0.3, PATINA_FACING_Z}}) {
                const bool pair = !std::strncmp(looked, "specks", 6);
                const std::string smart = std::string("{\"material\": {\"name\": \"looked\", \"stock\": {}, \"let\": {\"") + (pair ? "a, b" : "a") + "\": \"" + looked +
                                          "\"}, \"layers\": [{\"name\": \"l\", \"albedo\": \"vec(a, a, a)\", \"roughness\": \"a\"}]}, \"stockAxis\": " + axis + "}";
                char error[400] = "";
                PatinaBaked* tile = BakeTile({smart.c_str(), "", metres, 256, facing}, error, sizeof error);
                const PatinaImage m = patina_baked_image(tile, PATINA_PBR);
                const bool facesStockAxis = facing == PATINA_FACING_Z && !std::strcmp(axis, "[0, 0, 1]");   // (beds are one tone there)
                const bool fits = m.rgba && m.width == 256 && m.height == 256 && (roughest(m, false) > 0 || facesStockAxis) && roughest(m, true) <= roughest(m, false) + 2;
                if (!fits)
                    std::fprintf(stderr, "%s along %s over %g m, facing %d: %d at the edges, %d inside %s\n", looked, axis, metres, int(facing), m.rgba ? roughest(m, true) : -1, m.rgba ? roughest(m, false) : -1, error);
                CHECK(fits);
                patina_baked_free(tile);
            }
    // What can't says so, but not for what its parameters leave out; the library's that can't are these.
    const auto tile = [](const std::string& smart) { return Bake(smart, "", kTile); };
    CHECK(CantRepeat(tile(R"json({"material": {"stock": {}, "layers": [{"roughness": "sqrt(stock.x * stock.x + stock.y * stock.y)"}]}})json")));
    CHECK(tile(R"json({"material": {"stock": {}, "params": {"rings": 0}, "layers": [{"roughness": "0.5 + $rings * sqrt(stock.x * stock.x + stock.y * stock.y)"}]}})json").baked);
    std::set<std::string> cant;
    for (const std::string& name : builtins)
        if (const Baked b = tile("{\"material\": \"" + name + "\"}"); !b.baked) {
            CHECK(CantRepeat(b));
            cant.insert(name);
        }
    CHECK(cant == std::set<std::string>({"laminate", "printed", "sandstone", "stainless_heat", "tape", "wood"}));
    CHECK(!TileKey({"{}", "", 1, 256, PATINA_FACING_Y}, nullptr) && !BakeTile({"{}", "", std::nan(""), 256, PATINA_FACING_Y}));
    const auto tileKey = [](const char* smart, double metres, uint32_t pixels, int facing = PATINA_FACING_Y, const double* up = nullptr) {
        char key[65] = "", error[300] = "";
        return TileKey({smart, "", metres, pixels, facing, up}, key, error, sizeof error) ? std::string(key) : std::string(error);
    };
    CHECK(tileKey("{\"material\": \"rock\"}", 1, 512).size() == 64 && tileKey("{\"material\": \"rock\"}", 1, 512) == tileKey("{\"material\": \"rock\", \"texel\": 0.1}", 1, 512));
    CHECK(tileKey("{\"material\": \"rock\"}", 1, 512) != tileKey("{\"material\": \"rock\"}", 2, 512) && tileKey("{\"material\": \"rock\"}", 1, 512) != tileKey("{\"material\": \"rock\"}", 1, 256));
    CHECK(!tile("{\"material\": \"rock\", \"nothing\": 1}").baked && BakeTile({"{}", "", 0, 256, PATINA_FACING_Y}) == nullptr && BakeTile({"{}", "", 1, 0, PATINA_FACING_Y}) == nullptr);

    // The three that face x, y and z are of one stock: beds lie level across both walls and are one tone on the floor, and
    // where two tiles meet (at the origin of the third way) they show the same.
    {
        const char* const beds = R"j({"material": {"stock": {}, "let": {"bed": "layers(stock.z, 0.03, 0.5, 5)"}, "layers": [{"roughness": "0.1 + 0.8 * rand(bed.x, 6)"}]}, "stockAxis": [0, 1, 0], "stockAlong": [1, 0, 0]})j";
        std::vector<PatinaBaked*> tiles;
        for (const int facing : {PATINA_FACING_X, PATINA_FACING_Y, PATINA_FACING_Z})
            tiles.push_back(BakeTile({beds, "", 0.3, 128, facing}));
        const auto differ = [&](int facing, bool alongU) {
            const PatinaImage m = patina_baked_image(tiles[facing], PATINA_PBR);
            int most = 0;
            for (uint32_t y = 0; m.rgba && y < 128; ++y)
                for (uint32_t x = 0; x < 128; ++x)
                    most = std::max(most, std::abs(m.rgba[4 * (128 * y + x) + 1] - m.rgba[4 * (alongU ? 128 * y : x) + 1]));
            return m.rgba ? most : -1;
        };
        CHECK(differ(PATINA_FACING_X, true) == 0 && differ(PATINA_FACING_X, false) > 60);
        CHECK(differ(PATINA_FACING_Y, true) == 0 && differ(PATINA_FACING_Y, false) == 0);
        CHECK(differ(PATINA_FACING_Z, true) == 0 && differ(PATINA_FACING_Z, false) > 60);
        const PatinaImage x = patina_baked_image(tiles[0], PATINA_PBR), z = patina_baked_image(tiles[2], PATINA_PBR);
        CHECK(x.rgba && z.rgba && std::equal(x.rgba, x.rgba + 128 * 128 * 4, z.rgba));
        for (PatinaBaked* b : tiles)
            patina_baked_free(b);
        CHECK(tileKey(beds, 1, 512, PATINA_FACING_X) != tileKey(beds, 1, 512) && tileKey(beds, 1, 512, PATINA_FACING_X) != tileKey(beds, 1, 512, PATINA_FACING_Z));
        CHECK(tileKey(beds, 1, 512, 3).size() != 64 && BakeTile({beds, "", 1, 256, -1}) == nullptr);
    }

    // Dust settles on a tile that faces up, and on no other; without an up on none.
    {
        const std::string dusty = R"({"material": "plastic", "growths": [{"growth": "dust"}], "conditions": {"humidity": 0.4, "days": 2000}})", clean = R"({"material": "plastic"})";
        const double up[3] = {0, 2, 0}, down[3] = {0, -1, 0};
        const auto changed = [&](int facing, const double* way) {
            PatinaBaked *with = BakeTile({dusty.c_str(), "", 0.2, 64, facing, way}), *without = BakeTile({clean.c_str(), "", 0.2, 64, facing, way});
            const PatinaImage a = patina_baked_image(with, PATINA_ALBEDO), b = patina_baked_image(without, PATINA_ALBEDO);
            int texels = a.rgba && b.rgba ? 0 : -1;
            for (uint32_t i = 0; texels >= 0 && i < 64 * 64; ++i)
                texels += std::memcmp(a.rgba + 4 * i, b.rgba + 4 * i, 3) != 0;
            patina_baked_free(with), patina_baked_free(without);
            return texels;
        };
        CHECK(changed(PATINA_FACING_Y, up) > 3000 && changed(PATINA_FACING_Y, down) == 0 && changed(PATINA_FACING_Y, nullptr) == 0);
        CHECK(changed(PATINA_FACING_X, up) >= 0 && changed(PATINA_FACING_X, up) < changed(PATINA_FACING_Y, up));
        CHECK(tileKey(dusty.c_str(), 1, 512, PATINA_FACING_Y, up) != tileKey(dusty.c_str(), 1, 512) && tileKey(clean.c_str(), 1, 512, PATINA_FACING_Y, up) == tileKey(clean.c_str(), 1, 512));
        const double none[3] = {0, 0, 0};
        CHECK(!BakeTile({"{}", "", 1, 64, PATINA_FACING_Y, none}) && !patina_bake_repeating(nullptr, nullptr, 0));
    }

    // Every built-in repeats but those the README names; the smallest tile tells.
    {
        std::set<std::string> refused;
        for (const std::string& name : builtins) {
            PatinaBaked* tile = BakeTile({("{\"material\": \"" + name + "\"}").c_str(), "", 0.05, 4, PATINA_FACING_Y});
            if (!tile)
                refused.insert(name);
            patina_baked_free(tile);
        }
        CHECK((refused == std::set<std::string>{"laminate", "printed", "sandstone", "stainless_heat", "tape", "wood"}));
    }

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
    TestDetailOverSubflows();
    TestFineScratchesOnGlass();
    TestInputImages();
    CHECK(!Heights(Bake(R"({"material": "worn_paint", "normals": true, "texel": 0.004})", "", PATINA_POSED), 0).values);   // (not asked for)
    CHECK(!Bake(R"({"material": {"arrival": {"most": 0.01}, "fineDetail": {}, "layers": [{"arrival": 1}]}})", "", PATINA_POSED).baked);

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
