// Sub-flows and growths: what they stand for, their inputs and outputs, one in another, many of one kind, and what is refused.

#include "baked_part.hpp"

#include <patina/growth.hpp>
#include <patina/stages.hpp>

#include <cstdio>
#include <memory>
#include <string>

namespace {

using patina::MaterialChain;

std::string Error(const std::string& material) {
    try {
        MaterialChain::Parse(material).compile();
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}
bool Says(const std::string& material, const char* what) {
    const std::string error = Error(material);
    if (error.find(what) == std::string::npos)
        std::fprintf(stderr, "expected \"%s\", got \"%s\"\n", what, error.c_str()), ++g_failures;
    return true;
}
std::string With(const std::string& subflows, const std::string& stages) {
    return R"({"name": "m", "params": {"p": 0.5}, "library": {)" + subflows + R"(}, "stages": [)" + stages + R"(, {"type": "layer", "albedo": "1 * vec(0.2, 0.2, 0.2) * 1", "roughness": "clamp01(a) * 1"}]})";
}
Baked BakeOf(const std::string& material, const char* more = "") {
    return Bake("{\"material\": " + material + ", \"texel\": 0.002, \"normals\": true" + more + "}", "", PATINA_INTRINSIC);
}

} // namespace

int main() {
    Use("cpu");
    if (patina::SubflowTypes().empty()) {
        std::printf("Built without the library: skipped\n");
        return 77;
    }

    // The same as its stages written out; each input by "x" or "$x"; the material's own before a built-in.
    const std::string twice = R"("twice": {"inputs": {"x": 1, "by": {"default": 2, "least": 0, "most": 4}, "soft": 0.002},
        "stages": [{"type": "blur", "name": "far", "source": "x", "radius": "$soft"}, {"type": "value", "name": "more", "expression": "far * $by"}], "outputs": {"more": "more", "map": "far"}})";
    const Baked flows = BakeOf(With(twice, R"({"type": "twice", "name": "a", "x": "convex", "by": "$p"}, {"type": "blur", "name": "b", "source": "a_map"})"));
    const Baked plain = BakeOf(With("", R"({"type": "blur", "name": "f", "source": "convex", "radius": 0.002}, {"type": "value", "name": "a", "expression": "f * $p"})"));
    CHECK(flows.baked && plain.baked && Same(flows, plain));
    CHECK(BakeOf(With(R"("tops": {"outputs": {"m": 0.25}, "stages": []})", R"({"type": "tops", "name": "a"})")).baked);

    // In another, twice, each its own.
    const std::string nested = twice + R"(, "four": {"inputs": {"x": 1}, "stages": [{"type": "twice", "name": "one", "x": "x"}, {"type": "twice", "name": "two", "x": "one_map"}], "outputs": {"v": "two * one"}})";
    const MaterialChain c = MaterialChain::Parse(With(nested, R"({"type": "four", "name": "a", "x": "crease"}, {"type": "four", "name": "b"})"));
    c.compile();
    CHECK(c.stages.size() == 3 && c.expanded().stages.size() > 8);
    CHECK(MaterialChain::Parse(c.json()).json() == c.json());   // (kept as it was written)
    const patina::StageGraph graph = c.graph();
    CHECK(graph.nodes.size() == 5 && graph.nodes[1].type == "four" && graph.nodes[1].outputs.size() == 1);

    // A number handed on, to where only a number will do; and a value inside one, shown.
    const std::string handed = twice + R"(, "outer": {"inputs": {"wide": 0.004}, "stages": [{"type": "twice", "name": "in", "x": "convex", "soft": "$wide"}], "outputs": {"v": "in"}})";
    std::string shown = With(handed, R"({"type": "outer", "name": "a"})");
    CHECK(BakeOf(shown).baked);
    shown.insert(1, "\"debug\": [\"a_in_more\"], ");
    const Baked inside = BakeOf(shown);
    const PatinaImage masks = inside.image(PATINA_MASKS);
    size_t lit = 0;
    for (size_t i = 0; masks.rgba && i < size_t(masks.width) * masks.height; ++i)
        lit += masks.rgba[4 * i] > 0;
    CHECK(lit > 0);

    // Refused, and said of the stage that is wrong.
    Says(With(R"("a1": {"stages": [{"type": "b1", "name": "x"}]}, "b1": {"stages": [{"type": "a1", "name": "x"}]})", R"({"type": "a1", "name": "a"})"), "made of itself");
    Says(With(twice, R"({"type": "twice", "name": "a", "y": 1})"), "unknown key \"y\"");
    Says(With(twice, R"({"type": "twice", "name": "a", "by": 9})"), "from 0 to 4");
    Says(With(twice, R"({"type": "twice", "name": "a", "soft": "convex"})"), "takes a number");
    Says(With(twice, R"({"type": "twice", "name": "a"}, {"type": "twice", "name": "a"})"), "already");
    Says(With("", R"({"type": "no_such", "name": "a"})"), "no \"no_such\" stage");
    Says(With(twice, R"({"type": "twice", "name": "a", "x": "later"}, {"type": "value", "name": "later", "expression": "1"})"), "comes after it");
    Says(With(twice, R"({"type": "value", "name": "v", "expression": "convex"}, {"type": "twice", "name": "a", "x": "v"})"), "reads only maps");

    // Every built-in bakes as it comes.
    for (const patina::SubflowType& t : patina::SubflowTypes()) {
        const std::string one = R"({"type": ")" + t.type.type + R"(", "name": "it")" + (t.growth ? R"(, "amount": 0.7)" : "") + "}";
        const std::string end = t.outputs.empty() ? "" : R"(, {"type": "layer", "name": "seen", "albedo": "vec(1, 1, 1) * it"})";
        const Baked b = BakeOf(R"({"name": "one", "stages": [{"type": "layer", "albedo": "1 * vec(0.3, 0.3, 0.3) * 1", "roughness": 0.5}, )" + one + end + "]}");
        if (!b.baked)
            std::fprintf(stderr, "%s: %s\n", t.type.type.c_str(), b.error.c_str());
        CHECK(b.baked);
    }

    // A whole material as a stage: over nothing it is itself; where it doesn't go, what is under it is; half way, half of each,
    // however many layers either has; and it lies on what is under it.
    for (const char* over : {"rubber", "worn_paint", "rock", "used_glass", "titanium_heat"}) {
        const auto baked = [](const std::string& text) { return Bake(R"j({"texel": 0.004, "normals": true, "transmission": true, "material": )j" + text + "}", "", PATINA_POSED); };
        const std::string under = R"j({"type": "layer", "albedo": "vec(0.2, 0.5, 0.8)", "roughness": 0.25, "metalness": 1, "height": "0.001 * noise(position, 40, 2, 3)"})j";
        const auto put = [&](const char* where) {
            return baked(R"j({"name": "two", "stages": [)j" + under + R"j(, {"type": ")j" + over + R"j(", "name": "it", "where": )j" + where + "}]}");
        };
        const Baked alone = baked("\"" + std::string(over) + "\""), bare = baked(R"j({"name": "one", "stages": [)j" + under + "]}"), all = put("1"), none = put("0"), half = put("0.5");
        for (const Baked* b : {&alone, &bare, &all, &none, &half})
            if (!b->baked)
                std::fprintf(stderr, "%s: %s\n", over, b->error.c_str());
        CHECK(alone.baked && bare.baked && all.baked && none.baked && half.baked);
        const auto apart = [&](const Baked& a, const Baked& b, int kind, const Baked* mean = nullptr) {
            const PatinaImage x = a.image(kind), y = b.image(kind), z = mean ? mean->image(kind) : y;
            int most = x.rgba && y.rgba && z.rgba && x.width == y.width ? 0 : 255;
            for (size_t i = 0; most < 255 && i < size_t(x.width) * x.height * 4; ++i)
                if (i % 4 < 3 && a.image(PATINA_ALBEDO).rgba[i / 4 * 4 + 3])
                    most = std::max(most, std::abs(x.rgba[i] - (y.rgba[i] + z.rgba[i]) / 2));
            return most;
        };
        CHECK(apart(all, alone, PATINA_ALBEDO) == 0 && apart(all, alone, PATINA_PBR) == 0);
        CHECK(apart(none, bare, PATINA_ALBEDO) == 0 && apart(none, bare, PATINA_PBR) == 0);
        CHECK(apart(none, bare, PATINA_NORMAL) <= 2);   // (rock has more samples a texel, and what is under it then too)
        CHECK(apart(half, bare, PATINA_PBR, &alone) <= 1);
        CHECK(apart(all, alone, PATINA_NORMAL) > 0);
    }
    // Its parameters are inputs, its own names don't clash with those round it, and one can be in the other's own sub-flows.
    const auto painted = [](const char* colour) {
        return BakeOf(R"j({"name": "p", "params": {"tone": [0.1, 0.2, 0.7]}, "stages": [{"type": "metal", "name": "dust"}, {"type": "coat", "name": "paint", "paint": )j" + std::string(colour) +
                      R"j(, "where": "smooth(0.4, 0.6, fbm(30, 3, 1))"}, {"type": "layer", "roughness": {"to": 0.1, "mask": "paint"}}],
                      "library": {"metal": {"params": {"grey": 0.6}, "stages": [{"type": "layer", "albedo": "vec($grey, $grey, $grey)", "metalness": 1}]},
                                   "coat": {"params": {"paint": [0.5, 0, 0]}, "stages": [{"type": "value", "name": "contacted", "expression": "contact"}, {"type": "layer", "albedo": "$paint"}]}}})j");
    };
    const Baked linked = painted("\"$tone\""), given = painted("[0.1, 0.2, 0.7]"), red = painted("[0.7, 0.1, 0.1]");
    CHECK(linked.baked && Same(linked, given) && red.baked && !Same(linked, red));
    Says(R"j({"name": "x", "stages": [{"type": "rubber", "name": "a", "no_such": 1}]})j", "unknown key \"no_such\"");
    // (a sub-flow of its own by the name of a built-in one that a material in it has)
    CHECK(MaterialChain::Parse(R"j({"name": "x", "stages": [{"type": "edges", "name": "a"}],
        "library": {"edges": {"inputs": {}, "outputs": {"m": "it"}, "stages": [{"type": "worn_paint", "name": "it"}]}}})j").expanded().stages.size() > 10);
    Says(R"j({"name": "x", "stages": [{"type": "me", "name": "a"}], "library": {"me": {"params": {}, "stages": [{"type": "me", "name": "b"}]}}})j", "there is no \"me\"");
    Says(R"j({"name": "x", "stages": [{"type": "layer", "fresh": true, "albedo": 1}]})j", "none after it with an \"over\"");
    Says(R"j({"name": "x", "stages": [{"type": "layer", "over": "1", "albedo": 1}]})j", "no \"fresh\" layer before it");

    // A growth as a stage: by the conditions, where it is let, as many as there are.
    const auto grown = [](const std::string& stages, const char* conditions = R"({"wetness": 0.6, "light": 0.6, "days": 1500, "humidity": 0.9})") {
        return BakeOf(R"({"name": "g", "conditions": )" + std::string(conditions) + R"(, "stages": [{"type": "layer", "albedo": "1 * vec(0.5, 0.5, 0.5) * 1", "roughness": 0.5}, {"type": "tops", "name": "up"})" + stages + "]}");
    };
    const Baked bare = grown(""), one = grown(R"(, {"type": "moss", "name": "a"})"), nowhere = grown(R"(, {"type": "moss", "name": "a", "where": 0})"),
                up = grown(R"(, {"type": "moss", "name": "a", "where": "up"})"), dry = grown(R"(, {"type": "moss", "name": "a"})", "{}"),
                other = grown(R"(, {"type": "moss", "name": "a", "seed": 5})"), two = grown(R"(, {"type": "moss", "name": "a", "where": "up"}, {"type": "lichen", "name": "b", "where": "1 - up", "wetness": 0.2})"),
                wet = grown(R"(, {"type": "moss", "name": "a", "wetness": "up"})", R"({"light": 0.6, "days": 1500})");
    const auto same = [](const Baked& a, const Baked& b) {
        const PatinaImage x = a.image(PATINA_ALBEDO), y = b.image(PATINA_ALBEDO);
        return x.rgba && y.rgba && std::equal(x.rgba, x.rgba + size_t(x.width) * x.height * 4, y.rgba);
    };
    CHECK(same(bare, nowhere) && same(bare, dry));
    for (const Baked* b : {&one, &up, &other, &two, &wet}) {
        if (!b->baked)
            std::fprintf(stderr, "%s\n", b->error.c_str());
        CHECK(b->baked && !same(bare, *b));
    }
    CHECK(!same(one, up) && !same(one, other) && !same(up, two));

    // Dendrites: none at 0, and at 1 all that was there at a half, and more.
    const auto dendrites = [](const char* amount) {
        return BakeOf(R"({"name": "f", "stages": [{"type": "dendrites", "name": "it", "from": "smooth(0.012, 0, position.x) * 1", "amount": )" + std::string(amount) +
                      R"(}, {"type": "layer", "albedo": "1 * vec(0.5, 0.5, 0.5) * 1", "roughness": 0.5, "metalness": "1 * it"}]})");
    };
    const Baked none = dendrites("0"), half = dendrites("0.5"), all = dendrites("1");
    const PatinaImage a = none.image(PATINA_PBR), b = half.image(PATINA_PBR), d = all.image(PATINA_PBR);
    CHECK(a.rgba && b.rgba && d.rgba);
    size_t inNone = 0, inHalf = 0, inAll = 0, lost = 0;
    for (size_t i = 0; a.rgba && b.rgba && d.rgba && i < size_t(a.width) * a.height; ++i) {
        const int x = a.rgba[4 * i + 2], y = b.rgba[4 * i + 2], z = d.rgba[4 * i + 2];
        inNone += x > 0, inHalf += y > 0, inAll += z > 0, lost += y > z;
    }
    CHECK(inNone == 0 && inHalf > 100 && inAll > inHalf && lost == 0);
    // Less where it is warmer, or dry; none forks where there is no imperfection and they rule.
    const auto covered = [&](const char* inputs) {
        const Baked baked = BakeOf(R"({"name": "f", "stages": [{"type": "dendrites", "name": "it", "specks": 0, "haze": 0, "rim": 0, "many": 1, "from": "smooth(0.012, 0, position.x) * 1")" + std::string(inputs) +
                                   R"(}, {"type": "layer", "albedo": "1 * vec(0.5, 0.5, 0.5) * 1", "roughness": 0.5, "metalness": "1 * it"}]})");
        const PatinaImage image = baked.image(PATINA_PBR);
        CHECK(image.rgba);
        size_t many = 0;
        for (size_t i = 0; image.rgba && i < size_t(image.width) * image.height; ++i)
            many += image.rgba[4 * i + 2];
        return many;
    };
    const size_t cold = covered(""), cool = covered(R"(, "cold": 0.4)"), warm = covered(R"(, "cold": 0)"), parched = covered(R"(, "wet": 0)");
    const size_t sound = covered(R"(, "follow": 1)"), flawed = covered(R"(, "follow": 1, "imperfections": 1)");
    CHECK(warm == 0 && parched == 0 && cool > 0 && cool < cold && sound < cold / 2 && flawed > sound * 2);

    // Every stage that draws lines draws some as it comes, with no width said, and with one: how much of the part, of 255.
    const auto drawn = [&](const std::string& stage, const char* map, const char* more = "") {
        const Baked baked = BakeOf(R"({"name": "f", "stages": [{"name": "it", )" + stage + R"(}, {"type": "layer", "albedo": "1 * vec(0.5, 0.5, 0.5) * 1", "roughness": 0.5, "metalness": "1 * )" + map + R"("}]})", more);
        const PatinaImage image = baked.image(PATINA_PBR);
        CHECK(image.rgba);
        double sum = 0;
        for (size_t i = 0; image.rgba && i < size_t(image.width) * image.height; ++i)
            sum += image.rgba[4 * i + 2];
        return image.rgba ? sum / image.width / image.height : 0;
    };
    const std::string stems = R"("type": "branches", "amount": 2)", strokes = R"("type": "scratches", "amount": 3)";
    const double early = drawn(stems, "it"), cover = drawn(stems, "itCover"), thin = drawn(stems + R"(, "width": 0.0002)", "itCover"),
                 thick = drawn(stems + R"(, "width": 0.003)", "itCover");
    CHECK(early > 0.5 && cover > 0.5 && thin > 0 && thin < cover && thick > thin * 5);
    const double hair = drawn(strokes + R"(, "width": 0.0001)", "it"), wide = drawn(strokes + R"(, "width": 0.0004)", "it");
    CHECK(drawn(strokes, "it") > 0.5 && hair > 0 && wide > hair * 3 && wide < hair * 5);
    // As much at any size of texel: what is finer than one is fainter, not wider or gone.
    for (const std::string& stage : {strokes, std::string(R"("type": "flecks", "amount": 60, "size": [0.0002, 0.001])")}) {
        const double fine = drawn(stage, "it", R"(, "texel": 0.0005)"), coarse = drawn(stage, "it", R"(, "texel": 0.002)");
        std::printf("%.2f at 0.5 mm a texel, %.2f at 2 mm\n", fine, coarse);
        CHECK(fine > 0.5 && coarse > fine * 0.8 && coarse < fine * 1.25);
    }

    // And as much worn off edges: how much metal shows over a box, by the area each texel is of it.
    const auto worn = [](const std::string& material, double texel) {
        static const Part box = [] { Part p; p.positions.clear(), p.normals.clear(), p.uvs.clear(), p.indices.clear(), p.faces.clear(); p.box({0, 0, 0}, {0.55f, 0.33f, 0.22f}); return p; }();
        const Baked baked = Bake("{\"material\": \"" + material + "\", \"texel\": " + std::to_string(texel) + "}", "", PATINA_INTRINSIC, "box", &box);
        CHECK(baked.baked);
        if (!baked.baked)
            return 0.0;
        const PatinaImage image = baked.image(PATINA_PBR);
        const float size[3] = {0.55f, 0.33f, 0.22f};
        double sum = 0, area = 0;
        for (int face = 0; face < 6; ++face) {
            const float* uv = patina_baked_uvs(baked.baked.get()) + 8 * face;
            const double here = size[(face / 2 + 1) % 3] * size[(face / 2 + 2) % 3];
            for (int y = 0; y < 300; ++y)
                for (int x = 0; x < 300; ++x) {
                    const float s = (x + 0.5f) / 300, t = (y + 0.5f) / 300;
                    const float u = uv[0] + s * (uv[2] - uv[0]) + t * (uv[6] - uv[0]), v = uv[1] + s * (uv[3] - uv[1]) + t * (uv[7] - uv[1]);
                    sum += here * image.rgba[4 * (size_t(v * image.height) * image.width + size_t(u * image.width)) + 2], area += here;
                }
        }
        return sum / area;
    };
    for (const char* material : {"worn_paint", "old_paint"}) {
        const double fine = worn(material, 0.001);
        for (const double texel : {0.004, 0.008, 0.016, 0.065}) {
            const double coarse = worn(material, texel);
            std::printf("%s: %.2f worn at 1 mm a texel, %.2f at %.0f mm\n", material, fine, coarse, texel * 1000);
            CHECK(fine > 1 && coarse > fine * 0.75 && coarse < fine * 1.25);
        }
    }

    // The same by the smart block.
    const std::string base = R"({"name": "g", "stages": [{"type": "layer", "albedo": "1 * vec(0.5, 0.5, 0.5) * 1", "roughness": 0.5}]})";
    CHECK(same(BakeOf(base, R"(, "growths": [{"growth": "moss", "amount": 0.7}], "conditions": {"wetness": 0.6})"),
               BakeOf(R"({"name": "g", "conditions": {"wetness": 0.6}, "stages": [{"type": "layer", "albedo": "1 * vec(0.5, 0.5, 0.5) * 1", "roughness": 0.5}, {"type": "moss", "name": "growth1", "amount": 0.7}]})")));

    // A library that materials share: an entry used is as one of the material's own, one that isn't changes no key.
    {
        const auto block = [](const std::string& material, const std::string& library, const std::string& more = "") {
            return "{\"material\": " + material + ", \"texel\": 0.002, \"normals\": true, \"library\": " + library + more + "}";
        };
        const auto baked = [&](const std::string& smart) { return Bake(smart, PATINA_TEST_DIR, PATINA_INTRINSIC); };
        const auto key = [&](const std::string& smart) {
            PatinaTileDesc tile{};
            tile.smart = smart.c_str(), tile.materialDir = PATINA_TEST_DIR, tile.metres = 0.5, tile.pixels = 64;
            char out[65] = "", error[300] = "";
            return patina_repeating_key(&tile, out, error, sizeof error) ? std::string(out) : "error: " + std::string(error);
        };
        const auto uses = [](const std::string& type) { return R"j({"name": "u", "stages": [{"type": ")j" + type + R"j(", "name": "a"}, {"type": "layer", "albedo": "vec(a, a, a)", "roughness": 0.5}]})j"; };
        const std::string half = R"("half": {"outputs": {"v": "0.5 * convex"}, "stages": []})", more = R"("more": {"outputs": {"v": "a"}, "stages": [{"type": "half", "name": "a"}]})";
        const std::string all = "{" + half + ", " + more + "}";

        const std::string itself = uses("more"), own = itself.substr(0, itself.size() - 1) + ", \"library\": " + all + "}";
        CHECK(same(baked(block(itself, all)), baked(block(own, "{}"))));
        CHECK(!baked(block(itself, "{" + more + "}")).baked);
        // Its own goes first.
        CHECK(same(baked(block(own, R"({"half": {"outputs": {"v": "1"}, "stages": []}})")), baked(block(own, "{}"))));

        const std::string other = R"({"half": {"outputs": {"v": "0.6 * convex"}, "stages": []}, )" + more + "}";
        CHECK(key(block(itself, all)) != key(block(itself, other)) && key(block(itself, all)).size() == 64);
        CHECK(key(block(uses("tops"), all)) == key(block(uses("tops"), other)) && key(block(uses("tops"), all)) == key(block(uses("tops"), "{}")));
        CHECK(key(block("\"worn_paint\"", all)) == key(block("\"worn_paint\"", "{}")));

        // By a built-in one's name: in the built-in sub-flows that use it, but in no built-in material, by itself or as a stage.
        const std::string edges = R"({"edges": {"inputs": {"from": 0, "to": 1, "broad": 0, "broadFrom": 0, "broadTo": 1}, "outputs": {"mask": "0"}, "stages": []}})";
        const std::string chipped = R"j({"name": "c", "stages": [{"type": "layer", "albedo": "vec(0.5, 0.5, 0.5)", "roughness": 0.5}, {"type": "chipped_paint", "name": "p"}]})j";
        const std::string over = R"({"name": "c", "stages": [{"type": "worn_paint", "name": "p"}]})";
        CHECK(key(block(chipped, edges)) != key(block(chipped, "{}")));
        CHECK(key(block("\"worn_paint\"", edges, R"(, "growths": ["moss"])")) == key(block("\"worn_paint\"", "{}", R"(, "growths": ["moss"])")));
        CHECK(key(block(over, edges)) == key(block(over, "{}")));

        // A whole material in it: the part's, or a stage of another; and one that uses the rest of it.
        const std::string grey = R"j("grey": {"params": {"much": 0.4}, "stages": [{"type": "more", "name": "a"}, {"type": "layer", "albedo": "vec($much, a, a)", "roughness": 0.5}]})j";
        const std::string whole = "{" + half + ", " + more + ", " + grey + "}";
        const Baked named = baked(block("\"grey\"", whole, ", \"much\": 0.7"));
        CHECK(same(named, baked(block(R"j({"name": "grey", "params": {"much": 0.7}, "stages": [{"type": "more", "name": "a"}, {"type": "layer", "albedo": "vec($much, a, a)", "roughness": 0.5}]})j", all))));
        CHECK(baked(block(R"({"name": "h", "stages": [{"type": "rubber", "name": "r"}, {"type": "grey", "name": "g", "where": 0.5}]})", whole)).baked);
        CHECK(baked(block("\"grey\"", R"({"grey": {"params": {}, "stages": [{"type": "grey", "name": "g"}]}})")).error.find("made of itself") != std::string::npos);

        // Growths of it, and one that uses it.
        const std::string film = R"j("film": {"inputs": {"where": 1}, "stages": [{"type": "half", "name": "a"}, {"type": "growth", "arrival": 0.2, "amount": 0.6, "where": "where * (0.8 + a)", "albedo": "vec(0.1, 0.4, 0.1)", "roughness": 0.9}]})j";
        const Baked grown = baked(block("\"rubber\"", "{" + half + ", " + film + "}", R"(, "growths": ["film"])"));
        CHECK(grown.baked && !same(grown, baked(block("\"rubber\"", "{}"))));
        CHECK(same(grown, baked(block("\"rubber\"", "{" + half + "}", R"(, "growths": [{"growth": )" + film.substr(film.find(':') + 1) + "}]"))));

        // In a file; and what isn't one.
        CHECK(same(baked(block(itself, "\"shared/library.json\"")), baked(block(itself, all))));
        CHECK(baked(block(itself, "3")).error.find("\"library\"") != std::string::npos);
        // Listed, used or not, before the built-in ones; and with a material as its stages.
        char error[300] = "";
        const std::unique_ptr<char, decltype(&patina_free)> list(patina_subflows(("{\"library\": " + whole + "}").c_str(), error, sizeof error), patina_free);
        CHECK(list && std::string(list.get()).find("\"grey\"") < std::string(list.get()).find("\"tops\""));
        const std::unique_ptr<char, decltype(&patina_free)> stages(patina_material_stages(block("\"grey\"", whole).c_str(), "", error, sizeof error), patina_free);
        CHECK(stages && std::string(stages.get()).find("\"half\"") != std::string::npos);
    }

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All sub-flow checks passed\n");
    return 0;
}
