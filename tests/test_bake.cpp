// A box baked twice gives the same bytes; its edges read as edges; a face big
// enough to be tiled has its shared vertices copied, with copiedFrom pointing
// back at the originals; and materials parse, refuse what is wrong, and take
// their parameters; a part's key (the C API's) changes with what reaches it
// and nothing else.

#include <patina/bake.hpp>
#include <patina/stages.hpp>
#include <patina/patina.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::fprintf(stderr, "CHECK FAILED: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            ++g_failures;                                                           \
        }                                                                           \
    } while (0)

// An axis-aligned box, `size` across, its faces each with their own vertices
// and UVs measuring distance over the face.
patina::Mesh Box(float size) {
    patina::Mesh mesh;
    const float h = size / 2;
    for (int axis = 0; axis < 3; ++axis)
        for (int sign = -1; sign <= 1; sign += 2) {
            const int u = (axis + 1) % 3, v = (axis + 2) % 3;
            const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
            for (int k = 0; k < 4; ++k) {
                patina::Vertex x;
                const float a = (k == 1 || k == 2) ? h : -h, b = k >= 2 ? h : -h;
                x.position[axis] = sign * h;
                x.position[u] = a;
                x.position[v] = b;
                x.normal[0] = x.normal[1] = x.normal[2] = 0;
                x.normal[axis] = static_cast<float>(sign);
                x.uv[0] = a + h;
                x.uv[1] = b + h;
                mesh.vertices.push_back(x);
            }
            const uint32_t first = static_cast<uint32_t>(mesh.indices.size());
            if (sign > 0)
                mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
            else
                mesh.indices.insert(mesh.indices.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
            mesh.faces.push_back({first, 6});
        }
    return mesh;
}

// A part with nothing round it but itself. `occluders`: whether rays can meet it.
patina::Textures BakeAlone(patina::Mesh& mesh, patina::Atlas& atlas, const patina::Look& look, double texel, const patina::Pose& pose = {}, bool occluders = false) {
    atlas = patina::LayOut(mesh, pose, pose.scale / texel);
    patina::PointCloud scene(0.03);
    scene.add(mesh, pose, 0.004, 0x9000);
    scene.build();
    patina::Occluders rays;
    if (occluders)
        rays.add(mesh, pose), rays.build();
    return patina::Bake(mesh, atlas, pose, look, scene, {}, {.occluders = occluders ? &rays : nullptr});
}

patina::Textures BakeBox(patina::Atlas& atlas, patina::Mesh& mesh, const patina::Look& look = {}) {
    return BakeAlone(mesh, atlas, look, 0.002);
}

// The colour (0..255) of a baked Box's face where its own two directions are a and b (0..1).
std::array<double, 3> FaceColour(const patina::Mesh& mesh, const patina::Image& image, int face, double a, double b) {
    const patina::Vertex* v = &mesh.vertices[size_t(face) * 4];
    double uv[2];
    for (int k = 0; k < 2; ++k)
        uv[k] = v[0].uv[k] + a * (v[1].uv[k] - v[0].uv[k]) + b * (v[3].uv[k] - v[0].uv[k]);
    const int x = std::clamp(int(uv[0] * image.width), 0, int(image.width) - 1);
    const int y = std::clamp(int(uv[1] * image.height), 0, int(image.height) - 1);
    const uint8_t* p = &image.rgba[(size_t(y) * image.width + x) * 4];
    return {double(p[0]), double(p[1]), double(p[2])};
}

// Two rows of colours: how far apart on average, and how much the first varies (its standard deviation).
struct Match {
    double apart = 0, spread = 0;
};
template <class A, class B>
Match Compare(A first, B second, int n = 200) {
    double sum = 0, squares = 0, apart = 0;
    for (int i = 0; i < n; ++i) {
        const double t = 0.02 + 0.96 * (i + 0.5) / n, x = first(t)[0], y = second(t)[0];
        sum += x, squares += x * x, apart += std::abs(x - y);
    }
    return {apart / n, std::sqrt(std::max(0.0, squares / n - sum / n * sum / n))};
}

// The materials that are solids ("stock"): the pattern is where the part was cut from its block.
void TestStock() {
    const patina::Material wood = patina::Material::Load(PATINA_TEST_DIR "/wood.json");
    auto bake = [&](const patina::Look& look, const patina::Pose& pose, patina::Mesh& mesh, double texel = 0.0005) {
        mesh = Box(0.06f);
        patina::Atlas atlas;
        return BakeAlone(mesh, atlas, look, texel, pose);
    };
    // Box's faces: axis * 2 + (1 on the + side); a runs along axis + 1, b along axis + 2.
    patina::Look look;
    look.material = &wood;
    look.params["fibre"] = {0};
    patina::Mesh mesh;
    const patina::Textures board = bake(look, {}, mesh);

    // The end's rings (z = +) and the lines on the side (y = +) are one along their shared edge ...
    const Match end = Compare([&](double t) { return FaceColour(mesh, board.albedo, 5, t, 0.999); },
                              [&](double t) { return FaceColour(mesh, board.albedo, 3, 0.999, t); });
    CHECK(end.spread > 15);
    CHECK(end.apart < 0.25 * end.spread);
    // ... and the end is no copy of the side: the side's lines run on along the log, the end's bend round the pith.
    const Match along = Compare([&](double t) { return FaceColour(mesh, board.albedo, 3, 0.3, t); },
                                [&](double t) { return FaceColour(mesh, board.albedo, 3, 0.4, t); });
    CHECK(along.apart < 0.5 * along.spread);

    // Moved and turned in the scene, or named otherwise: the same board.
    patina::Pose elsewhere;
    elsewhere.r[0][0] = 0, elsewhere.r[0][1] = -1, elsewhere.r[1][0] = 1, elsewhere.r[1][1] = 0;
    elsewhere.t = {12, -3, 0.7};
    patina::Look other = look;
    other.seed = 77;
    patina::Mesh movedMesh;
    const patina::Textures moved = bake(other, elsewhere, movedMesh);
    const Match still = Compare([&](double t) { return FaceColour(mesh, board.albedo, 5, t, 0.37); },
                                [&](double t) { return FaceColour(movedMesh, moved.albedo, 5, t, 0.37); });
    CHECK(still.spread > 15);
    CHECK(still.apart < 1);

    // The next board along the log's x: the face where they were sawn apart is on both.
    patina::Look next = look;
    next.params["stockAt"] = {0.045 + 0.06, 0.03, 0};
    patina::Mesh nextMesh;
    const patina::Textures neighbour = bake(next, {}, nextMesh);
    const Match sawn = Compare([&](double t) { return FaceColour(mesh, board.albedo, 1, t, 0.5); },
                               [&](double t) { return FaceColour(nextMesh, neighbour.albedo, 0, t, 0.5); });
    CHECK(sawn.spread > 10);
    CHECK(sawn.apart < 1);

    // The stock turned (its axis along the part's x): the rings are on the x faces.
    patina::Look turned = look;
    turned.params["stockAxis"] = {1, 0, 0};
    turned.params["stockAlong"] = {0, 1, 0};
    patina::Mesh turnedMesh;
    const patina::Textures t = bake(turned, {}, turnedMesh);
    const Match ends = Compare([&](double s) { return FaceColour(mesh, board.albedo, 5, s, 0.5); },
                               [&](double s) { return FaceColour(turnedMesh, t.albedo, 1, s, 0.5); });
    CHECK(ends.apart < 1);

    // A pattern far finer than the texels: a point each gives noise, several their mean.
    const char* fine = R"json({"name": "fine", "stock": {}, SAMPLES
        "layers": [{"albedo": "floor(grains(stock, 0.0004, 1).z + 0.5)", "roughness": 1, "metalness": 0}]})json";
    double spread[2];
    for (int k = 0; k < 2; ++k) {
        std::string text = fine;
        text.replace(text.find("SAMPLES"), 7, k ? "\"samples\": 4," : "");
        const patina::Material m = patina::Material::Parse(text);
        patina::Look l;
        l.material = &m;
        patina::Mesh x;
        const patina::Textures b = bake(l, {}, x, 0.002);
        spread[k] = Compare([&](double s) { return FaceColour(x, b.albedo, 0, s, 0.5); },
                            [&](double s) { return FaceColour(x, b.albedo, 0, s, 0.5); }).spread;
    }
    CHECK(spread[0] > 100);
    CHECK(spread[1] < 0.4 * spread[0]);

    // A wave: drawn where the texels hold it (20 a cycle), gone to its mean where they can't (0.8 a cycle: moire).
    for (int k = 0; k < 2; ++k) {
        std::string text = R"json({"name": "wave", "stock": {},
            "layers": [{"albedo": "0.5 + 0.5 * wave(stock, F, F, F)", "roughness": 1, "metalness": 0}]})json";
        for (size_t at; (at = text.find('F')) != std::string::npos;)
            text.replace(at, 1, k ? "400" : "16");
        const patina::Material m = patina::Material::Parse(text);
        patina::Look l;
        l.material = &m;
        patina::Mesh x;
        const patina::Textures b = bake(l, {}, x, 0.002);
        spread[k] = Compare([&](double s) { return FaceColour(x, b.albedo, 0, s, 0.5); },
                            [&](double s) { return FaceColour(x, b.albedo, 0, s, 0.5); }).spread;
    }
    CHECK(spread[0] > 60);
    CHECK(spread[1] < 2);

    // A line a quarter of a texel wide, and one of four texels: as much of the face either way, and it is never in dashes.
    // (its share of the face is 0.05: 0.5 mm in each 10, along a way across the texels)
    double covered[3];
    for (int k = 0; k < 3; ++k) {
        const patina::Material m = patina::Material::Parse(R"json({"name": "line", "stock": {},
            "let": {"s": "0.8 * stock.x + 0.6 * stock.y", "off": "abs(s * 100 - floor(s * 100) - 0.5) * 0.01"},
            "layers": [{"albedo": "0.5 * vec(1, 1, 1)", "roughness": "line(off, 0.0005)", "metalness": "inside(off - 0.0025)"}]})json");
        patina::Look l;
        l.material = &m;
        patina::Mesh x;
        const patina::Textures b = bake(l, {}, x, k == 0 ? 0.002 : k == 1 ? 0.0005 : 0.000125);
        double sum = 0, half = 0;
        size_t many = 0;
        for (double s = 0.05; s < 0.95; s += 0.0011)
            for (double u = 0.05; u < 0.95; u += 0.0013) {
                const auto c = FaceColour(x, b.pbr, 4, s, u);
                sum += c[1], half += c[2], ++many;
            }
        covered[k] = sum / many / 255;
        CHECK(std::abs(half / many / 255 - 0.5) < 0.02);
    }
    for (const double c : covered)
        CHECK(std::abs(c - 0.05) < 0.005);

    // What is wrong is refused.
    auto refused = [](const std::string& expr, const std::string& stock) {
        try {
            patina::Material::Parse("{\"name\": \"x\", " + stock + "\"layers\": [{\"roughness\": \"" + expr + "\"}]}");
        } catch (const std::runtime_error&) {
            return true;
        }
        return false;
    };
    const std::string s = "\"stock\": {}, ";
    CHECK(!refused("noise(stock, 10, 2, 1)", s));
    CHECK(refused("noise(stock, 10, 2, 1)", ""));           // no stock
    CHECK(refused("noise(stock.x, 10, 2, 1)", s));          // a number for a point
    CHECK(refused("wave(stock.x, 10, 2, 1)", s));
    CHECK(refused("line(stock, 0.001)", s));
    CHECK(!refused("line(grainEdge(position, 0.01, 1), 0.001)", ""));
    CHECK(refused("grainEdge(position, 0.01, 1, 0, 1)", ""));
    CHECK(!refused("line(position.x, 0.001) * inside(position.y, 0.5)", ""));
    CHECK(refused("grains(stock, 0.01, 1, 0, 1).x", s));    // half a shape
    CHECK(!refused("grains(stock, 0.01, 1, 0, 1, 0.5, 0.5, 1).x", s));
    CHECK(refused("0.5", s + "\"params\": {\"stockAt\": 1}, "));
    CHECK(refused("0.5", "\"stock\": {\"axis\": 1}, "));
    CHECK(refused("0.5", "\"samples\": 5, "));
    CHECK(refused("layers(stock.x, 0.01, 0, 1)", s));       // three numbers where one is wanted
}

// A floor 0.4 m square facing up, and over its first half (x < 0.2) a roof
// 5 cm above it facing down: two faces.
patina::Mesh Overhang() {
    patina::Mesh mesh;
    auto quad = [&](float x0, float x1, float y, bool up) {
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        const float xs[4] = {x0, x1, x1, x0}, zs[4] = {0, 0, 0.4f, 0.4f};
        for (int k = 0; k < 4; ++k) {
            patina::Vertex v;
            v.position[0] = xs[k];
            v.position[1] = y;
            v.position[2] = zs[k];
            v.normal[0] = v.normal[2] = 0;
            v.normal[1] = up ? 1.f : -1.f;
            v.uv[0] = xs[k] - x0;
            v.uv[1] = zs[k];
            mesh.vertices.push_back(v);
        }
        const uint32_t first = static_cast<uint32_t>(mesh.indices.size());
        if (up) // counter-clockwise seen from +Y
            mesh.indices.insert(mesh.indices.end(), {base, base + 3, base + 2, base, base + 2, base + 1});
        else
            mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        mesh.faces.push_back({first, 6});
    };
    quad(0, 0.4f, 0, true);
    quad(0, 0.2f, 0.05f, false);
    return mesh;
}

// A wall 0.2 m square facing +Z (at z = 0) standing on a floor 0.2 m square
// facing up (at y = 0): two faces.
patina::Mesh WallOnFloor() {
    patina::Mesh mesh;
    auto quad = [&](const float (&p)[4][3], const float (&n)[3]) {
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        for (int k = 0; k < 4; ++k) {
            patina::Vertex v;
            for (int a = 0; a < 3; ++a) {
                v.position[a] = p[k][a];
                v.normal[a] = n[a];
            }
            v.uv[0] = k == 1 || k == 2 ? 0.2f : 0;
            v.uv[1] = k >= 2 ? 0.2f : 0;
            mesh.vertices.push_back(v);
        }
        const uint32_t first = static_cast<uint32_t>(mesh.indices.size());
        mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        mesh.faces.push_back({first, 6});
    };
    quad({{0, 0, 0}, {0.2f, 0, 0}, {0.2f, 0.2f, 0}, {0, 0.2f, 0}}, {0, 0, 1});
    quad({{0, 0, 0.2f}, {0.2f, 0, 0.2f}, {0.2f, 0, 0}, {0, 0, 0}}, {0, 1, 0});
    return mesh;
}

// Two cells beside each other can have the same hash key, one of them empty: the points of the other are still counted once.
void TestSharedKey() {
    // cells (-41, -1, 1) and (-41, 1, -1), both round (-40, 0, 0); the points are in the second
    patina::Mesh mesh;
    const float at[3][3] = {{-40.05f, 1.05f, -0.05f}, {-40.15f, 1.05f, -0.05f}, {-40.05f, 1.15f, -0.05f}};
    for (const auto& p : at) {
        patina::Vertex v;
        for (int a = 0; a < 3; ++a)
            v.position[a] = p[a];
        v.normal[0] = v.normal[1] = 0, v.normal[2] = 1;
        mesh.vertices.push_back(v);
    }
    mesh.indices = {0, 1, 2};
    mesh.faces.push_back({0, 3});
    patina::PointCloud cloud(1);
    cloud.add(mesh, patina::Pose{}, 0.02f, 1);
    cloud.build();
    const patina::Vec3 p{-39.9f, 0.9f, 0.1f};
    patina::PointCloud::Bin bin;
    cloud.gather(p, p, 1, bin);
    size_t gathered = 0, near = 0;
    for (float x : bin.px)
        gathered += std::abs(x) < 100;   // (the rest pads)
    cloud.near(p, [&](const auto&, const auto&) { ++near; });
    CHECK(cloud.size() > 0);
    CHECK(gathered == cloud.size());
    CHECK(near == cloud.size());
}

bool Refused(const std::string& json) {
    try {
        patina::Material::Parse(json);
    } catch (const std::runtime_error&) {
        return true;
    }
    return false;
}

void TestSameTwice() {
    patina::Mesh a = Box(0.1f), b = Box(0.1f);
    patina::Atlas atlasA, atlasB;
    const patina::Textures ta = BakeBox(atlasA, a), tb = BakeBox(atlasB, b);
    CHECK(ta.albedo.width > 0 && ta.albedo.height > 0);
    CHECK(ta.albedo.rgba == tb.albedo.rgba);
    CHECK(ta.pbr.rgba == tb.pbr.rgba);
    CHECK(ta.pbr.width == ta.albedo.width && ta.pbr.height == ta.albedo.height);
    CHECK(atlasA.charts.size() == 6);
    CHECK(atlasA.copiedFrom.empty()); // no vertex is shared between faces

    // The edge mask (R) along a face's border is stronger than at its middle.
    const patina::Atlas::Chart& c = atlasA.charts[0];
    auto edgeAt = [&](int x, int y) { return ta.masks.rgba[(size_t(y) * ta.masks.width + x) * 4]; };
    const int midX = (c.x0 + c.x1) / 2, midY = (c.y0 + c.y1) / 2;
    CHECK(edgeAt(c.x0 + patina::kGutter + 1, midY) > edgeAt(midX, midY));
}

// A 1.5 m square, one face of shared vertices on a 0.25 m grid: tiled into
// 0.6 m charts, the vertices on the tiles' borders are copied.
void TestTiledFace() {
    patina::Mesh plane;
    const int n = 6;
    for (int j = 0; j <= n; ++j)
        for (int i = 0; i <= n; ++i) {
            patina::Vertex x;
            x.position[0] = x.uv[0] = i * 0.25f;
            x.position[1] = x.uv[1] = j * 0.25f;
            plane.vertices.push_back(x);
        }
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const uint32_t p = j * (n + 1) + i;
            plane.indices.insert(plane.indices.end(), {p, p + 1, p + n + 2, p, p + n + 2, p + n + 1});
        }
    plane.faces.push_back({0, static_cast<uint32_t>(plane.indices.size())});
    const size_t before = plane.vertices.size();
    const patina::Atlas tiled = patina::LayOut(plane, patina::Pose{}, 50);
    CHECK(tiled.charts.size() > 1);
    CHECK(!tiled.copiedFrom.empty());
    CHECK(plane.vertices.size() == before + tiled.copiedFrom.size());
    for (size_t k = 0; k < tiled.copiedFrom.size(); ++k) {
        const patina::Vertex& copy = plane.vertices[before + k];
        const patina::Vertex& source = plane.vertices[tiled.copiedFrom[k]];
        CHECK(tiled.copiedFrom[k] < before);
        CHECK(copy.position[0] == source.position[0] && copy.position[1] == source.position[1]);
    }
}

// The atlas ends where its charts do, to the 8 texels a compressed block needs at most: a strip isn't in the corner of a square.
void TestAtlasEndsAtItsCharts() {
    for (const float width : {0.02f, 0.3f, 1.0f}) {
        patina::Mesh strip;
        for (int k = 0; k < 4; ++k) {
            patina::Vertex x;
            x.position[0] = x.uv[0] = k % 2 ? width : 0;
            x.position[1] = x.uv[1] = k / 2 ? 1.0f : 0;
            strip.vertices.push_back(x);
        }
        strip.indices = {0, 1, 3, 0, 3, 2};
        strip.faces.push_back({0, 6});
        const patina::Atlas atlas = patina::LayOut(strip, patina::Pose{}, 500);
        int right = 0, top = 0;
        for (const patina::Atlas::Chart& c : atlas.charts)
            right = std::max(right, c.x1), top = std::max(top, c.y1);
        CHECK(right > 0 && int(atlas.width) >= right && int(atlas.width) < right + 8 && atlas.width % 8 == 0);
        CHECK(int(atlas.height) >= top && int(atlas.height) < top + 8 && atlas.height % 8 == 0);
    }
}

// The built-in material and its parameters.
void TestBuiltins() {
    const patina::Material* worn = patina::Material::Builtin("worn_paint");
    CHECK(worn != nullptr);
    CHECK(worn && worn->params().size() >= 6 && worn->params()[0].name == "paint" && worn->params()[0].value.size() == 3);

    // Every built-in bakes, the same twice, with a normal map if it sets a height.
    for (const std::string& name : patina::Material::Builtins()) {
        patina::Look look;
        look.material = patina::Material::Builtin(name);
        patina::Mesh m1 = Overhang(), m2 = Overhang();
        patina::Atlas a1, a2;
        const patina::Textures t1 = BakeAlone(m1, a1, look, 0.004, {}, true), t2 = BakeAlone(m2, a2, look, 0.004, {}, true);
        CHECK(t1.albedo.rgba == t2.albedo.rgba && t1.pbr.rgba == t2.pbr.rgba && t1.normal.rgba == t2.normal.rgba);
        const std::vector<patina::Stage> stages = patina::MaterialChain::Builtin(name).expanded().stages;
        const bool height = std::any_of(stages.begin(), stages.end(), [](const patina::Stage& s) {
            const auto* l = std::get_if<patina::stage::Layer>(&s.does);
            return l && !l->height.to.empty();
        });
        CHECK(height == !t1.normal.rgba.empty());
        if (t1.albedo.rgba != t2.albedo.rgba)
            std::fprintf(stderr, "  %s bakes differently twice\n", name.c_str());
    }
    CHECK(patina::Material::Builtins().size() >= 7);
}

// What a material may not say.
void TestRefusals() {
    CHECK(!Refused(R"j({"params": {"k": 0.5}, "let": {"a": "smooth(0, 1, convex) * $k"}, "layers": [{"albedo": "a"}]})j"));
    CHECK(Refused(R"j({"layers": [{"albedo": "nosuch(1)"}]})j"));        // a function
    CHECK(Refused(R"j({"layers": [{"albedo": "nosuchmap"}]})j"));        // a name
    CHECK(Refused(R"j({"layers": [{"albedo": "$nosuch"}]})j"));          // a parameter
    CHECK(Refused(R"j({"layers": [{"roughness": "position"}]})j"));      // a vector for a number
    CHECK(Refused(R"j({"layers": [{"albedo": "1 +"}]})j"));              // syntax
    CHECK(Refused(R"j({"let": {"s": "specks(0.01, 1, 2)"}})j"));         // a pair, one name
    CHECK(Refused(R"j({"layers": [{"albedo": {"to": 1}}]})j"));          // no mask
    CHECK(Refused(R"j({"layers": [{"colour": 1}]})j"));                  // a channel
    CHECK(Refused(R"j({"generators": [{"type": "scratches", "name": "s", "amount": "convex"}]})j")); // per texel, once
}

// A flat material: its numbers come out as they are, a parameter overridden.
void TestParameters() {
    const patina::Material flat = patina::Material::Parse(
        R"j({"params": {"r": 0.2, "c": [0.5, 0.5, 0.5]}, "layers": [{"albedo": "$c", "roughness": "$r", "metalness": 1}]})j");
    patina::Look look;
    look.material = &flat;
    look.params["r"] = {0.6};
    patina::Mesh c1 = Box(0.1f);
    patina::Atlas atlasC;
    const patina::Textures tc = BakeBox(atlasC, c1, look);
    const size_t mid = (size_t(atlasC.charts[0].y0 + atlasC.charts[0].y1) / 2 * tc.albedo.width +
                        (atlasC.charts[0].x0 + atlasC.charts[0].x1) / 2) * 4;
    const size_t midPbr = mid;
    CHECK(tc.albedo.rgba[mid] == 188); // linear 0.5, as sRGB
    CHECK(tc.pbr.rgba[midPbr + 1] == 153 && tc.pbr.rgba[midPbr + 2] == 255);
    look.params["r"] = {0.6, 0.6};
    bool threw = false;
    try {
        BakeBox(atlasC, c1, look);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
}

// uv: the distance over the face (the box's UVs run 0..0.1 m), so across a
// chart's middle row it rises from about 0 to 0.1, 0.05 at its middle.
void TestFaceUV() {
    const patina::Material uvRamp = patina::Material::Parse(
        R"j({"layers": [{"albedo": 0.5, "roughness": "uv.u * 10", "metalness": "uv.v * 10"}]})j");
    patina::Look look;
    look.material = &uvRamp;
    patina::Mesh c2 = Box(0.1f);
    patina::Atlas atlasU;
    const patina::Textures tu = BakeBox(atlasU, c2, look);
    const patina::Atlas::Chart& cu = atlasU.charts[0];
    // (the chart may lie turned in the atlas: u along its x, or a quarter turn on, along its y)
    const bool quarter = std::abs(std::remainder(cu.angle, 3.141592653589793)) > 0.785;
    auto at = [&](int along, int channel) {
        const int x = quarter ? (cu.x0 + cu.x1) / 2 : along, y = quarter ? along : (cu.y0 + cu.y1) / 2;
        return tu.pbr.rgba[(size_t(y) * tu.pbr.width + x) * 4 + channel];
    };
    const int lo = (quarter ? cu.y0 : cu.x0) + patina::kPadding, hi = (quarter ? cu.y1 : cu.x1) - patina::kPadding - 1;
    const int u0 = at(lo, 1), u1 = at(hi, 1);
    CHECK(std::min(u0, u1) < 8 && std::max(u0, u1) > 247);
    CHECK(std::abs(at((lo + hi) / 2, 1) - 128) < 8);
    CHECK(std::abs(at((lo + hi) / 2, 2) - 128) < 8);
    CHECK(Refused(R"j({"layers": [{"roughness": "uv.z"}]})j"));        // uv has u and v
}

// Exposure: the floor is open to the sky beside the roof and shut in under
// it; the roof's underside never sees the sky; all round (ambient
// occlusion) the floor under the roof is darker than beside it; facing.
void TestExposure() {
    const patina::Material exposed = patina::Material::Parse(R"j({
        "generators": [
            {"type": "exposure", "name": "sky", "direction": "up", "cone": 20, "reach": 2, "rays": 48},
            {"type": "exposure", "name": "ao", "direction": "normal", "reach": 0.3, "rays": 48},
            {"type": "facing", "name": "facing", "direction": "up"}
        ],
        "let": {"s": "sky", "a": "ao", "f": "facing * 0.5 + 0.5"},
        "layers": [{"albedo": 0.5}],
        "debug": ["s", "a", "f"]
    })j");
    CHECK(exposed.reach() == 2);
    CHECK(patina::Material::Builtin("worn_paint")->reach() == 0.6f); // its dust looks 0.6 m up
    patina::Mesh mesh = Overhang();
    const patina::Pose pose;
    const patina::Atlas atlas = patina::LayOut(mesh, pose, 1 / 0.004);
    patina::PointCloud scene(0.03);
    scene.add(mesh, pose, 0.004, 0x9000);
    scene.build();
    patina::Occluders occluders;
    occluders.add(mesh, pose);
    occluders.build();
    CHECK(occluders.size() == 4);
    patina::Look look;
    look.material = &exposed;
    const patina::Textures t = patina::Bake(mesh, atlas, pose, look, scene, {}, {.occluders = &occluders});
    // per chart's inside: the share of texels open to the sky (R > 0.9),
    // shut (R < 0.1), the mean all-round openness (G) and facing (B)
    for (const patina::Atlas::Chart& c : atlas.charts) {
        const bool floor = c.triangles.front() < 6;
        int n = 0, open = 0, shut = 0;
        double ao = 0, facing = 0, aoOpen = 0, aoShut = 0;
        for (int y = c.y0 + patina::kGutter + 1; y < c.y1 - patina::kGutter - 1; ++y)
            for (int x = c.x0 + patina::kGutter + 1; x < c.x1 - patina::kGutter - 1; ++x) {
                const uint8_t* px = &t.masks.rgba[(size_t(y) * t.masks.width + x) * 4];
                ++n;
                ao += px[1] / 255.0;
                facing += px[2] / 255.0;
                if (px[0] > 230) { ++open; aoOpen += px[1] / 255.0; }
                if (px[0] < 25) { ++shut; aoShut += px[1] / 255.0; }
            }
        CHECK(n > 100);
        if (floor) {
            // half under the roof, less where the cone sees past its edge
            CHECK(open > n * 0.35 && open < n * 0.55);
            CHECK(shut > n * 0.35 && shut < n * 0.5);
            CHECK(aoShut / shut < aoOpen / open - 0.3);
            CHECK(facing / n > 0.99);
        } else {
            CHECK(shut == n);
            CHECK(facing / n < 0.01);
            CHECK(ao / n < 0.6); // the floor 5 cm below
        }
    }
    // the same with nothing to hit: open wherever the rays leave the surface
    const patina::Textures u = patina::Bake(mesh, atlas, pose, look, scene, {});
    const patina::Textures again = patina::Bake(mesh, atlas, pose, look, scene, {}, {.occluders = &occluders});
    CHECK(again.masks.rgba == t.masks.rgba);
    CHECK(u.masks.rgba != t.masks.rgba);
}

// Flow: water runs down the wall, more of it lower down, and pools on the
// floor, most at the wall's foot.
void TestFlow() {
    const patina::Material rainy = patina::Material::Parse(R"j({
        "generators": [{"type": "flow", "name": "rain", "source": 1, "seeds": 0.25, "length": 0.3}],
        "let": {"w": "rain", "d": "rainDeposit", "where": "(position.y + position.z) * 4"},
        "layers": [{"albedo": 0.5}],
        "debug": ["w", "d", "where"]
    })j");
    CHECK(rainy.reach() == 0.3f);
    patina::Mesh mesh = WallOnFloor();
    patina::Look look;
    look.material = &rainy;
    patina::Mesh sameMesh = mesh;
    patina::Atlas atlas, sameAtlas;
    const patina::Textures t = BakeAlone(mesh, atlas, look, 0.002, {}, true), again = BakeAlone(sameMesh, sameAtlas, look, 0.002, {}, true);
    CHECK(again.masks.rgba == t.masks.rgba);
    // per chart: the mean wet (R) and deposit (G) near the corner (its
    // nearest tenth) and far from it (its farthest half); B: height up the
    // wall, distance out on the floor
    for (const patina::Atlas::Chart& c : atlas.charts) {
        const bool wall = c.triangles.front() < 6;
        double sum[2][2] = {{0, 0}, {0, 0}};
        int n[2] = {0, 0};
        for (int y = c.y0 + patina::kGutter; y < c.y1 - patina::kGutter; ++y)
            for (int x = c.x0 + patina::kGutter; x < c.x1 - patina::kGutter; ++x) {
                const uint8_t* px = &t.masks.rgba[(size_t(y) * t.masks.width + x) * 4];
                const double where = px[2] / 255.0 / 0.8; // 0 at the corner, 1 at the far edge
                const int band = where < 0.1 ? 0 : where > 0.5 ? 1 : -1;
                if (band < 0)
                    continue;
                sum[band][0] += px[0] / 255.0;
                sum[band][1] += px[1] / 255.0;
                ++n[band];
            }
        CHECK(n[0] > 100 && n[1] > 100);
        const double wetNear = sum[0][0] / n[0], wetFar = sum[1][0] / n[1];
        const double depNear = sum[0][1] / n[0], depFar = sum[1][1] / n[1];
        if (wall) {
            CHECK(wetNear > wetFar * 1.5); // the foot of the wall carries what ran down from above
            CHECK(wetNear > 0.2);
        } else {
            CHECK(wetNear < 0.01 && wetFar < 0.01); // level: the drops stop where they land
            CHECK(depNear > depFar * 1.5);         // and the wall's water pools at its foot
        }
    }
}

// Flecks and blur, on the wall (B: its height, 0..0.2 m as 0..0.8).
void TestFlecksAndBlur() {
    auto bakeWall = [](const char* json, patina::Atlas& atlas) {
        const patina::Material material = patina::Material::Parse(json);
        patina::Mesh mesh = WallOnFloor();
        patina::Look look;
        look.material = &material;
        return BakeAlone(mesh, atlas, look, 0.001);
    };
    auto wallChart = [](const patina::Atlas& atlas) -> const patina::Atlas::Chart& {
        for (const patina::Atlas::Chart& c : atlas.charts)
            if (c.triangles.front() < 6)
                return c;
        return atlas.charts.front();
    };
    // the share of the wall's texels covered (R > half), and of covered
    // pairs of neighbours across the height (along the chart's axis B
    // changes least) against along it
    struct Cover { double share, acrossPairs, alongPairs; };
    auto cover = [&](const patina::Textures& t, const patina::Atlas& atlas) {
        const patina::Atlas::Chart& c = wallChart(atlas);
        const uint32_t W = t.masks.width;
        auto px = [&](int x, int y) { return &t.masks.rgba[(size_t(y) * W + x) * 4]; };
        const int x0 = c.x0 + patina::kGutter, x1 = c.x1 - patina::kGutter, y0 = c.y0 + patina::kGutter, y1 = c.y1 - patina::kGutter;
        const bool heightAlongX = std::abs(px(x1 - 2, (y0 + y1) / 2)[2] - px(x0 + 1, (y0 + y1) / 2)[2]) >
                                  std::abs(px((x0 + x1) / 2, y1 - 2)[2] - px((x0 + x1) / 2, y0 + 1)[2]);
        int n = 0, on = 0, pairsX = 0, pairsY = 0;
        for (int y = y0; y < y1 - 1; ++y)
            for (int x = x0; x < x1 - 1; ++x) {
                ++n;
                const bool a = px(x, y)[0] > 127;
                on += a;
                pairsX += a && px(x + 1, y)[0] > 127;
                pairsY += a && px(x, y + 1)[0] > 127;
            }
        return Cover{double(on) / n, double(heightAlongX ? pairsY : pairsX), double(heightAlongX ? pairsX : pairsY)};
    };
    patina::Atlas atlas;
    const char* round = R"j({"generators": [{"type": "flecks", "name": "f", "amount": 0.5, "size": [0.002, 0.006]}],
        "let": {"v": "f", "h": "position.y * 4"}, "layers": [{"albedo": 0.5}], "debug": ["v", "v", "h"]})j";
    const patina::Textures a = bakeWall(round, atlas), b = bakeWall(round, atlas);
    CHECK(a.masks.rgba == b.masks.rgba);
    const Cover ca = cover(a, atlas);
    CHECK(ca.share > 0.02 && ca.share < 0.5);
    CHECK(ca.alongPairs < ca.acrossPairs * 1.3 && ca.acrossPairs < ca.alongPairs * 1.3); // round
    const Cover none = cover(bakeWall(R"j({"generators": [{"type": "flecks", "name": "f", "amount": 0.5, "density": 0}],
        "let": {"v": "f", "h": "position.y * 4"}, "layers": [{"albedo": 0.5}], "debug": ["v", "v", "h"]})j", atlas), atlas);
    CHECK(none.share == 0);
    const Cover smeared = cover(bakeWall(R"j({"generators": [{"type": "flecks", "name": "f", "amount": 0.5,
        "size": [0.002, 0.006], "smear": 2, "direction": [0, -1, 0]}],
        "let": {"v": "f", "h": "position.y * 4"}, "layers": [{"albedo": 0.5}], "debug": ["v", "v", "h"]})j", atlas), atlas);
    CHECK(smeared.share > ca.share * 1.5);
    CHECK(smeared.alongPairs > smeared.acrossPairs * 1.2); // drawn out down the wall

    // a step at 10 cm up the wall, blurred over 1 cm
    const patina::Textures bl = bakeWall(R"j({"generators": [{"type": "blur", "name": "b", "radius": 0.01,
        "source": "smooth(0.0999, 0.1001, position.y)"}],
        "let": {"v": "b", "h": "position.y * 4"}, "layers": [{"albedo": 0.5}], "debug": ["v", "v", "h"]})j", atlas);
    const patina::Atlas::Chart& c = wallChart(atlas);
    double low = 0, mid = 0, high = 0;
    int nl = 0, nm = 0, nh = 0;
    for (int y = c.y0 + patina::kGutter; y < c.y1 - patina::kGutter; ++y)
        for (int x = c.x0 + patina::kGutter; x < c.x1 - patina::kGutter; ++x) {
            const uint8_t* px = &bl.masks.rgba[(size_t(y) * bl.masks.width + x) * 4];
            const double height = px[2] / 255.0 / 4;
            if (height > 0.03 && height < 0.085) { low += px[0] / 255.0; ++nl; }
            if (height > 0.097 && height < 0.103) { mid += px[0] / 255.0; ++nm; }
            if (height > 0.115 && height < 0.17) { high += px[0] / 255.0; ++nh; }
        }
    CHECK(nl > 100 && nm > 100 && nh > 100);
    CHECK(low / nl < 0.02 && high / nh > 0.98);
    CHECK(mid / nm > 0.35 && mid / nm < 0.65);
    // The step blurred over 3 cm, from squares of texels: what the blur is of, added up over its cone, at every height.
    const patina::Textures wide = bakeWall(R"j({"generators": [{"type": "blur", "name": "b", "radius": 0.03,
        "source": "smooth(0.0999, 0.1001, position.y)"}],
        "let": {"v": "b", "h": "(position.y - 0.06) * 12.5"}, "layers": [{"albedo": 0.5}], "debug": ["v", "v", "h"]})j", atlas);
    const auto shareOver = [](double up) {   // of the cone round a point `up` radii over the step
        double over = 0, all = 0;
        for (double y = -0.995; y < 1; y += 0.01)
            for (double x = -0.995; x < 1; x += 0.01)
                if (const double w = 1 - std::hypot(x, y); w > 0)
                    all += w, over += y > -up ? w : 0;
        return over / all;
    };
    double shares[61], worst = 0;
    for (int i = 0; i <= 60; ++i)
        shares[i] = shareOver((i - 30) / 30.0);
    const patina::Atlas::Chart& w = wallChart(atlas);
    for (int y = w.y0 + patina::kGutter; y < w.y1 - patina::kGutter; ++y)
        for (int x = w.x0 + patina::kGutter; x < w.x1 - patina::kGutter; ++x) {
            const uint8_t* px = &wide.masks.rgba[(size_t(y) * wide.masks.width + x) * 4];
            const double at = px[2] / 255.0 / 12.5 * 1000 - 10;   // mm over 7 cm
            if (px[2] && px[2] < 255 && at > 0 && at < 60)
                worst = std::max(worst, std::abs(px[0] / 255.0 - std::lerp(shares[int(at)], shares[int(at) + 1], at - int(at))));
        }
    CHECK(worst > 0 && worst < 0.03);
    CHECK(Refused(R"j({"generators": [{"type": "flecks", "name": "f", "size": [0.004, 0.002]}]})j"));
    CHECK(Refused(R"j({"generators": [{"type": "flecks", "name": "f", "direction": "up"}]})j")); // no smear
    CHECK(Refused(R"j({"generators": [{"type": "flecks", "name": "f", "smear": 1}]})j"));       // no direction
    CHECK(Refused(R"j({"generators": [{"type": "blur", "name": "b", "radius": 0.01}]})j"));     // no source
    CHECK(Refused(R"j({"generators": [{"type": "flow", "name": "f", "length": 0}]})j"));
    CHECK(Refused(R"j({"generators": [{"type": "flow", "name": "f", "direction": "normal"}]})j"));
    CHECK(Refused(R"j({"generators": [{"type": "exposure", "name": "e"}]})j"));                         // no direction
    CHECK(Refused(R"j({"generators": [{"type": "exposure", "name": "e", "direction": "down"}]})j"));    // which?
    CHECK(Refused(R"j({"generators": [{"type": "exposure", "name": "e", "direction": "up", "cone": 120}]})j"));
    CHECK(Refused(R"j({"generators": [{"type": "facing", "name": "f", "direction": "normal"}]})j"));
    CHECK(Refused(R"j({"generators": [{"type": "facing", "name": "f", "direction": "up", "rays": 4}]})j"));
}

// A box as the C API takes it.
struct BoxPart {
    const patina::Mesh box = Box(0.1f);
    std::vector<float> positions, normals, uvs;
    std::vector<uint32_t> faces;
    PatinaMeshDesc mesh{};

    BoxPart() {
        for (const patina::Vertex& v : box.vertices) {
            positions.insert(positions.end(), v.position, v.position + 3);
            normals.insert(normals.end(), v.normal, v.normal + 3);
            uvs.insert(uvs.end(), v.uv, v.uv + 2);
        }
        for (const auto& f : box.faces)
            faces.push_back(f.firstIndex), faces.push_back(f.indexCount);
        mesh = {positions.data(), normals.data(), uvs.data(), uint32_t(box.vertices.size()),
                box.indices.data(), uint32_t(box.indices.size()), faces.data(), uint32_t(faces.size() / 2)};
    }
    BoxPart(const BoxPart&) = delete;

    PatinaBaked* intrinsic(const char* name, const PatinaPose& pose, double contactX, std::string* key) const {
        const PatinaContact c{{contactX, 0, 0}, 0.05, 1};
        const double weathering[9] = {0, 0, 1, 1, 0, 0, 0, 1, 0};
        PatinaPartDesc part{};
        part.name = name;
        part.mesh = mesh;
        part.pose = pose;
        part.smart = R"j({"material": "worn_paint"})j";
        part.contacts = &c;
        part.contactCount = 1;
        part.weathering = weathering;
        part.mode = PATINA_INTRINSIC;
        char k[65] = "", error[256] = "";
        if (patina_part_key(&part, k, error, sizeof error))
            *key = k;
        PatinaBaked* baked = patina_bake_part(&part, error, sizeof error);
        if (!baked)
            std::fprintf(stderr, "patina_bake_part: %s\n", error);
        return baked;
    }
};

bool Same(const PatinaBaked* x, const PatinaBaked* y, int kind) {
    const PatinaImage ix = patina_baked_image(x, kind), iy = patina_baked_image(y, kind);
    if (ix.width != iy.width || ix.height != iy.height || !ix.rgba != !iy.rgba)
        return false;
    return !ix.rgba || std::memcmp(ix.rgba, iy.rgba, size_t(ix.width) * ix.height * 4) == 0;
}

// Keys: the same part, the same key; a contact near enough to reach it
// changes it, one far away doesn't; moving the part changes it.
void TestKeys() {
    const BoxPart boxPart;
    const PatinaMeshDesc& mesh = boxPart.mesh;
    auto keyWith = [&](double contactX, double partX = 0) {
        const PatinaContact c{{contactX, 0, 0}, 0.05, 1};
        PatinaPartDesc part{};
        part.name = "box";
        part.mesh = mesh;
        part.pose = {{1, 0, 0, 0, 1, 0, 0, 0, 1}, 1, {partX, 0, 0}};
        part.smart = R"j({"material": "worn_paint"})j";
        part.contacts = &c;
        part.contactCount = 1;
        char key[65] = "", error[256] = "";
        const int ok = patina_part_key(&part, key, error, sizeof error);
        if (!ok)
            std::fprintf(stderr, "patina_part_key: %s\n", error);
        return ok ? std::string(key) : std::string();
    };
    const std::string near = keyWith(0.09), far = keyWith(5), farther = keyWith(6);
    CHECK(near.size() == 64 && near == keyWith(0.09));
    CHECK(near != keyWith(0.095));
    CHECK(near != far && far == farther);
    CHECK(far != keyWith(5, 0.01));

    // A summary of the mesh gives the same key without it (C API 4), and
    // refuses a part posed elsewhere than summarised.
    auto summarisedWith = [&](double contactX, double partX, double summaryX) {
        const PatinaContact c{{contactX, 0, 0}, 0.05, 1};
        PatinaPartDesc part{};
        part.name = "box";
        part.pose = {{1, 0, 0, 0, 1, 0, 0, 0, 1}, 1, {partX, 0, 0}};
        part.smart = R"j({"material": "worn_paint"})j";
        part.contacts = &c;
        part.contactCount = 1;
        const PatinaPose at{{1, 0, 0, 0, 1, 0, 0, 0, 1}, 1, {summaryX, 0, 0}};
        PatinaMeshSummary summary{};
        char key[65] = "", error[256] = "";
        if (!patina_mesh_summary(&mesh, &at, &summary, error, sizeof error))
            return std::string("no summary: ") + error;
        return patina_part_key_summarised(&part, &summary, key, error, sizeof error) ? std::string(key) : std::string();
    };
    CHECK(summarisedWith(0.09, 0, 0) == near);
    CHECK(summarisedWith(5, 0, 0) == far);
    CHECK(summarisedWith(5, 0.01, 0.01) == keyWith(5, 0.01));
    CHECK(summarisedWith(5, 0.01, 0).empty());
}

// What can't be baked: told so, and given no key.
void TestRefusedParts() {
    const BoxPart boxPart;
    const PatinaMeshDesc& mesh = boxPart.mesh;
    const PatinaContact c{{0, 0, 0}, 0.05, 1};
    std::vector<float> broken = boxPart.positions;
    broken[4] = std::nanf("");
    auto refused = [&](auto&& change) {
        PatinaPartDesc part{};
        part.name = "box";
        part.mesh = mesh;
        part.pose = {{1, 0, 0, 0, 1, 0, 0, 0, 1}, 1, {0, 0, 0}};
        part.smart = R"j({"material": "worn_paint", "texel": 0.01})j";
        change(part);
        char key[65] = "", error[256] = "";
        const bool keyed = patina_part_key(&part, key, error, sizeof error);
        PatinaBaked* baked = patina_bake_part(&part, error, sizeof error);
        patina_baked_free(baked);
        return !keyed && !baked && error[0];
    };
    CHECK(!refused([](PatinaPartDesc&) { }));
    CHECK(refused([](PatinaPartDesc& p) { p.mesh.faces = nullptr; }));
    CHECK(refused([&](PatinaPartDesc& p) { p.mesh.positions = broken.data(); }));
    CHECK(refused([](PatinaPartDesc& p) { p.contactCount = 1; }));
    CHECK(refused([](PatinaPartDesc& p) { p.pose.scale = 0; }));
    CHECK(refused([](PatinaPartDesc& p) { p.mode = 9; }));
    CHECK(!refused([&](PatinaPartDesc& p) { p.contacts = &c, p.contactCount = 1; }));
    for (const char* smart : {R"j({"texel": 0})j", R"j({"texel": -0.001})j", R"j({"texel": "fine"})j", R"j({"nosuch": 1})j",
                              R"j({"paint": ["a", "b", "c"]})j"})
        CHECK(refused([&](PatinaPartDesc& p) { p.smart = smart; }));
}

// The intrinsic bake (C API 5): the same key and the same texels for an
// identical part whatever its name, turn, place, contacts and weather.
void TestIntrinsicBake() {
    const BoxPart boxPart;
    std::string ka, kb, kc;
    PatinaBaked* a = boxPart.intrinsic("box_a", {{1, 0, 0, 0, 1, 0, 0, 0, 1}, 1, {0, 0, 0}}, 0.09, &ka);
    PatinaBaked* b = boxPart.intrinsic("box_b", {{0, -1, 0, 1, 0, 0, 0, 0, 1}, 1, {3.2, -1.5, 7}}, 5, &kb);
    PatinaBaked* c = boxPart.intrinsic("box_c", {{1, 0, 0, 0, 1, 0, 0, 0, 1}, 1.5, {0, 0, 0}}, 5, &kc);
    CHECK(a && b && c);
    CHECK(ka.size() == 64 && ka == kb && ka != kc);
    if (a && b) {
        CHECK(patina_baked_vertex_count(a) == patina_baked_vertex_count(b));
        CHECK(std::memcmp(patina_baked_uvs(a), patina_baked_uvs(b), patina_baked_vertex_count(a) * 2 * sizeof(float)) == 0);
        for (int kind = PATINA_ALBEDO; kind <= PATINA_NORMAL; ++kind) {
            const PatinaImage ia = patina_baked_image(a, kind), ib = patina_baked_image(b, kind);
            CHECK(ia.width == ib.width && ia.height == ib.height && !ia.rgba == !ib.rgba);
            if (ia.rgba && ib.rgba && ia.width == ib.width && ia.height == ib.height)
                CHECK(std::memcmp(ia.rgba, ib.rgba, size_t(ia.width) * ia.height * 4) == 0);
        }
    }
    patina_baked_free(a);
    patina_baked_free(b);
    patina_baked_free(c);
}

// The wear split (C API 6): its intrinsic textures are the intrinsic bake's, byte for byte; the
// variant only where a contact reaches; the dust mask on the top only; a copy turned with its
// weather turned alike shares key and bytes.
void TestWearSplit() {
    const BoxPart boxPart;
    const PatinaMeshDesc& mesh = boxPart.mesh;
    auto split = [&](const PatinaPose& pose, double contactX, const double* weathering, std::string* key) {
        const PatinaContact c{{contactX, 0, 0}, 0.05, 1};
        PatinaPartDesc part{};
        part.name = "box_split";
        part.mesh = mesh;
        part.pose = pose;
        part.smart = R"j({"material": "worn_paint"})j";
        part.contacts = &c;
        part.contactCount = 1;
        part.weathering = weathering;
        part.mode = PATINA_SPLIT;
        char k[65] = "", error[256] = "";
        if (patina_part_key(&part, k, error, sizeof error))
            *key = k;
        PatinaBaked* baked = patina_bake_part(&part, error, sizeof error);
        if (!baked)
            std::fprintf(stderr, "patina_bake_part (split): %s\n", error);
        return baked;
    };
    const double up[9] = {0, 1, 0, 0, 1, 0, 0, 1, 0};
    std::string kf, kn, kt, ki;
    PatinaBaked* intr = boxPart.intrinsic("box_i", {{1, 0, 0, 0, 1, 0, 0, 0, 1}, 1, {0, 0, 0}}, 5, &ki);
    PatinaBaked* sFar = split({{1, 0, 0, 0, 1, 0, 0, 0, 1}, 1, {0, 0, 0}}, 5, up, &kf);
    PatinaBaked* sNear = split({{1, 0, 0, 0, 1, 0, 0, 0, 1}, 1, {0, 0, 0}}, 0.09, up, &kn);
    // turned 90 degrees about z (x -> y), the weather turned with it: the part sees the same
    const double upTurned[9] = {-1, 0, 0, -1, 0, 0, -1, 0, 0};
    PatinaBaked* turned = split({{0, -1, 0, 1, 0, 0, 0, 0, 1}, 1, {2, 3, 4}}, 50, upTurned, &kt);
    CHECK(intr && sFar && sNear && turned);
    if (intr && sFar && sNear && turned) {
        for (int kind = PATINA_ALBEDO; kind <= PATINA_NORMAL; ++kind) {
            CHECK(Same(intr, sFar, kind));
            CHECK(Same(intr, sNear, kind));
        }
        CHECK(!patina_baked_image(sFar, PATINA_VARIANT_ALBEDO).rgba);
        CHECK(patina_baked_image(sNear, PATINA_VARIANT_ALBEDO).rgba != nullptr);
        const PatinaImage dust = patina_baked_image(sFar, PATINA_PLACEMENT_MASK);
        const PatinaImage albedo = patina_baked_image(sFar, PATINA_ALBEDO);
        CHECK(dust.rgba && dust.width * 2 == albedo.width && dust.height * 2 == albedo.height);
        if (dust.rgba) {
            uint8_t top = 0;
            size_t zero = 0;
            for (size_t i = 0; i < size_t(dust.width) * dust.height; ++i)
                top = std::max(top, dust.rgba[i * 4]), zero += dust.rgba[i * 4] == 0;
            CHECK(top > 200);                                        // the open top, dusty
            CHECK(zero > size_t(dust.width) * dust.height / 2);      // the sides and the bottom, clean
        }
        // the noise in the albedo's alpha: not all 255
        bool varied = false;
        for (size_t i = 0; i < size_t(albedo.width) * albedo.height && !varied; ++i)
            varied = albedo.rgba[i * 4 + 3] != 255;
        CHECK(varied);
        CHECK(kt == kf && kt != kn && kf != ki);
        for (int kind = PATINA_ALBEDO; kind <= PATINA_PLACEMENT_MASK; ++kind)
            CHECK(Same(sFar, turned, kind));
        PatinaMaskLook look{};
        CHECK(patina_mask_look(R"j({"material": "worn_paint"})j", nullptr, &look) == 1 && look.noiseMax > 1 &&
              look.weight[0] > 0);
        CHECK(patina_mask_look(R"j({"material": "bare_metal"})j", nullptr, &look) == 0);
    }
    for (PatinaBaked* p : {intr, sFar, sNear, turned})
        patina_baked_free(p);
}

// A flow drawn the part's own way (frame "part"): intrinsic, so SPLIT's intrinsic bytes are
// INTRINSIC's (it was zeroed as placed once)
void TestPartFrameFlow() {
    const BoxPart boxPart;
    const PatinaMeshDesc& mesh = boxPart.mesh;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "patina_test_partflow";
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "part_flow.json") << R"j({
  "name": "part_flow",
  "generators": [
{"type": "flow", "name": "gas", "source": "0.5", "direction": [0, -1, 0], "frame": "part",
 "seeds": 0.5, "length": 0.6, "meander": 0.15, "width": 0.01, "spread": 0.01}
  ],
  "layers": [
{"name": "base", "albedo": "0.2", "roughness": 0.7},
{"name": "streaks", "albedo": {"to": "0.8", "mask": "gas"}, "roughness": {"to": 0.3, "mask": "gasDeposit"}}
  ]
})j";
    const std::string dirString = dir.string();
    auto bake = [&](int mode) {
        PatinaPartDesc part{};
        part.name = "box_flow";
        part.mesh = mesh;
        part.pose = {{1, 0, 0, 0, 1, 0, 0, 0, 1}, 1, {0, 0, 0}};
        part.smart = R"j({"material": "part_flow.json"})j";
        part.materialDir = dirString.c_str();
        part.mode = mode;
        char error[256] = "";
        PatinaBaked* baked = patina_bake_part(&part, error, sizeof error);
        if (!baked)
            std::fprintf(stderr, "patina_bake_part (part flow): %s\n", error);
        return baked;
    };
    PatinaBaked* fi = bake(PATINA_INTRINSIC);
    PatinaBaked* fs = bake(PATINA_SPLIT);
    CHECK(fi && fs);
    if (fi && fs) {
        CHECK(Same(fi, fs, PATINA_ALBEDO));
        CHECK(Same(fi, fs, PATINA_PBR));
        CHECK(!patina_baked_image(fs, PATINA_VARIANT_ALBEDO).rgba);
    }
    patina_baked_free(fi);
    patina_baked_free(fs);
}

} // namespace

int main() {
    TestStock();
    TestSharedKey();
    TestSameTwice();
    TestTiledFace();
    TestAtlasEndsAtItsCharts();
    TestBuiltins();
    TestRefusals();
    TestParameters();
    TestFaceUV();
    TestExposure();
    TestFlow();
    TestFlecksAndBlur();
    TestKeys();
    TestRefusedParts();
    TestIntrinsicBake();
    TestWearSplit();
    TestPartFrameFlow();
    patina_shutdown();

    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All bake checks passed\n");
    return 0;
}
