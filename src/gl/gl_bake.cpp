#include "gl_bake.hpp"

#include "../bake_inputs.hpp"
#include "../generators.hpp"
#include "../gpu/spirv_graph.hpp"
#include "../texelgrid.hpp"
#include "drawing.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <format>
#include <set>

namespace patina::gl {

using namespace detail;

namespace {

using Four = std::array<float, 4>;
std::atomic<uint64_t> s_bakes{0}, s_reads{0};

// Points by the cell they lie in, as cells.glsl looks them up.
struct Buckets {
    std::vector<uint32_t> ends;
    std::vector<Four> points;     // and its number; these and the normals: whole rows of a list, those past the last any
    std::vector<Vec3> normals;
    float perCell = 0;
    size_t buckets = 0;
    std::vector<uint32_t> of, next, order;
};
// Of the thread that has the context, kept for the next: fresh memory for so many takes longer than what is done with it.
thread_local Buckets s_buckets;

// n of them: at(i) gives a point's place, its number and its normal, or false.
template <class F>
Buckets& BucketsOf(size_t n, float radius, F&& at) {
    Buckets& out = s_buckets;
    out.perCell = shared::PerCell(radius);
    size_t buckets = 16;
    while (buckets < n)
        buckets *= 2;
    out.of.resize(n);
    ParallelBlocks(n, 32768, [&](size_t from, size_t to) {
        for (size_t i = from; i < to; ++i) {
            Four p, nrm;
            out.of[i] = 0xffffffffu;
            if (at(i, p, nrm)) {
                const Vec3 c = shared::floor(Vec3(p[0], p[1], p[2]) * out.perCell);
                out.of[i] = shared::BucketOf(int(c.x), int(c.y), int(c.z), static_cast<uint32_t>(buckets - 1));
            }
        }
    });
    out.buckets = buckets;
    out.ends.assign(WholeRows(buckets), 0);
    for (size_t i = 0; i < n; ++i)
        if (out.of[i] != 0xffffffffu)
            ++out.ends[out.of[i]];
    uint32_t total = 0;
    out.next.resize(buckets);
    for (size_t b = 0; b < buckets; ++b)
        out.next[b] = total, out.ends[b] = total += out.ends[b];
    out.order.resize(total);
    for (size_t i = 0; i < n; ++i)
        if (out.of[i] != 0xffffffffu)
            out.order[out.next[out.of[i]]++] = static_cast<uint32_t>(i);
    out.points.resize(WholeRows(total)), out.normals.resize(WholeRows(total));
    ParallelBlocks(total, 32768, [&](size_t from, size_t to) {
        for (size_t k = from; k < to; ++k) {
            Four normal{};
            at(out.order[k], out.points[k], normal), out.normals[k] = {normal[0], normal[1], normal[2]};
        }
    });
    return out;
}

class GlBake : Drawing {
public:
    GlBake(Context& context, const Input& input)
      : Drawing(context), in(input), W(static_cast<int>(in.surface.width)), H(static_cast<int>(in.surface.height)) {
        if (W > g.maxSize || H > g.maxSize)
            throw Failed(std::format("a texture of {} x {}", W, H));
    }

    Baked bake() {
        const gpu::ShaderText look = gpu::WriteMaterialText(
            in.m, {.detailed = in.detailed, .fine = in.fine, .masked = in.masked, .height = in.height, .light = in.light}, in.params);
        lap("before");   // (the card's, with what it was still at)
        placeMaps(look.maps);
        lap("maps");
        uploadLists();
        lap("lists");
        drawTexels();
        lap("texels");
        for (size_t i = 0; i < in.plan.stages.size(); ++i)
            if (m_drawn[i]) {
                draw(in.plan.stages[i]);
                lap(in.plan.stages[i].name);
            }
        placeImages();
        drawLook(look);
        Baked out = readBack();
        lap("read back");
        return out;
    }

private:
    // (PATINA_STAGE_TIMES: the card is waited for after each stage, so that its time is its own)
    void lap(const std::string& stage) {
        if (!m_timer.on)
            return;
        if (g.Finish)
            g.Finish();
        m_timer.lap("gl." + stage);
    }

    // (its time is told by itself)
    const SurfaceMaps& traced() {
        const SurfaceMaps& texels = in.traced();
        m_timer.last = std::chrono::steady_clock::now();
        return texels;
    }

    // A program to draw with, with what they all read.
    void use(Context::Program& program) {
        start(program);
        set("tPosition", m_position), set("tNormal", m_normal), set("tUv", m_uv), set("tMaps", m_maps), set("tCharts", m_charts);
        if (m_images.id)
            set("tImages", m_images);
        set("P.width", in.surface.width), set("P.height2", in.surface.height);
        set("P.split", uint32_t(in.options.split)), set("P.samples", uint32_t(in.m.samples)), set("P.maskOn", uint32_t(in.m.mask.on));
        set("P.seed", in.seed), set("P.texel", in.surface.texel);
        g.Uniform1fv(uniform("P.wide[0]"), 3, in.surface.wide);
        const BakeOptions::Tile& tile = in.options.tile;
        set("P.tile", tile.metres), set("P.tilePixels", tile.pixels), set("P.tileMargin", tile.margin), set("P.tileImages", tile.images), set("P.tileFacing", static_cast<uint32_t>(tile.facing));
    }
    void use(const std::string& defines, std::vector<Part> own) { use(g.program(defines, {}, withCommonTexts(std::move(own)))); }
    // One with a material's text in it, written by spirv_graph.cpp.
    void use(const gpu::ShaderText& text, std::vector<Part> own) {
        std::vector<float> uniforms = text.uniforms;
        uniforms.resize(std::max<size_t>(4, (uniforms.size() + 3) / 4 * 4));
        const bool tile = in.options.tile.pixels;
        // (a tile is flat: nothing measured round its texels is over 0, and only the last band has anything in it)
        const std::string defines = std::format("#define kMapCount {}\n#define kUniformCount {}\n#define kNoiseCount {}\n{}{}", in.plan.maps.size(),
                                                uniforms.size() / 4, std::max<size_t>(1, text.noises.size()),
                                                in.surface.wide[0] < 1 && !tile ? "" : "#define ONE_BAND\n", tile ? "#define REPEAT\n" : "") + (in.light ? "#define LIGHT\n" : "");
        own.insert(own.begin(), {{tile ? "repeat.glsl" : "gl/none.glsl"}, {"noise.glsl"}, {"gl/read_material.glsl"}, {"bands.glsl"}, {"image.glsl"}, {"nodes.glsl"}});
        use(defines, std::move(own));
        g.Uniform2iv(uniform("uLayers[0]"), static_cast<int>(m_layers.size() / 2), m_layers.data());
        g.Uniform4fv(uniform("uUniforms[0]"), static_cast<int>(uniforms.size() / 4), uniforms.data());
        set("P.noiseCount", uint32_t(text.noises.size()));
        if (in.stock) {
            const float from[3] = {in.stock->from.x, in.stock->from.y, in.stock->from.z}, to[3] = {in.stock->at.x, in.stock->at.y, in.stock->at.z};
            g.Uniform1fv(uniform("P.stockTurn[0]"), 9, in.stock->turn), g.Uniform1fv(uniform("P.stockFrom[0]"), 3, from);
            g.Uniform1fv(uniform("P.stockAt[0]"), 3, to), set("P.stockScale", in.stock->scale);
        }
        if (text.noises.empty())
            return;
        std::vector<float> n;
        std::vector<unsigned> salts;
        for (const gpu::Noise& c : text.noises) {
            n.insert(n.end(), {c.frequency, c.scale[0], c.scale[1], c.scale[2], c.octaves, c.stretch, 0, 0});
            salts.insert(salts.end(), {static_cast<unsigned>(c.salt), static_cast<unsigned>(c.salt >> 32)});
        }
        g.Uniform4fv(uniform("uNoises[0]"), static_cast<int>(n.size() / 4), n.data());
        g.Uniform2uiv(uniform("uSalts[0]"), static_cast<int>(salts.size() / 2), salts.data());
    }
    // ---- the maps, a layer each of those that are read

    void placeMaps(const std::vector<int>& ofMaterial) {
        const size_t count = in.plan.maps.size();
        const std::vector<char> read = in.plan.read(ofMaterial);
        m_drawn.assign(in.plan.stages.size(), 0);
        for (size_t s = 0; s < in.plan.stages.size(); ++s)
            m_drawn[s] = read[s] && !in.here[s] && !in.plan.stages[s].left;
        m_layers.assign(2 * count, -1);
        int layers = 0;
        std::vector<std::pair<int, const std::vector<float>*>> made;   // on the CPU
        for (size_t s = 0; s < in.plan.stages.size(); ++s) {
            const PlannedStage& stage = in.plan.stages[s];
            if (!read[s] || stage.left)
                continue;
            for (int i = stage.map; i < stage.map + stage.maps; ++i) {
                m_layers[2 * i] = layers++;
                m_layers[2 * i + 1] = stage.neutral == PlannedStage::Same ? m_layers[2 * i] : stage.neutral == PlannedStage::Again ? layers++ : -1;
                if (in.here[s]) {
                    made.push_back({m_layers[2 * i], &in.surface.maps[i].values});
                    if (stage.neutral == PlannedStage::Again)
                        made.push_back({m_layers[2 * i + 1], &in.neutralValues[i]});
                }
            }
        }
        if (layers > g.maxLayers)
            throw Failed("too many maps");
        m_maps = newLayers(R32F, layers ? W : 1, layers ? H : 1, std::max(1, layers));
        if (!made.empty())
            g.ActiveTexture(TEXTURE0 + kSpareUnit), g.BindTexture(TEXTURE_2D_ARRAY, m_maps.id);
        for (const auto& [layer, values] : made)
            g.TexSubImage3D(TEXTURE_2D_ARRAY, 0, 0, 0, layer, W, H, 1, RED, FLOAT, values->data());
    }
    // What was just drawn (its image `from`), as a map.
    bool isRead(int map, bool neutral) const { return m_layers[2 * map + neutral] >= 0; }   // (a later stage reads it)
    void storeMap(int map, bool neutral, unsigned from = 0) {
        const int layer = m_layers[2 * map + neutral];
        if (layer < 0)
            return;
        g.ReadBuffer(COLOR_ATTACHMENT0 + from);
        g.ActiveTexture(TEXTURE0 + kSpareUnit);
        g.BindTexture(TEXTURE_2D_ARRAY, m_maps.id);
        g.CopyTexSubImage3D(TEXTURE_2D_ARRAY, 0, 0, 0, layer, 0, 0, W, H);
    }

    void uploadLists() {
        std::vector<std::array<float, 2>> charts;
        for (const Atlas::Chart& c : in.atlas.charts)
            charts.push_back({c.scale, c.angle});
        m_charts = newList(RG32F, std::move(charts));
        if (!in.surface.images.empty())
            m_images = newList(R32UI, in.surface.images);
    }

    // Where each texel is on the solid: the nearest triangle's point, normal and face UV (as surface.cpp's). Each triangle is
    // drawn over all it may reach, the charts' in their order, and how far it is from a texel is its depth there.
    void drawTexels() {
        std::vector<Four> corners;   // three numbers of each, and one more (gl/texels.vert)
        for (size_t f = 0; f < in.atlas.charts.size(); ++f)
            for (const uint32_t i : in.atlas.charts[f].triangles)
                for (uint32_t k = i; k < i + 3; ++k) {
                    const Vertex& v = in.mesh.vertices[in.mesh.indices[k]];
                    const Vec3 p = in.pose.point(v.position), n = in.pose.direction(v.normal);
                    const auto& uv = in.atlas.faceUV[in.mesh.indices[k]];
                    corners.insert(corners.end(), {{p.x, p.y, p.z, uv[0]}, {n.x, n.y, n.z, uv[1]},
                                                   {v.uv[0] * float(W), v.uv[1] * float(H), float(f), in.surface.chartTexel[f]}});
                }
        const int vertices = static_cast<int>(corners.size() / 9 * 6);
        Texture list = newList(RGBA32F, std::move(corners)), depth = newImage(DEPTH_COMPONENT32F, W, H);
        Texture position = newImage(RGBA32F, W, H), normal = newImage(RGBA32F, W, H), uv = newImage(RGBA32F, W, H);
        use(g.program("", withCommonTexts({{"gl/texels.vert"}}), withCommonTexts({{"gl/texels.frag"}})));
        set("tCorners", list), set("uPoseScale", in.pose.scale);
        drawInto({position, normal, uv}, &depth);
        const float none[3][4] = {{0, 0, 0, -1}, {0, 0, 0, 0}, {0, 0, 1e9f, 0}}, far = 1;
        g.DepthMask(1);
        for (int k = 0; k < 3; ++k)
            g.ClearBufferfv(COLOR, k, none[k]);
        g.ClearBufferfv(DEPTH, 0, &far);
        g.Enable(DEPTH_TEST), g.DepthFunc(LESS);
        g.DrawArrays(TRIANGLES, 0, vertices);
        g.Disable(DEPTH_TEST);
        drop(list), drop(depth);
        m_position = position, m_normal = normal, m_uv = uv;
    }

    // ---- the stages

    void draw(const PlannedStage& s) {
        if (s.kind == PlannedStage::Edges)
            return drawRound(s, in.points.fine, in.points.edge);
        if (s.kind == PlannedStage::BroadEdges)
            return drawRound(s, in.points.broad, in.points.wide);
        if (s.kind == PlannedStage::Enclosure)
            return drawRound(s, in.scene, EnclosureReach(in.surface.texel), "#define ENCLOSURE\n");
        if (s.kind == PlannedStage::Contact) {
            std::vector<Four> marks;
            for (const Contact& c : in.contacts)
                marks.push_back({c.centre.x, c.centre.y, c.centre.z, c.radius}), marks.push_back({c.strength, 0, 0, 0});
            Texture contacts = newList(RGBA32F, marks), map = newImage(R32F, W, H);
            use("", {{"gl/contact.frag"}});
            set("uContacts", static_cast<uint32_t>(in.contacts.size())), set("tContacts", contacts);
            drawInto({map});
            drawOver(map);
            storeMap(s.map, false);
            drop(contacts), drop(map);
            return;
        }
        const Material::Impl::Generator& gen = *s.generator;
        const Vec3 toward = Normalised(DirectionOf(gen, in.options));
        if (gen.type == GeneratorType::Facing) {
            Texture map = newImage(R32F, W, H);
            use("", {{"gl/facing.frag"}});
            set("uWay", toward);
            set("uSide", gen.side);
            drawInto({map});
            drawOver(map);
            storeMap(s.map, false);
            drop(map);
        } else if (gen.type == GeneratorType::Exposure)
            drawExposure(s, toward);
        else
            for (const bool neutral : {false, true})
                if (!neutral || s.neutral == PlannedStage::Again)
                    gen.type == GeneratorType::Scratches ? drawScratches(s, neutral) : gen.type == GeneratorType::Branches ? drawBranches(s, neutral) : drawBlur(s, neutral);
    }

    // The buckets as the shaders have them (gl/buckets.glsl).
    struct Cells {
        Texture ends, points, normals;
        float perCell, radius;
        uint32_t mask;
    };
    Cells upload(const Buckets& b, float radius) {
        const uint32_t mask = static_cast<uint32_t>(b.buckets - 1);
        return {newRows(R32UI, b.ends), newRows(RGBA32F, b.points), newRows(RGB32F, b.normals), b.perCell, radius, mask};
    }
    void setCells(const Cells& c) {
        set("tEnds", c.ends), set("tPoints", c.points), set("tPointNormals", c.normals);
        set("uPerCell", c.perCell), set("uRadius", c.radius), set("uMask", c.mask);
    }
    void dropCells(Cells& c) { drop(c.ends), drop(c.points), drop(c.normals); }

    // What is measured of the solid round each texel, by the points near it.
    void drawRound(const PlannedStage& s, const PointCloud& cloud, const Reach& reach, const char* defines = "") {
        const auto &p = cloud.positions(), &n = cloud.normals();
        const Buckets& sorted = BucketsOf(p.size(), reach.radius, [&](size_t i, Four& at, Four& normal) {
            at = {p[i][0], p[i][1], p[i][2], 0}, normal = {n[i][0], n[i][1], n[i][2], 0};
            return true;
        });
        lap(s.name + " sort");
        Cells c = upload(sorted, reach.radius);
        lap(s.name + " upload");
        Texture a = newImage(R32F, W, H), b = newImage(R32F, W, H);
        use(defines, {{"gl/buckets.glsl"}, {"neighbours.glsl"}, {"gl/round.frag"}});
        setCells(c);
        drawInto({a, b});
        drawOver(a, kLongRows);
        storeMap(s.map, false, 0);
        if (s.maps > 1)
            storeMap(s.map + 1, false, 1);
        drop(a), drop(b), dropCells(c);
    }

    void drawExposure(const PlannedStage& s, const Vec3& toward) {
        const Material::Impl::Generator& gen = *s.generator;
        const bool around = gen.direction == "normal";
        const std::vector<Vec3> ways = RaysOf(toward, around, gen.cone, gen.rays);
        if (!m_nodes.id) {   // (they stay for all the generators)
            std::vector<Four> nodes;
            std::vector<Vec3> tris;
            if (in.options.occluders) {
                for (const Occluders::Node& n : in.options.occluders->nodes()) {
                    if (n.first >= 1u << 24)
                        throw Failed("too many triangles");
                    nodes.push_back({n.lo[0], n.lo[1], n.lo[2], float(n.first)}), nodes.push_back({n.hi[0], n.hi[1], n.hi[2], float(n.count)});
                }
                for (const Occluders::Tri& t : in.options.occluders->triangles())
                    for (const float* v : {t.a, t.e1, t.e2})
                        tris.push_back({v[0], v[1], v[2]});
            }
            m_anything = !nodes.empty();
            m_nodes = newList(RGBA32F, std::move(nodes)), m_tris = newList(RGB32F, std::move(tris));
        }
        Texture rays = newList(RGB32F, ways), map = newImage(R32F, W, H);
        use("", {{"tree.glsl"}, {"gl/tree_read.glsl"}, {"exposure.glsl"}, {"gl/exposure.frag"}});
        set("tNodes", m_nodes), set("tTris", m_tris), set("tWays", rays), set("uAnything", m_anything);
        set("uRays", uint32_t(ways.size())), set("uAround", around);
        set("uLift", RayLift(in.surface.texel)), set("uReach", gen.reach);
        drawInto({map});
        drawOver(map, kLongRows);
        storeMap(s.map, false);
        drop(rays), drop(map);
    }

    // One of the generator's own expression.
    void useDensity(const PlannedStage& s, bool neutral, std::vector<Part> own) { useExpression(s.generator->density, neutral, std::move(own)); }
    void useExpression(const Expr& e, bool neutral, std::vector<Part> own) {
        const gpu::ShaderText text = gpu::WriteExpressionText(e, in.params);
        own.insert(own.begin(), {Part{"density_here.glsl", "float expression_() {\n" + text.body + "}\n"}, Part{"gl/density.glsl"}});
        use(text, std::move(own));
        set("uNeutral", neutral);
    }

    void drawScratches(const PlannedStage& s, bool neutral) {
        ExprContext once;
        once.params = in.params.data();
        const SurfaceMaps& texels = in.surface;
        const ScratchSet all = ScratchesOf(in.seed, s.generator->amount.eval(once).v[0], size_t(W) * H, texels.texel, in.options.tile);
        const size_t rows = (size_t(all.candidates) + kListWidth - 1) / kListWidth;
        if (rows > size_t(g.maxSize) || all.candidates > 1u << 24)
            throw Failed(std::format("{} scratches", all.candidates));
        Texture from, rest, counts;
        if (all.candidates) {
            const int h = static_cast<int>(rows);
            from = newImage(RGBA32F, kListWidth, h), rest = newImage(RG32F, kListWidth, h), counts = newImage(R32UI, kListWidth, h);
            useDensity(s, neutral, {{"scratches.glsl"}, {"gl/strokes.frag"}});
            set("uStrokes", all.candidates), set("uStream", all.stream), set("uSweep", all.sweep);
            drawInto({from, rest, counts});
            drawOver(from, 64);
        }
        float scale = 0;
        for (const Atlas::Chart& c : in.atlas.charts)
            scale = std::max(scale, c.scale);
        const float longest = 0.0391f;   // metres: scratches.glsl's 0.004 + 0.035, and a little for the rounding
        const int pieces = static_cast<int>(longest / texels.texel * scale * 0.5f) + 2;
        Texture covers = newCover();
        if (all.candidates) {
            use(g.program("#define COVERS\n", withCommonTexts({{"gl/scratches.vert"}}), withCommonTexts({{"gl/piece.frag"}})));
            set("tFrom", from), set("tRest", rest), set("tPieces", counts), set("uWidth", s.generator->width);
            addUp(covers, 6 * pieces, all.candidates);
        }
        storeCover(covers, 1024, s.map, neutral);
        drop(from), drop(rest), drop(counts);
    }

    // What pieces cover of each texel (gl/piece.frag), added up and then kept as a map, to `most` 1024ths.
    Texture newCover() {
        const Texture covers = newImage(R16F, W, H);
        clear(covers);
        return covers;
    }
    void addUp(const Texture& covers, int vertices, uint32_t many) {
        drawInto({covers});
        g.Enable(BLEND), g.BlendFunc(ONE, ONE);
        g.DrawArraysInstanced(TRIANGLES, 0, vertices, static_cast<int>(many));
        g.Disable(BLEND);
    }
    void storeCover(Texture& covers, uint32_t most, int to, bool neutral) {
        Texture map = newImage(R32F, W, H);
        use("", {{"gl/covered.frag"}});
        set("tSum", covers), set("uMostCover", most);
        drawInto({map});
        drawOver(map);
        storeMap(to, neutral);
        drop(map), drop(covers);
    }

    // One branches generator being drawn: its strokes are listed, their nodes walked so many strokes at a time, and then,
    // the stems first, it is found how far each stroke goes before it meets another, and the pieces are drawn that far.
    struct Branching {
        BranchOptions options;
        Texture strokes;                      // which: tree, stroke and its parent
        Texture from, rest, whole;            // the strokes worked out (gl/branch_list.glsl)
        Texture free, steps;                  // how many steps each has before a flaw, and before another stroke too
        Texture nodes;                        // of the strokes last walked
        Texture imperfections, speeds;        // of the surface, if the generator has them
        Texture lines, linesDepth;            // which stroke of this level reaches a texel first
        Texture reached, reachedDepth;        // how early anything does: 32 bits, held against others' to the last, as on the processor
        Texture covers;                       // (only if the cover is read)
        std::vector<BranchRun> parts;         // as many strokes as are walked at a time
        const BranchRun* walked = nullptr;
    };
    static constexpr uint32_t kNodesAtOnce = 1 << 21;

    static uint32_t NodesOf(const Branching& b, const BranchRun& run) {   // (steps are 1.5 texels or fewer apart: strokes.steps)
        return std::min<uint32_t>(shared::kMostLegs, uint32_t(float(run.steps) / (1.5f + 3 * b.options.kind.jagged) * 0.25f) + 2) + 1;
    }

    void drawBranches(const PlannedStage& s, bool neutral) {
        ExprContext once;
        once.params = in.params.data();
        Branching b;
        b.options = BranchOptionsOf(*s.generator, in.options, once);
        const BranchSet all = BranchSetOf(in.seed, b.options, size_t(W) * H, in.surface.texel);
        if (uint64_t(all.trees) * all.strokes > 1u << 24)
            throw Failed(std::format("{} trees of {} branches", all.trees, all.strokes));
        std::vector<std::array<uint32_t, 3>> strokes;
        const std::vector<BranchRun> runs = BranchList(traced(), in.atlas, b.options, all, strokes);
        b.reached = newImage(R32F, W, H), b.reachedDepth = newImage(DEPTH_COMPONENT32F, W, H);
        clear(b.reached, &b.reachedDepth);
        if (isRead(s.map + 1, neutral))
            b.covers = newCover();
        if (!strokes.empty()) {
            drawSurfaceOf(b, neutral);
            listStrokes(b, s, neutral, all, std::move(strokes));
            divide(b, runs);
            b.lines = newImage(R32F, W, H), b.linesDepth = newImage(DEPTH_COMPONENT32F, W, H);
            for (int level = 0; level < 3; ++level)
                drawLevel(b, level);
        }
        drawInto({b.reached});
        storeMap(s.map, neutral);
        if (b.covers.id)
            storeCover(b.covers, 2048, s.map + 1, neutral);
        for (Texture* t : {&b.strokes, &b.from, &b.rest, &b.whole, &b.free, &b.steps, &b.nodes, &b.imperfections, &b.speeds, &b.lines,
                           &b.linesDepth, &b.reached, &b.reachedDepth})
            drop(*t);
    }

    // The surface's imperfections and how fast it is grown over, over the charts and their gutters.
    void drawSurfaceOf(Branching& b, bool neutral) {
        for (const auto& [expression, map] : {std::pair{b.options.imperfections, &b.imperfections}, {b.options.growth, &b.speeds}})
            if (expression) {
                Texture rings = newImage(R8UI, W, H);
                *map = newImage(R32F, W, H);
                useExpression(*expression, neutral, {{"gl/source.frag"}});
                drawInto({*map, rings});
                drawOver(*map, 256);
                gutter(*map, rings);
                drop(rings);
            }
    }
    void setSurface(const Branching& b) {
        set("tFlaws", b.imperfections.id ? b.imperfections : m_charts), set("uFlaws", b.imperfections.id != 0);
        set("tSpeeds", b.speeds.id ? b.speeds : m_charts), set("uSpeeds", b.speeds.id != 0);
    }
    void setKind(const shared::BranchKind& kind) {
        set("uKind.way", kind.way);
        for (const auto& [name, value] : {std::pair{"uKind.least", kind.least}, {"uKind.most", kind.most}, {"uKind.turn", kind.turn}, {"uKind.width", kind.width},
                                          {"uKind.wander", kind.wander}, {"uKind.spread", kind.spread}, {"uKind.side", kind.side}, {"uKind.jagged", kind.jagged}, {"uKind.follow", kind.follow}})
            set(name, value);
        set("uKind.splits", kind.splits), set("uKind.twigs", kind.twigs);
    }
    void setStrokes(const Branching& b) {
        set("tFrom", b.from), set("tRest", b.rest), set("tWhole", b.whole);
        set("uJagged", b.options.kind.jagged), set("uMost", b.options.kind.most);
    }

    void listStrokes(Branching& b, const PlannedStage& s, bool neutral, const BranchSet& all, std::vector<std::array<uint32_t, 3>> strokes) {
        const uint32_t count = static_cast<uint32_t>(strokes.size());
        b.strokes = newList(RGB32UI, std::move(strokes));
        const int w = b.strokes.w, h = b.strokes.h;
        b.from = newImage(RGBA32F, w, h), b.rest = newImage(RGBA32F, w, h), b.whole = newImage(RGBA32UI, w, h);
        b.free = newImage(R32UI, w, h), b.steps = newImage(R32UI, w, h);
        useDensity(s, neutral, {{"branch_kind.glsl"}, {"gl/conditions.glsl"}, {"branch.glsl"}, {"branch_trace.glsl"}, {"branch_path.glsl"}, {"branch_tree.glsl"}, {"gl/branch_list.frag"}});
        setSurface(b);
        set("tList", b.strokes), set("uStrokes", count), set("uStream", all.stream);
        setKind(b.options.kind);
        drawInto({b.from, b.rest, b.whole});
        drawOver(b.from, 64);
    }

    // The runs in parts that kNodesAtOnce are enough for, and the image for a part's nodes.
    void divide(Branching& b, const std::vector<BranchRun>& runs) {
        uint32_t rows = 1;
        for (const BranchRun& run : runs) {
            const uint32_t most = kNodesAtOnce / NodesOf(b, run);
            for (uint32_t done = 0; done < run.count; done += most)
                b.parts.push_back({run.level, run.first + done, std::min(most, run.count - done), run.steps});
            rows = std::max(rows, (std::min(most, run.count) * NodesOf(b, run) + kListWidth - 1) / kListWidth);
        }
        b.nodes = newImage(RGBA32F, kListWidth, static_cast<int>(rows));
    }

    void drawLevel(Branching& b, int level) {
        const auto eachPart = [&](void (GlBake::*step)(Branching&, const BranchRun&)) {
            for (const BranchRun& part : b.parts)
                if (part.level == level)
                    walk(b, part), (this->*step)(b, part);
        };
        clear(b.lines, &b.linesDepth);
        eachPart(&GlBake::drawFreeLines);
        eachPart(&GlBake::stopAtOthers);
        eachPart(&GlBake::drawPieces);
    }

    void walk(Branching& b, const BranchRun& part) {
        if (b.walked == &part)
            return;
        b.walked = &part;
        use("", {{"branch_kind.glsl"}, {"branch.glsl"}, {"gl/conditions.glsl"}, {"branch_trace.glsl"}, {"gl/branch_list.glsl"}, {"gl/branch_trace.frag"}});
        setStrokes(b), setSurface(b), set("uFollow", b.options.kind.follow);
        set("uFirst", part.first), set("uEnd", part.first + part.count), set("uStride", NodesOf(b, part));
        drawInto({b.nodes});
        drawInRows(0, 0, kListWidth, static_cast<int>((part.count * NodesOf(b, part) + kListWidth - 1) / kListWidth), 64);
    }
    void setPart(const Branching& b, const BranchRun& part) {
        setStrokes(b), set("tNodes", b.nodes), set("uStride", NodesOf(b, part)), set("uFirst", part.first);
    }
    // The part's own rows of a list; the others' strokes in them are let be.
    void drawRowsOf(const BranchRun& part) {
        const int from = static_cast<int>(part.first / kListWidth), to = static_cast<int>((part.first + part.count - 1) / kListWidth);
        drawInRows(0, from, kListWidth, to - from + 1, 64);
    }
    void drawEarliest(unsigned what, int vertices, const BranchRun& part) {
        g.Enable(DEPTH_TEST), g.DepthFunc(GREATER);
        g.DrawArraysInstanced(what, 0, vertices, static_cast<int>(part.count));
        g.Disable(DEPTH_TEST);
    }

    // How far each stroke goes by itself, and the lines of this level that far.
    void drawFreeLines(Branching& b, const BranchRun& part) {
        use("", {{"branch_kind.glsl"}, {"branch.glsl"}, {"gl/branch_nodes.glsl"}, {"branch_path.glsl"}, {"gl/branch_list.glsl"}, {"gl/branch_free.frag"}});
        setPart(b, part), set("tList", b.strokes), set("tSteps", b.steps), set("uEnd", part.first + part.count);
        drawInto({b.free});
        drawRowsOf(part);
        use(g.program("", withCommonTexts({{"gl/branch_line.vert"}}), {{"gl/point.frag"}}));
        setPart(b, part), set("tSteps", b.free);
        drawInto({b.lines}, &b.linesDepth);
        drawEarliest(POINTS, part.steps + 1, part);
    }
    void stopAtOthers(Branching& b, const BranchRun& part) {
        use("", {{"branch_kind.glsl"}, {"branch.glsl"}, {"gl/branch_nodes.glsl"}, {"branch_path.glsl"}, {"gl/taken.glsl"}, {"branch_walk.glsl"}, {"gl/branch_list.glsl"}, {"gl/branch_stops.frag"}});
        setPart(b, part), set("tFree", b.free), set("tSettled", b.reached), set("tLines", b.lines), set("uEnd", part.first + part.count);
        drawInto({b.steps});
        drawRowsOf(part);
    }
    void drawPieces(Branching& b, const BranchRun& part) {
        const auto usePieces = [&](const char* defines) {
            use(g.program(defines, withCommonTexts({{"gl/branch_piece.vert"}}), withCommonTexts({{"gl/piece.frag"}})));
            setPart(b, part), set("tSteps", b.steps), set("uWidth", b.options.kind.width);
        };
        const int vertices = 6 * (part.steps + 1);
        usePieces("");
        drawInto({b.reached}, &b.reachedDepth);
        drawEarliest(TRIANGLES, vertices, part);
        if (!b.covers.id)
            return;
        usePieces("#define COVERS\n");
        addUp(b.covers, vertices, part.count);
    }

    void drawBlur(const PlannedStage& s, bool neutral) {
        const SurfaceMaps& t = traced();
        const float radius = BlurRadius(s.generator->radius, t.texel);
        const BlurSquares squares = SquaresOf(radius, t.texel, t.tile);
        const bool many = squares.side > 1;
        const BlurPoints points = many ? PointsOf(t, squares, nullptr) : BlurPoints{};
        Cells c = upload(BucketsOf(many ? points.first.size() : size_t(W) * H, radius, [&](size_t i, Four& at, Four& normal) {
            if (many) {
                const auto &p = points.position[i], &n = points.normal[i];
                at = {p[0], p[1], p[2], float(points.first[i])}, normal = {n[0], n[1], n[2], 0};
                return true;
            }
            if (t.chart[i] < 0 || t.dist[i] >= kInside)
                return false;
            at = {t.position[i][0], t.position[i][1], t.position[i][2], float(i)}, normal = {t.normal[i][0], t.normal[i][1], t.normal[i][2], 0};
            return true;
        }), radius);
        if (size_t(W) * H > 1u << 24)
            throw Failed("a blur of so many texels");   // (their numbers as floats)
        Texture values = newImage(R32F, W, H), a = newImage(R32F, W, H), rings = newImage(R8UI, W, H);
        useDensity(s, neutral, {{"gl/source.frag"}});
        drawInto({values});
        drawOver(values, 256);
        if (many) {
            Texture means = newImage(R32F, W, H), sides = newImage(R32UI, W, H, std::vector<uint32_t>(points.side.begin(), points.side.end()).data());
            use("", {{"gl/blur_source.glsl"}, {"blur_points.glsl"}, {"gl/blur_points.frag"}});
            set("tValues", values), set("tSides", sides), set("uShift", squares.shift);
            drawInto({means});
            drawOver(means);
            std::swap(values, means);
            drop(means), drop(sides);
        }
        use("", {{"gl/buckets.glsl"}, {"blur.glsl"}, {"gl/blur.frag"}});
        setCells(c), set("tValues", values), set("uMany", many);
        drawInto({a, rings});
        drawOver(a, kLongRows);
        gutter(a, rings);
        drawInto({a});
        storeMap(s.map, neutral);
        drop(values), drop(a), drop(rings), dropCells(c);
    }
    // A map's texels round each chart from those beside them; `rings`: which are set.
    void gutter(Texture& map, Texture& rings) {
        Texture other = newImage(R32F, W, H), next = newImage(R8UI, W, H);
        for (int ring = 1; ring <= kGutter + 1; ++ring) {
            use("", {{"gl/gutter.frag"}});
            set("tValues", map), set("tRings", rings), set("uRing", uint32_t(ring));
            drawInto({other, next});
            drawOver(other);
            std::swap(map, other), std::swap(rings, next);
        }
        drop(other), drop(next);
    }

    // ---- the material, and all to 8 bits

    // Which of the images read back each is.
    struct Places {
        size_t albedo, pbr, normal, extra, height, masksOrPlacement, charts;   // (the masks, or for the variant the placement and the charts)
    };
    // Where that image is in m_out.
    struct Slot {
        int x = 0, y = 0;
    };
    Slot slot(size_t i) const { return {int(i % m_across) * W, int(i / m_across) * H}; }

    // Image `from` (halves, covered where there is a chart): what no chart covers, coarser and coarser (FillUncovered).
    void fillUncovered(const Texture& from, size_t to, bool srgb) {
        struct Level {
            Texture image, covered;
        };
        std::vector<Level> levels;
        for (Texture source = from, covered; source.w > 1 || source.h > 1;) {
            const int w = (source.w + 1) / 2, h = (source.h + 1) / 2;
            const Level l{newImage(RGBA32F, w, h), newImage(R8, w, h)};
            use(levels.empty() ? "#define FIRST\n" : "", {{"gl/smaller.frag"}});
            set("tSource", source), set("uSize", source.w, source.h);
            if (!levels.empty())
                set("tCovered", covered);
            drawInto({l.image, l.covered});
            drawOver(l.image);
            levels.push_back(l);
            source = l.image, covered = l.covered;
        }
        if (levels.empty())
            return;
        Texture smaller = levels.back().image;
        for (size_t i = levels.size() - 1; i-- > 0;) {
            const Texture filled = newImage(RGBA32F, levels[i].image.w, levels[i].image.h);
            use("", {{"gl/fill.frag"}});
            set("tSmaller", smaller), set("tSource", levels[i].image), set("tCovered", levels[i].covered);
            drawInto({filled});
            drawOver(filled);
            drop(smaller);
            smaller = filled;
        }
        use("#define LAST\n", {{"gl/bytes.glsl"}, {"gl/fill.frag"}});
        set("tSmaller", smaller), set("uOrigin", slot(to).x, slot(to).y), set("uSrgb", srgb);
        drawInto({m_out});
        drawInRows(slot(to).x, slot(to).y, W, H, H);
        drop(smaller);
        for (Level& l : levels) {
            if (exists(l.image))
                drop(l.image);
            drop(l.covered);
        }
    }

    // The part by itself, and its variant if the bake is split.
    int passes() const { return in.options.split ? 2 : 1; }
    bool hasSecondLook() const { return in.m.extra.what != Material::Impl::SecondLook::None || in.light; }
    // What the shaders that take the second look are told.
    const char* secondLookDefines() const { return in.light ? "#define EXTRA\n#define LIGHT\n" : "#define EXTRA\n"; }
    bool givesHeights() const { return in.height && in.options.height; }
    bool givesPlacement() const { return in.options.split && in.m.mask.on; }

    void placeImages() {
        size_t images = 0;
        const auto place = [&](bool wanted) { return wanted ? images++ : 0; };
        for (int pass = 0; pass < passes(); ++pass)
            m_places[pass] = {.albedo = place(true), .pbr = place(true), .normal = place(in.height), .extra = place(hasSecondLook()),
                              .height = place(givesHeights()), .masksOrPlacement = place(!pass || givesPlacement()), .charts = place(pass && givesPlacement())};
        m_across = std::min<size_t>(images, size_t(g.maxSize) / W);
        const size_t down = (images + m_across - 1) / m_across;
        if (down * H > size_t(g.maxSize))
            throw Failed(std::format("{} images of {} x {}", images, W, H));
        m_out = newImage(RGBA8, int(m_across) * W, int(down) * H);
        clear(m_out);
    }

    // What the material gives, a band of rows at a time, and all of what is still needed whole.
    struct LookImages {
        int bandRows;
        Texture albedo, pbr, maskAndHeight, placementAndExtra, light;    // a band
        Texture allAlbedo, allPbr, allHeights, allExtra, allNormals;     // the whole
    };
    LookImages newLookImages() {
        LookImages l;
        l.bandRows = std::min(H, 256);
        for (Texture* t : {&l.albedo, &l.pbr, &l.maskAndHeight})
            *t = newImage(RGBA32F, W, l.bandRows);
        l.placementAndExtra = newImage(hasSecondLook() ? RGBA32F : R32F, W, l.bandRows);
        if (in.light) {
            if (g.maxDrawn < 5)
                throw Failed("no fifth image to draw the light let through to");
            l.light = newImage(RGBA32F, W, l.bandRows);
        }
        l.allAlbedo = newImage(RGBA16F, W, H), l.allPbr = newImage(RGBA16F, W, H), l.allHeights = newImage(R32F, W, H), l.allNormals = newImage(RGBA16F, W, H);
        if (hasSecondLook())
            l.allExtra = newImage(RGBA16F, W, H);
        return l;
    }

    void drawLook(const gpu::ShaderText& look) {
        const std::vector<Part> body = {{"material.glsl", "void material_() {\n" + look.body + "}\n"}, {"gl/material.frag"}};
        const LookImages l = newLookImages();
        for (int pass = 0; pass < passes(); ++pass) {
            const Places& to = m_places[pass];
            for (int y = 0; y < H; y += l.bandRows) {
                const int rows = std::min(l.bandRows, H - y);
                use(look, body);
                set("uPass", pass), set("uFirstRow", y);
                if (in.light)
                    drawInto({l.albedo, l.pbr, l.maskAndHeight, l.placementAndExtra, l.light});
                else
                    drawInto({l.albedo, l.pbr, l.maskAndHeight, l.placementAndExtra});
                drawInRows(0, 0, W, rows, rows);
                lap("material");
                storeBand(l, y, rows);
                writeBand(l, pass, y, rows);
            }
            lap("bytes");
            fillUncovered(l.allAlbedo, to.albedo, true);
            fillUncovered(l.allPbr, to.pbr, false);
            if (hasSecondLook())
                fillUncovered(l.allExtra, to.extra, false);
            lap("fill");
            if (in.height)
                drawNormals(l, to.normal);
            lap("normals");
        }
    }
    void storeBand(const LookImages& l, int y, int rows) {
        use(hasSecondLook() ? secondLookDefines() : "", {{"gl/keep.frag"}});
        set("tAlbedo", l.albedo), set("tRough", l.pbr), set("tMaskHeight", l.maskAndHeight), set("uFirstRow", y);
        if (hasSecondLook()) {
            set("tPlacedExtra", l.placementAndExtra);
            if (in.light)
                set("tLight", l.light);
            drawInto({l.allAlbedo, l.allPbr, l.allHeights, l.allExtra});
        } else
            drawInto({l.allAlbedo, l.allPbr, l.allHeights});
        drawInRows(0, y, W, rows, rows);
    }
    // The band as bytes, each image in its place among those read back.
    void writeBand(const LookImages& l, int pass, int y, int rows) {
        const Places& to = m_places[pass];
        drawInto({m_out});
        const auto write = [&](const Texture& from, size_t image, const char* defines, const char* shader, bool srgb = false) {
            const Slot at = slot(image);
            use(defines, {{"gl/bytes.glsl"}, {shader}});
            set("tSource", from), set("uOrigin", at.x, at.y), set("uFirstRow", y), set("uSrgb", srgb);
            if (image == to.extra && in.light)
                set("tLight", l.light);
            drawInRows(at.x, at.y + y, W, rows, rows);
        };
        write(l.albedo, to.albedo, "", "gl/bytes.frag", true);
        write(l.pbr, to.pbr, "", "gl/bytes.frag");
        if (hasSecondLook())
            write(l.placementAndExtra, to.extra, secondLookDefines(), "gl/bytes.frag");
        if (givesHeights())
            write(l.maskAndHeight, to.height, "#define HEIGHT\n", "gl/float_bytes.frag");
        if (!pass)
            write(l.maskAndHeight, to.masksOrPlacement, "#define OPAQUE\n", "gl/bytes.frag");
        else if (givesPlacement())
            write(l.placementAndExtra, to.masksOrPlacement, "", "gl/float_bytes.frag"), write(l.placementAndExtra, to.charts, "#define CHART\n", "gl/float_bytes.frag");
    }
    void drawNormals(const LookImages& l, size_t image) {
        use("#define HALVES\n", {{"gl/normal.frag"}});
        set("tHeight", l.allHeights);
        drawInto({l.allNormals});
        drawOver(l.allNormals);
        use("", {{"gl/bytes.glsl"}, {"gl/normal.frag"}});
        const Slot at = slot(image);
        set("tHeight", l.allHeights), set("uOrigin", at.x, at.y), set("uSrgb", false);
        drawInto({m_out});
        drawInRows(at.x, at.y, W, H, H);
        fillUncovered(l.allNormals, image, false);
    }

    // The only reading back: all before it stays on the card.
    Baked readBack() {
        drawInto({m_out});
        g.ReadBuffer(COLOR_ATTACHMENT0);
        const size_t N = size_t(W) * H, stride = size_t(m_out.w) * 4;
        std::vector<uint8_t> bytes(stride * m_out.h);
        ++s_reads;
        g.ReadPixels(0, 0, m_out.w, m_out.h, RGBA, UNSIGNED_BYTE, bytes.data());
        if (const unsigned e = g.GetError())
            throw Failed(std::format("GL error {:#x}", e));
        const auto copy = [&](size_t image, uint8_t* to) {
            const Slot at = slot(image);
            for (int y = 0; y < H; ++y)
                std::memcpy(to + size_t(y) * W * 4, &bytes[(size_t(at.y) + y) * stride + size_t(at.x) * 4], size_t(W) * 4);
        };
        const auto colours = [&](size_t image) {
            Image out{in.surface.width, in.surface.height, std::vector<uint8_t>(N * 4)};
            copy(image, out.rgba.data());
            return out;
        };
        const auto numbers = [&]<class T>(size_t image, T) {
            std::vector<T> out(N);
            copy(image, reinterpret_cast<uint8_t*>(out.data()));
            return out;
        };
        Baked out;
        for (int pass = 0; pass < passes(); ++pass) {
            const Places& from = m_places[pass];
            (pass ? out.variantAlbedo : out.albedo) = colours(from.albedo), (pass ? out.variantPbr : out.pbr) = colours(from.pbr);
            if (in.height)
                (pass ? out.variantNormal : out.normal) = colours(from.normal);
            if (hasSecondLook())
                (pass ? out.variantFilmOrGrowth : out.filmOrGrowth) = colours(from.extra);
            if (givesHeights())
                (pass ? out.variantHeight : out.height) = numbers(from.height, 0.0f);
        }
        out.masks = colours(m_places[0].masksOrPlacement);
        if (!givesPlacement())
            return out;
        out.placement = numbers(m_places[1].masksOrPlacement, 0.0f), out.charts = numbers(m_places[1].charts, int32_t(0));
        out.dist.resize(out.charts.size());
        for (size_t i = 0; i < out.charts.size(); ++i)   // (float_bytes.frag)
            out.dist[i] = out.charts[i] & 1 ? 0 : kInside, out.charts[i] >>= 1;
        return out;
    }

    static constexpr int kLongRows = 64;    // of a stage that looks at a lot round each texel

    const Input& in;
    const int W, H;
    StageTimer m_timer{in.options.name ? in.options.name : ""};
    Texture m_position, m_normal, m_uv, m_charts, m_images, m_maps, m_nodes, m_tris, m_out;
    bool m_anything = false;
    std::vector<int> m_layers;      // each map's layer, and its layer with the placement neutral (-1: 0 everywhere)
    std::vector<char> m_drawn;      // stages
    Places m_places[2]{};           // the part's images, and its variant's
    size_t m_across = 1;            // images in a row of m_out
};

} // namespace

bool Ready() { return bool(Lease()); }

bool Can(const PlannedStage& stage) {
    return stage.kind != PlannedStage::Drawn || (stage.generator->type != GeneratorType::Flow && stage.generator->type != GeneratorType::Flecks);
}

std::optional<Baked> Bake(const Input& in, std::string& why) {
    const Lease context;
    if (!context)
        return std::nullopt;
    for (int i = 0; i < 100 && (*context).GetError(); ++i) {
        // (what the host left; a lost context gives an error once)
    }
    try {
        Baked out = GlBake(*context, in).bake();
        ++s_bakes;
        return out;
    } catch (const std::runtime_error& e) {
        why = e.what();
        static std::set<std::string> said;   // (once a material and reason)
        if (said.insert(in.m.name + e.what()).second)
            std::fprintf(stderr, "patina: %s baked on the CPU: %s\n", in.m.name.c_str(), e.what());
        return std::nullopt;
    }
}

void ReleaseMemory() {
    if (const Lease context; context)
        (*context).trimImages(0), s_buckets = {};
}

uint64_t Bakes() { return s_bakes; }
uint64_t Reads() { return s_reads; }

} // namespace patina::gl
