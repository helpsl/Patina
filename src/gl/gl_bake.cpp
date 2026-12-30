#include "gl_bake.hpp"

#include "../bake_inputs.hpp"
#include "../generators.hpp"
#include "../gpu/spirv_graph.hpp"
#include "../texelgrid.hpp"
#include "context.hpp"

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
constexpr int kListWidth = 2048;   // read.glsl's ListAt
std::atomic<uint64_t> s_bakes{0}, s_reads{0};

struct Texture {
    unsigned id = 0, target = TEXTURE_2D;
    int w = 0, h = 0;
};

// Points by the cell they lie in, as cells.glsl looks them up.
struct Buckets {
    std::vector<uint32_t> ends;
    std::vector<Four> points;     // and its number
    std::vector<Vec3> normals;
    float perCell = 0;
};
// n of them: at(i) gives a point's place, its number and its normal, or false.
template <class F>
Buckets Hash(size_t n, float radius, F&& at) {
    Buckets out;
    out.perCell = shared::PerCell(radius);
    size_t buckets = 16;
    while (buckets < n)
        buckets *= 2;
    std::vector<uint32_t> of(n, 0xffffffffu);
    ParallelBlocks(n, 32768, [&](size_t from, size_t to) {
        for (size_t i = from; i < to; ++i) {
            Four p, nrm;
            if (at(i, p, nrm)) {
                const Vec3 c = shared::floor(Vec3(p[0], p[1], p[2]) * out.perCell);
                of[i] = shared::BucketOf(int(c.x), int(c.y), int(c.z), static_cast<uint32_t>(buckets - 1));
            }
        }
    });
    out.ends.assign(buckets, 0);
    for (const uint32_t b : of)
        if (b != 0xffffffffu)
            ++out.ends[b];
    uint32_t total = 0;
    std::vector<uint32_t> next(buckets);
    for (size_t b = 0; b < buckets; ++b)
        next[b] = total, out.ends[b] = total += out.ends[b];
    std::vector<uint32_t> order(total);
    for (size_t i = 0; i < n; ++i)
        if (of[i] != 0xffffffffu)
            order[next[of[i]]++] = static_cast<uint32_t>(i);
    out.points.resize(total), out.normals.resize(total);
    ParallelBlocks(total, 32768, [&](size_t from, size_t to) {
        for (size_t k = from; k < to; ++k) {
            Four normal{};
            at(order[k], out.points[k], normal), out.normals[k] = {normal[0], normal[1], normal[2]};
        }
    });
    return out;
}

class Bakery {
public:
    Bakery(Context& context, const Input& input)
      : g(context), in(input), W(static_cast<int>(in.surface.width)), H(static_cast<int>(in.surface.height)) {
        if (W > g.maxSize || H > g.maxSize)
            throw Failed(std::format("a texture of {} x {}", W, H));
        for (const unsigned what : {BLEND, DEPTH_TEST, SCISSOR_TEST, CULL_FACE})
            g.Disable(what);
        g.PixelStorei(UNPACK_ALIGNMENT, 4), g.PixelStorei(PACK_ALIGNMENT, 4);
        g.BindVertexArray(g.vertexArray);
        g.GenFramebuffers(1, &m_framebuffer);
    }
    // All it made goes with it, however the bake ends.
    ~Bakery() {
        g.BindFramebuffer(FRAMEBUFFER, 0);
        g.DeleteFramebuffers(1, &m_framebuffer);
        for (const unsigned t : m_textures)
            g.DeleteTextures(1, &t);
        g.Disable(SCISSOR_TEST), g.Disable(DEPTH_TEST), g.Disable(BLEND);
        g.UseProgram(0), g.BindVertexArray(0);
    }

    Baked bake() {
        const gpu::ShaderText look = gpu::WriteMaterialText(
            in.m, {.detailed = in.detailed, .fine = in.fine, .masked = in.masked, .height = in.height}, in.params);
        placeMaps(look.body);
        uploadTexels();
        for (size_t i = 0; i < in.plan.stages.size(); ++i)
            if (m_drawn[i])
                draw(in.plan.stages[i]);
        return finish(look);
    }

private:
    // ---- textures
    // As many channels as there are numbers, and as many bits as what is done with them asks: 32 where they are added or
    // compared as the processor's are, 16 for the colours that are only averaged, 8 for flags, rings and what is read back.
    // (Four where three would do only for what is drawn to: WebGL2 draws to no three of 16 or 32 bits.)

    static std::array<unsigned, 2> formatOf(unsigned internal) {   // what is uploaded to it: format, type
        switch (internal) {
        case RG32F: return {RG, FLOAT};
        case R32F: return {RED, FLOAT};
        case R16F: return {RED, HALF_FLOAT};
        case RGB32F: return {RGB, FLOAT};
        case R8: return {RED, UNSIGNED_BYTE};
        case R8UI: return {RED_INTEGER, UNSIGNED_BYTE};
        case R32UI: return {RED_INTEGER, UNSIGNED_INT};
        case RG32UI: return {RG_INTEGER, UNSIGNED_INT};
        case RGB32UI: return {RGB_INTEGER, UNSIGNED_INT};
        case RGBA32UI: return {RGBA_INTEGER, UNSIGNED_INT};
        case RGBA8: return {RGBA, UNSIGNED_BYTE};
        case RGBA16F: return {RGBA, HALF_FLOAT};
        case DEPTH_COMPONENT32F: return {DEPTH_COMPONENT, FLOAT};
        default: return {RGBA, FLOAT};
        }
    }
    unsigned name(unsigned target) {
        unsigned t = 0;
        g.GenTextures(1, &t);
        m_textures.insert(t);
        g.ActiveTexture(TEXTURE0 + kSpare);
        g.BindTexture(target, t);
        for (const auto& [what, value] : {std::pair{TEXTURE_MIN_FILTER, NEAREST}, {TEXTURE_MAG_FILTER, NEAREST},
                                          {TEXTURE_WRAP_S, CLAMP_TO_EDGE}, {TEXTURE_WRAP_T, CLAMP_TO_EDGE}})
            g.TexParameteri(target, what, static_cast<int>(value));
        return t;
    }
    Texture image(unsigned internal, int w, int h, const void* data = nullptr) {
        const Texture t{name(TEXTURE_2D), TEXTURE_2D, w, h};
        const auto [format, type] = formatOf(internal);
        g.TexImage2D(TEXTURE_2D, 0, static_cast<int>(internal), w, h, 0, format, type, data);
        g.BindTexture(TEXTURE_2D, 0);
        return t;
    }
    template <class T>
    Texture list(unsigned internal, std::vector<T> values) {
        const size_t rows = std::max<size_t>(1, (values.size() + kListWidth - 1) / kListWidth);
        if (rows > size_t(g.maxSize))
            throw Failed(std::format("a list of {}", values.size()));
        values.resize(rows * kListWidth);
        return image(internal, kListWidth, static_cast<int>(rows), values.data());
    }
    void drop(Texture& t) {
        if (t.id) {
            g.DeleteTextures(1, &t.id);
            m_textures.erase(t.id);
        }
        t = {};
    }

    // ---- drawing

    using Part = Context::Part;
    // The texts every stage starts with, then its own.
    static std::vector<Part> texts(std::vector<Part> own) {
        std::vector<Part> all = {{"gl/numbers.glsl"}, {"arithmetic.glsl"}, {"geometry.glsl"}, {"cells.glsl"}, {"gl/read.glsl"}};
        all.insert(all.end(), std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
        return all;
    }
    int at(const char* name) const { return g.GetUniformLocation(m_program, name); }
    void set(const char* name, float v) { g.Uniform1fv(at(name), 1, &v); }
    void set(const char* name, int v) { g.Uniform1i(at(name), v); }
    void set(const char* name, bool v) { g.Uniform1i(at(name), v); }
    void set(const char* name, uint32_t v) { g.Uniform1ui(at(name), v); }
    void set(const char* name, uint64_t v) {
        const unsigned w[2] = {static_cast<unsigned>(v), static_cast<unsigned>(v >> 32)};
        g.Uniform2uiv(at(name), 1, w);
    }
    void set(const char* name, int x, int y) {
        const int v[2] = {x, y};
        g.Uniform2iv(at(name), 1, v);
    }
    void set(const char* name, const Texture& t) {
        const int unit = m_unit++;
        g.ActiveTexture(TEXTURE0 + unit);
        g.BindTexture(t.target, t.id);
        g.Uniform1i(at(name), unit);
    }
    // A program to draw with, with what they all read.
    void use(unsigned program) {
        m_program = program;
        g.UseProgram(program);
        m_unit = 0;
        set("tPosition", m_position), set("tNormal", m_normal), set("tUv", m_uv), set("tMaps", m_maps), set("tCharts", m_charts);
        set("P.width", in.surface.width), set("P.height2", in.surface.height);
        set("P.split", uint32_t(in.options.split)), set("P.samples", uint32_t(in.m.samples)), set("P.maskOn", uint32_t(in.m.mask.on));
        set("P.seed", in.seed), set("P.texel", in.surface.texel);
        g.Uniform1fv(at("P.wide[0]"), 3, in.surface.wide);
        const BakeOptions::Tile& tile = in.options.tile;
        set("P.tile", tile.metres), set("P.tilePixels", tile.pixels), set("P.tileMargin", tile.margin), set("P.tileImages", tile.images);
    }
    void use(const std::string& defines, std::vector<Part> own) { use(g.program(defines, {}, texts(std::move(own)))); }
    // One with a material's text in it, written by spirv_graph.cpp.
    void use(const gpu::ShaderText& text, std::vector<Part> own) {
        std::vector<float> uniforms = text.uniforms;
        uniforms.resize(std::max<size_t>(4, (uniforms.size() + 3) / 4 * 4));
        const bool tile = in.options.tile.pixels;
        const std::string defines = std::format("#define kMapCount {}\n#define kUniformCount {}\n#define kNoiseCount {}\n{}{}", in.plan.maps.size(),
                                                uniforms.size() / 4, std::max<size_t>(1, text.noises.size()),
                                                in.surface.wide[0] < 1 ? "" : "#define ONE_BAND\n", tile ? "#define REPEAT\n" : "");
        own.insert(own.begin(), {{tile ? "repeat.glsl" : "gl/none.glsl"}, {"noise.glsl"}, {"gl/read_material.glsl"}, {"bands.glsl"}, {"nodes.glsl"}});
        use(defines, std::move(own));
        g.Uniform2iv(at("uLayers[0]"), static_cast<int>(m_layers.size() / 2), m_layers.data());
        g.Uniform4fv(at("uUniforms[0]"), static_cast<int>(uniforms.size() / 4), uniforms.data());
        set("P.noiseCount", uint32_t(text.noises.size()));
        if (in.stock) {
            const float from[3] = {in.stock->from.x, in.stock->from.y, in.stock->from.z}, to[3] = {in.stock->at.x, in.stock->at.y, in.stock->at.z};
            g.Uniform1fv(at("P.stockTurn[0]"), 9, in.stock->turn), g.Uniform1fv(at("P.stockFrom[0]"), 3, from);
            g.Uniform1fv(at("P.stockAt[0]"), 3, to), set("P.stockScale", in.stock->scale);
        }
        if (text.noises.empty())
            return;
        std::vector<float> n;
        std::vector<unsigned> salts;
        for (const gpu::Noise& c : text.noises) {
            n.insert(n.end(), {c.frequency, c.scale[0], c.scale[1], c.scale[2], c.octaves, c.stretch, 0, 0});
            salts.insert(salts.end(), {static_cast<unsigned>(c.salt), static_cast<unsigned>(c.salt >> 32)});
        }
        g.Uniform4fv(at("uNoises[0]"), static_cast<int>(n.size() / 4), n.data());
        g.Uniform2uiv(at("uSalts[0]"), static_cast<int>(salts.size() / 2), salts.data());
    }
    // What the next drawing goes into.
    void into(const std::vector<Texture>& targets, const Texture* depth = nullptr) {
        g.BindFramebuffer(FRAMEBUFFER, m_framebuffer);
        std::vector<unsigned> buffers;
        for (unsigned k = 0; k < 4; ++k) {
            const bool used = k < targets.size();
            if (used || k < m_attached)
                g.FramebufferTexture2D(FRAMEBUFFER, COLOR_ATTACHMENT0 + k, TEXTURE_2D, used ? targets[k].id : 0, 0);
            if (used)
                buffers.push_back(COLOR_ATTACHMENT0 + k);
        }
        m_attached = static_cast<unsigned>(targets.size());
        g.FramebufferTexture2D(FRAMEBUFFER, DEPTH_ATTACHMENT, TEXTURE_2D, depth ? depth->id : 0, 0);
        g.DrawBuffers(static_cast<int>(buffers.size()), buffers.data());
        if (g.CheckFramebufferStatus(FRAMEBUFFER) != FRAMEBUFFER_COMPLETE)
            throw Failed("no such images to draw to");
        g.Viewport(0, 0, targets[0].w, targets[0].h);
    }
    // Over a rectangle of it, so many rows at a time: no draw so long that a browser gives the context up.
    void cover(int x, int y, int w, int h, int rows) {
        g.Enable(SCISSOR_TEST);
        for (int from = y; from < y + h; from += rows) {
            g.Scissor(x, from, w, std::min(rows, y + h - from));
            g.DrawArrays(TRIANGLES, 0, 3);
            if (h > rows)
                g.Flush();
        }
        g.Disable(SCISSOR_TEST);
    }
    void coverAll(const Texture& t, int rows = 1 << 20) { cover(0, 0, t.w, t.h, rows); }

    // ---- the maps, a layer each of those that are read

    void placeMaps(const std::string& body) {
        const size_t count = in.plan.maps.size();
        std::vector<char> wanted(count, 0);
        for (size_t i = 0; i < count; ++i)
            wanted[i] = body.find("map_(" + std::to_string(i) + ")") != std::string::npos;
        const std::vector<char> read = in.plan.read(wanted);
        m_drawn.assign(in.plan.stages.size(), 0);
        for (size_t s = 0; s < in.plan.stages.size(); ++s) {
            m_drawn[s] = read[s] && !in.here[s] && !in.plan.stages[s].left;
            if (m_drawn[s])
                for (const int r : in.plan.stages[s].reads)
                    wanted[r] = 1;
        }
        m_layers.assign(2 * count, -1);
        int layers = 0;
        std::vector<std::pair<int, const std::vector<float>*>> made;   // on the CPU
        for (size_t s = 0; s < in.plan.stages.size(); ++s) {
            const PlannedStage& stage = in.plan.stages[s];
            for (int i = stage.map; i < stage.map + stage.maps; ++i) {
                if (!wanted[i] || stage.left)
                    continue;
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
        m_maps = {name(TEXTURE_2D_ARRAY), TEXTURE_2D_ARRAY, W, H};
        g.TexImage3D(TEXTURE_2D_ARRAY, 0, R32F, layers ? W : 1, layers ? H : 1, std::max(1, layers), 0, RED, FLOAT, nullptr);
        for (const auto& [layer, values] : made)
            g.TexSubImage3D(TEXTURE_2D_ARRAY, 0, 0, 0, layer, W, H, 1, RED, FLOAT, values->data());
    }
    // What was just drawn (its image `from`), as a map.
    bool kept(int map, bool neutral) const { return m_layers[2 * map + neutral] >= 0; }   // (a later stage reads it)
    void keep(int map, bool neutral, unsigned from = 0) {
        const int layer = m_layers[2 * map + neutral];
        if (layer < 0)
            return;
        g.ReadBuffer(COLOR_ATTACHMENT0 + from);
        g.ActiveTexture(TEXTURE0 + kSpare);
        g.BindTexture(TEXTURE_2D_ARRAY, m_maps.id);
        g.CopyTexSubImage3D(TEXTURE_2D_ARRAY, 0, 0, 0, layer, 0, 0, W, H);
    }

    void uploadTexels() {
        const SurfaceMaps& s = in.surface;
        const size_t N = size_t(W) * H;
        const auto fill = [&]<class T>(unsigned format, T, auto&& of) {
            std::vector<T> texels(N);
            ParallelBlocks(N, 65536, [&](size_t from, size_t to) {
                for (size_t i = from; i < to; ++i)
                    texels[i] = of(i);
            });
            return image(format, W, H, texels.data());
        };
        m_position = fill(RGBA32F, Four{}, [&](size_t i) { return Four{s.position[i][0], s.position[i][1], s.position[i][2], float(s.chart[i])}; });
        m_normal = fill(RGBA32F, Four{}, [&](size_t i) { return Four{s.normal[i][0], s.normal[i][1], s.normal[i][2], s.chart[i] < 0 ? 0.0f : s.chartTexel[s.chart[i]]}; });
        m_uv = fill(RGB32F, Vec3{}, [&](size_t i) { return Vec3{s.uv[i][0], s.uv[i][1], std::min(s.dist[i], 1e9f)}; });
        std::vector<std::array<float, 2>> charts;
        for (const Atlas::Chart& c : in.atlas.charts)
            charts.push_back({c.scale, c.angle});
        m_charts = list(RG32F, std::move(charts));
    }

    // ---- the stages

    void draw(const PlannedStage& s) {
        if (s.kind == PlannedStage::Round)
            return round();
        if (s.kind == PlannedStage::Contact) {
            std::vector<Four> marks;
            for (const Contact& c : in.contacts)
                marks.push_back({c.centre.x, c.centre.y, c.centre.z, c.radius}), marks.push_back({c.strength, 0, 0, 0});
            Texture contacts = list(RGBA32F, marks), map = image(R32F, W, H);
            use("", {{"gl/contact.frag"}});
            set("uContacts", static_cast<uint32_t>(in.contacts.size())), set("tContacts", contacts);
            into({map});
            coverAll(map);
            keep(s.map, false);
            drop(contacts), drop(map);
            return;
        }
        const Material::Impl::Generator& gen = *s.generator;
        const Vec3 toward = Normalised(DirectionOf(gen, in.options));
        if (gen.type == "facing") {
            Texture map = image(R32F, W, H);
            use("", {{"gl/facing.frag"}});
            const float way[3] = {toward.x, toward.y, toward.z};
            g.Uniform3fv(at("uWay"), 1, way);
            set("uSide", gen.side);
            into({map});
            coverAll(map);
            keep(s.map, false);
            drop(map);
        } else if (gen.type == "exposure")
            exposure(s, toward);
        else
            for (const bool neutral : {false, true})
                if (!neutral || s.neutral == PlannedStage::Again)
                    gen.type == "scratches" ? scratches(s, neutral) : gen.type == "branches" ? branches(s, neutral) : blur(s, neutral);
    }

    // The buckets as the shaders have them (gl/buckets.glsl).
    struct Cells {
        Texture ends, points, normals;
        float perCell, radius;
        uint32_t mask;
    };
    Cells cells(Buckets&& b, float radius) {
        const uint32_t mask = static_cast<uint32_t>(b.ends.size() - 1);
        return {list(R32UI, std::move(b.ends)), list(RGBA32F, std::move(b.points)), list(RGB32F, std::move(b.normals)), b.perCell, radius, mask};
    }
    void setCells(const Cells& c) {
        set("tEnds", c.ends), set("tPoints", c.points), set("tPointNormals", c.normals);
        set("uPerCell", c.perCell), set("uRadius", c.radius), set("uMask", c.mask);
    }
    void dropCells(Cells& c) { drop(c.ends), drop(c.points), drop(c.normals); }

    void round() {
        const auto one = [&](const PointCloud& cloud, const Reach& reach, const char* defines, int map, int second) {
            if (m_layers[2 * map] < 0 && (second < 0 || m_layers[2 * second] < 0))
                return;
            const auto &p = cloud.positions(), &n = cloud.normals();
            Cells c = cells(Hash(p.size(), reach.radius, [&](size_t i, Four& at, Four& normal) {
                at = {p[i][0], p[i][1], p[i][2], 0}, normal = {n[i][0], n[i][1], n[i][2], 0};
                return true;
            }), reach.radius);
            Texture a = image(R32F, W, H), b = image(R32F, W, H);
            use(defines, {{"gl/buckets.glsl"}, {"neighbours.glsl"}, {"gl/round.frag"}});
            setCells(c);
            into({a, b});
            coverAll(a, kLongRows);
            keep(map, false, 0);
            if (second >= 0)
                keep(second, false, 1);
            drop(a), drop(b), dropCells(c);
        };
        one(in.points.fine, in.points.edge, "", 0, 1);
        one(in.points.broad, in.points.wide, "", 2, -1);
        one(in.scene, EnclosureReach(in.surface.texel), "#define ENCLOSURE\n", 3, -1);
    }

    void exposure(const PlannedStage& s, const Vec3& toward) {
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
            m_nodes = list(RGBA32F, std::move(nodes)), m_tris = list(RGB32F, std::move(tris));
        }
        Texture rays = list(RGB32F, ways), map = image(R32F, W, H);
        use("", {{"tree.glsl"}, {"gl/tree_read.glsl"}, {"exposure.glsl"}, {"gl/exposure.frag"}});
        set("tNodes", m_nodes), set("tTris", m_tris), set("tWays", rays), set("uAnything", m_anything);
        set("uRays", uint32_t(ways.size())), set("uAround", around);
        set("uLift", std::max(0.0003f, in.surface.texel * 0.5f)), set("uReach", gen.reach);
        into({map});
        coverAll(map, kLongRows);
        keep(s.map, false);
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

    void scratches(const PlannedStage& s, bool neutral) {
        ExprContext once;
        once.params = in.params.data();
        const SurfaceMaps& texels = in.surface;
        const ScratchSet set_ = ScratchesOf(in.seed, s.generator->amount.eval(once).v[0], size_t(W) * H, texels.texel, in.options.tile);
        const size_t rows = (size_t(set_.candidates) + kListWidth - 1) / kListWidth;
        if (rows > size_t(g.maxSize) || set_.candidates > 1u << 24)
            throw Failed(std::format("{} scratches", set_.candidates));
        Texture from, rest, counts;
        if (set_.candidates) {
            const int h = static_cast<int>(rows);
            from = image(RGBA32F, kListWidth, h), rest = image(RG32F, kListWidth, h), counts = image(R32UI, kListWidth, h);
            useDensity(s, neutral, {{"scratches.glsl"}, {"gl/strokes.frag"}});
            set("uStrokes", set_.candidates), set("uStream", set_.stream), set("uSweep", set_.sweep);
            into({from, rest, counts});
            coverAll(from, 64);
        }
        float scale = 0;
        for (const Atlas::Chart& c : in.atlas.charts)
            scale = std::max(scale, c.scale);
        const int pieces = static_cast<int>(0.0391f / texels.texel * scale * 0.5f) + 2;   // (the longest)
        Texture covers = noCover();
        if (set_.candidates) {
            use(g.program("#define COVERS\n", texts({{"gl/scratches.vert"}}), texts({{"gl/piece.frag"}})));
            set("tFrom", from), set("tRest", rest), set("tPieces", counts), set("uWidth", s.generator->width);
            addUp(covers, 6 * pieces, set_.candidates);
        }
        keepCover(covers, 1024, s.map, neutral);
        drop(from), drop(rest), drop(counts);
    }

    // What pieces cover of each texel (gl/piece.frag), added up and then kept as a map, to `most` 1024ths.
    Texture noCover() {
        const Texture covers = image(R16F, W, H);
        const float none[4] = {0, 0, 0, 0};
        into({covers});
        g.ClearBufferfv(COLOR, 0, none);
        return covers;
    }
    void addUp(const Texture& covers, int vertices, uint32_t many) {
        into({covers});
        g.Enable(BLEND), g.BlendFunc(ONE, ONE);
        g.DrawArraysInstanced(TRIANGLES, 0, vertices, static_cast<int>(many));
        g.Disable(BLEND);
    }
    void keepCover(Texture& covers, uint32_t most, int to, bool neutral) {
        Texture map = image(R32F, W, H);
        use("", {{"gl/covered.frag"}});
        set("tSum", covers), set("uMostCover", most);
        into({map});
        coverAll(map);
        keep(to, neutral);
        drop(map), drop(covers);
    }

    void branches(const PlannedStage& s, bool neutral) {
        ExprContext once;
        once.params = in.params.data();
        const BranchOptions o = BranchesOf(*s.generator, in.options, once);
        const shared::BranchKind& kind = o.kind;
        const BranchSet all = BranchesOf(in.seed, o, size_t(W) * H, in.surface.texel);
        if (uint64_t(all.trees) * all.strokes > 1u << 24)
            throw Failed(std::format("{} trees of {} branches", all.trees, all.strokes));
        std::vector<std::array<uint32_t, 3>> strokes;
        const std::vector<BranchRun> runs = BranchList(in.surface, in.atlas, o, all, strokes);
        const uint32_t many = static_cast<uint32_t>(strokes.size());
        // (32 bits for how early, and its depth: held against others' to the last bit, as on the processor)
        Texture reached = image(R32F, W, H), reachedDepth = image(DEPTH_COMPONENT32F, W, H);
        clearTo(reached, reachedDepth);
        Texture covers;
        if (kept(s.map + 1, neutral)) {
            covers = noCover();
        }
        if (many) {
            Texture which = list(RGB32UI, std::move(strokes)), lines = image(R32F, W, H), linesDepth = image(DEPTH_COMPONENT32F, W, H);
            Strokes listed{image(RGBA32F, which.w, which.h), image(RGBA32F, which.w, which.h), image(RGBA32UI, which.w, which.h)};
            Texture free = image(R32UI, which.w, which.h), steps = image(R32UI, which.w, which.h);
            Texture flaws, speeds;
            for (const auto& [of, map] : {std::pair{o.imperfections, &flaws}, {o.growth, &speeds}})
                if (of) {
                    Texture rings = image(R8UI, W, H);
                    *map = image(R32F, W, H);
                    useExpression(*of, neutral, {{"gl/source.frag"}});
                    into({*map, rings});
                    coverAll(*map, 256);
                    gutter(*map, rings);
                    drop(rings);
                }
            const auto surface = [&] {
                set("tFlaws", flaws.id ? flaws : m_charts), set("uFlaws", flaws.id != 0);
                set("tSpeeds", speeds.id ? speeds : m_charts), set("uSpeeds", speeds.id != 0);
            };
            listBranches(s, neutral, all, kind, which, many, listed, surface);
            // Their nodes, of so many strokes at a time.
            const auto nodesOf = [&](const BranchRun& run) {   // (steps are 1.5 texels or fewer apart: strokes.steps)
                return std::min<uint32_t>(shared::kMostLegs, uint32_t(float(run.steps) / (1.5f + 3 * kind.jagged) * 0.25f) + 2) + 1;
            };
            std::vector<BranchRun> parts;
            uint32_t rows = 1;
            for (const BranchRun& run : runs) {
                const uint32_t most = kNodes / nodesOf(run);
                for (uint32_t done = 0; done < run.count; done += most)
                    parts.push_back({run.level, run.first + done, std::min(most, run.count - done), run.steps});
                rows = std::max(rows, (std::min(most, run.count) * nodesOf(run) + kListWidth - 1) / kListWidth);
            }
            Texture nodes = image(RGBA32F, kListWidth, static_cast<int>(rows));
            const BranchRun* walked = nullptr;
            const auto walk = [&](const BranchRun& part) {
                if (walked == &part)
                    return;
                walked = &part;
                use("", {{"branch_kind.glsl"}, {"branch.glsl"}, {"gl/conditions.glsl"}, {"branch_trace.glsl"}, {"gl/branch_list.glsl"}, {"gl/branch_trace.frag"}});
                set(listed, kind), surface(), set("uFollow", kind.follow);
                set("uFirst", part.first), set("uEnd", part.first + part.count), set("uStride", nodesOf(part));
                into({nodes});
                cover(0, 0, kListWidth, static_cast<int>((part.count * nodesOf(part) + kListWidth - 1) / kListWidth), 64);
            };
            // (the strokes' own rows of a list: the others in them are let be)
            const auto rowsOf = [&](const BranchRun& part) {
                const int from = static_cast<int>(part.first / kListWidth), to = static_cast<int>((part.first + part.count - 1) / kListWidth);
                cover(0, from, kListWidth, to - from + 1, 64);
            };
            const auto told = [&](const BranchRun& part) {
                set(listed, kind), set("tNodes", nodes), set("uStride", nodesOf(part)), set("uFirst", part.first);
            };
            // (the earliest over a texel is kept)
            const auto earliest = [&](unsigned what, int vertices, const BranchRun& part) {
                g.Enable(DEPTH_TEST), g.DepthFunc(GREATER);
                g.DrawArraysInstanced(what, 0, vertices, static_cast<int>(part.count));
                g.Disable(DEPTH_TEST);
            };
            for (int level = 0; level < 3; ++level) {
                const auto each = [&](const auto& does) {
                    for (const BranchRun& part : parts)
                        if (part.level == level)
                            walk(part), does(part);
                };
                clearTo(lines, linesDepth);
                each([&](const BranchRun& part) {
                    use("", {{"branch_kind.glsl"}, {"branch.glsl"}, {"gl/branch_nodes.glsl"}, {"branch_path.glsl"}, {"gl/branch_list.glsl"}, {"gl/branch_free.frag"}});
                    told(part), set("tList", which), set("tSteps", steps), set("uEnd", part.first + part.count);
                    into({free});
                    rowsOf(part);
                    use(g.program("", texts({{"gl/branch_line.vert"}}), {{"gl/point.frag"}}));
                    told(part), set("tSteps", free);
                    into({lines}, &linesDepth);
                    earliest(POINTS, part.steps + 1, part);
                });
                each([&](const BranchRun& part) {
                    use("", {{"branch_kind.glsl"}, {"branch.glsl"}, {"gl/branch_nodes.glsl"}, {"branch_path.glsl"}, {"gl/taken.glsl"}, {"branch_walk.glsl"}, {"gl/branch_list.glsl"}, {"gl/branch_stops.frag"}});
                    told(part), set("tFree", free), set("tSettled", reached), set("tLines", lines), set("uEnd", part.first + part.count);
                    into({steps});
                    rowsOf(part);
                });
                each([&](const BranchRun& part) {
                    const auto pieces = [&](const char* defines) {
                        use(g.program(defines, texts({{"gl/branch_piece.vert"}}), texts({{"gl/piece.frag"}})));
                        told(part), set("tSteps", steps), set("uWidth", kind.width);
                    };
                    const int vertices = 6 * (part.steps + 1);
                    pieces("");
                    into({reached}, &reachedDepth);
                    earliest(TRIANGLES, vertices, part);
                    if (!covers.id)
                        return;
                    pieces("#define COVERS\n");
                    addUp(covers, vertices, part.count);
                });
            }
            for (Texture* t : {&which, &lines, &linesDepth, &listed.from, &listed.rest, &listed.whole, &free, &steps, &nodes, &flaws, &speeds})
                drop(*t);
        }
        into({reached});
        keep(s.map, neutral);
        if (covers.id)
            keepCover(covers, 2048, s.map + 1, neutral);
        drop(reached), drop(reachedDepth);
    }
    // The branches' strokes, worked out (gl/branch_list.glsl).
    struct Strokes {
        Texture from, rest, whole;
    };
    void set(const Strokes& s, const shared::BranchKind& kind) { set("tFrom", s.from), set("tRest", s.rest), set("tWhole", s.whole), set("uJagged", kind.jagged), set("uMost", kind.most); }
    static constexpr uint32_t kNodes = 1 << 21;   // walked at a time
    void listBranches(const PlannedStage& s, bool neutral, const BranchSet& all, const shared::BranchKind& kind, const Texture& which, uint32_t many, const Strokes& to, const auto& surface) {
        useDensity(s, neutral, {{"branch_kind.glsl"}, {"gl/conditions.glsl"}, {"branch.glsl"}, {"branch_trace.glsl"}, {"branch_path.glsl"}, {"branch_tree.glsl"}, {"gl/branch_list.frag"}});
        surface();
        set("tList", which), set("uStrokes", many), set("uStream", all.stream);
        const float way[3] = {kind.way.x, kind.way.y, kind.way.z};
        g.Uniform3fv(at("uKind.way"), 1, way);
        for (const auto& [name, value] : {std::pair{"uKind.least", kind.least}, {"uKind.most", kind.most}, {"uKind.turn", kind.turn}, {"uKind.width", kind.width},
                                          {"uKind.wander", kind.wander}, {"uKind.spread", kind.spread}, {"uKind.side", kind.side}, {"uKind.jagged", kind.jagged}, {"uKind.follow", kind.follow}})
            set(name, value);
        set("uKind.splits", kind.splits), set("uKind.twigs", kind.twigs);
        into({to.from, to.rest, to.whole});
        coverAll(to.from, 64);
    }
    // Points, the deepest over a texel kept: into a map and its depth, both 0 at first.
    void clearTo(const Texture& map, const Texture& depth) {
        const float none[4] = {0, 0, 0, 0};
        into({map}, &depth);
        g.DepthMask(1);
        g.ClearBufferfv(COLOR, 0, none), g.ClearBufferfv(DEPTH, 0, none);
    }

    void blur(const PlannedStage& s, bool neutral) {
        const SurfaceMaps& t = in.surface;
        const float radius = std::max(s.generator->radius, t.texel * 0.75f);
        Cells c = cells(Hash(size_t(W) * H, radius, [&](size_t i, Four& at, Four& normal) {
            if (t.chart[i] < 0 || t.dist[i] >= kInside)
                return false;
            at = {t.position[i][0], t.position[i][1], t.position[i][2], float(i)}, normal = {t.normal[i][0], t.normal[i][1], t.normal[i][2], 0};
            return true;
        }), radius);
        if (size_t(W) * H > 1u << 24)
            throw Failed("a blur of so many texels");   // (their numbers as floats)
        Texture values = image(R32F, W, H), a = image(R32F, W, H), rings = image(R8UI, W, H);
        useDensity(s, neutral, {{"gl/source.frag"}});
        into({values});
        coverAll(values, 256);
        use("", {{"gl/buckets.glsl"}, {"blur.glsl"}, {"gl/blur.frag"}});
        setCells(c), set("tValues", values);
        into({a, rings});
        coverAll(a, kLongRows);
        gutter(a, rings);
        into({a});
        keep(s.map, neutral);
        drop(values), drop(a), drop(rings), dropCells(c);
    }
    // A map's texels round each chart from those beside them; `rings`: which are set.
    void gutter(Texture& map, Texture& rings) {
        Texture other = image(R32F, W, H), next = image(R8UI, W, H);
        for (int ring = 1; ring <= kGutter + 1; ++ring) {
            use("", {{"gl/gutter.frag"}});
            set("tValues", map), set("tRings", rings), set("uRing", uint32_t(ring));
            into({other, next});
            coverAll(other);
            std::swap(map, other), std::swap(rings, next);
        }
        drop(other), drop(next);
    }

    // ---- the material, and all to 8 bits

    // Where each image is in the one that is read back.
    struct Slot {
        int x = 0, y = 0;
    };
    Slot slot(size_t i) const { return {int(i % m_across) * W, int(i / m_across) * H}; }

    // Image `from` (halves, covered where there is a chart): what no chart covers, coarser and coarser (bake.cpp's Fill).
    void fill(const Texture& from, size_t to, bool srgb) {
        struct Level {
            Texture image, covered;
        };
        std::vector<Level> levels;
        for (Texture source = from, covered; source.w > 1 || source.h > 1;) {
            const int w = (source.w + 1) / 2, h = (source.h + 1) / 2;
            const Level l{image(RGBA32F, w, h), image(R8, w, h)};
            use(levels.empty() ? "#define FIRST\n" : "", {{"gl/smaller.frag"}});
            set("tSource", source), set("uSize", source.w, source.h);
            if (!levels.empty())
                set("tCovered", covered);
            into({l.image, l.covered});
            coverAll(l.image);
            levels.push_back(l);
            source = l.image, covered = l.covered;
        }
        if (levels.empty())
            return;
        Texture smaller = levels.back().image;
        for (size_t i = levels.size() - 1; i-- > 0;) {
            const Texture filled = image(RGBA32F, levels[i].image.w, levels[i].image.h);
            use("", {{"gl/fill.frag"}});
            set("tSmaller", smaller), set("tSource", levels[i].image), set("tCovered", levels[i].covered);
            into({filled});
            coverAll(filled);
            drop(smaller);
            smaller = filled;
        }
        use("#define LAST\n", {{"gl/bytes.glsl"}, {"gl/fill.frag"}});
        set("tSmaller", smaller), set("uOrigin", slot(to).x, slot(to).y), set("uSrgb", srgb);
        into({m_out});
        cover(slot(to).x, slot(to).y, W, H, H);
        drop(smaller);
        for (Level& l : levels) {
            if (m_textures.contains(l.image.id))
                drop(l.image);
            drop(l.covered);
        }
    }

    Baked finish(const gpu::ShaderText& look) {
        const bool split = in.options.split, placed = split && in.m.mask.on;
        const bool extra = in.m.extra.what != Material::Impl::SecondLook::None, heights = in.height && in.options.height;
        // Where each image is of those read back, for the part by itself and for its variant.
        struct Places {
            size_t albedo, rough, normal, extra, height, last;   // (last: the masks; the variant's: the placement)
        } places[2]{};
        size_t images = 0;
        const auto place = [&](bool wanted) { return wanted ? images++ : 0; };
        for (int pass = 0; pass < (split ? 2 : 1); ++pass)
            places[pass] = {place(true), place(true), place(in.height), place(extra), place(heights), place(!pass || placed)};
        m_across = std::min<size_t>(images, size_t(g.maxSize) / W);
        const size_t down = (images + m_across - 1) / m_across;
        if (down * H > size_t(g.maxSize))
            throw Failed(std::format("{} images of {} x {}", images, W, H));
        m_out = image(RGBA8, int(m_across) * W, int(down) * H);
        into({m_out});
        const float none[4] = {0, 0, 0, 0};
        g.ClearBufferfv(COLOR, 0, none);

        const int band = std::min(H, 256);
        Texture drawn[4];
        for (Texture& t : drawn)
            t = image(&t == &drawn[3] && !extra ? R32F : RGBA32F, W, band);   // (the last: the placement, and what a film or a growth has)
        Texture albedo = image(RGBA16F, W, H), rough = image(RGBA16F, W, H), height = image(R32F, W, H), normal = image(RGBA16F, W, H), extras;
        if (extra)
            extras = image(RGBA16F, W, H);
        const std::vector<Part> body = {{"material.glsl", "void material_() {\n" + look.body + "}\n"}, {"gl/material.frag"}};
        for (int pass = 0; pass < (split ? 2 : 1); ++pass) {
            const Places& to = places[pass];
            for (int y = 0; y < H; y += band) {
                const int rows = std::min(band, H - y);
                use(look, body);
                set("uPass", pass), set("uFirstRow", y);
                into({drawn[0], drawn[1], drawn[2], drawn[3]});
                cover(0, 0, W, rows, rows);
                use(extra ? "#define EXTRA\n" : "", {{"gl/keep.frag"}});
                set("tAlbedo", drawn[0]), set("tRough", drawn[1]), set("tMaskHeight", drawn[2]), set("uFirstRow", y);
                if (extra) {
                    set("tPlacedExtra", drawn[3]);
                    into({albedo, rough, height, extras});
                } else
                    into({albedo, rough, height});
                cover(0, y, W, rows, rows);
                into({m_out});
                const auto bytes = [&](const Texture& from, size_t to, const char* defines, const char* shader, bool srgb) {
                    use(defines, {{"gl/bytes.glsl"}, {shader}});
                    set("tSource", from), set("uOrigin", slot(to).x, slot(to).y), set("uFirstRow", y), set("uSrgb", srgb);
                    cover(slot(to).x, slot(to).y + y, W, rows, rows);
                };
                bytes(drawn[0], to.albedo, "", "gl/bytes.frag", true);
                bytes(drawn[1], to.rough, "", "gl/bytes.frag", false);
                if (extra)
                    bytes(drawn[3], to.extra, "#define EXTRA\n", "gl/bytes.frag", false);
                if (heights)
                    bytes(drawn[2], to.height, "#define HEIGHT\n", "gl/float_bytes.frag", false);
                if (!pass)
                    bytes(drawn[2], to.last, "#define OPAQUE\n", "gl/bytes.frag", false);
                else if (placed)
                    bytes(drawn[3], to.last, "", "gl/float_bytes.frag", false);
            }
            fill(albedo, to.albedo, true);
            fill(rough, to.rough, false);
            if (extra)
                fill(extras, to.extra, false);
            if (in.height) {
                use("#define HALVES\n", {{"gl/normal.frag"}});
                set("tHeight", height);
                into({normal});
                coverAll(normal);
                use("", {{"gl/bytes.glsl"}, {"gl/normal.frag"}});
                const Slot at = slot(to.normal);
                set("tHeight", height), set("uOrigin", at.x, at.y), set("uSrgb", false);
                into({m_out});
                cover(at.x, at.y, W, H, H);
                fill(normal, to.normal, false);
            }
        }

        into({m_out});
        g.ReadBuffer(COLOR_ATTACHMENT0);
        const size_t N = size_t(W) * H, stride = size_t(m_out.w) * 4;
        std::vector<uint8_t> bytes(stride * m_out.h);
        ++s_reads;   // (the only one: all before it stays on the card)
        g.ReadPixels(0, 0, m_out.w, m_out.h, RGBA, UNSIGNED_BYTE, bytes.data());
        if (const unsigned e = g.GetError())
            throw Failed(std::format("GL error {:#x}", e));
        const auto copy = [&](size_t i, uint8_t* to) {
            for (int y = 0; y < H; ++y)
                std::memcpy(to + size_t(y) * W * 4, &bytes[(size_t(slot(i).y) + y) * stride + size_t(slot(i).x) * 4], size_t(W) * 4);
        };
        const auto image8 = [&](size_t i) {
            Image out{in.surface.width, in.surface.height, std::vector<uint8_t>(N * 4)};
            copy(i, out.rgba.data());
            return out;
        };
        const auto numbers = [&](size_t i) {
            std::vector<float> out(N);
            copy(i, reinterpret_cast<uint8_t*>(out.data()));
            return out;
        };
        Baked out;
        for (int pass = 0; pass < (split ? 2 : 1); ++pass) {
            const Places& from = places[pass];
            (pass ? out.variantAlbedo : out.albedo) = image8(from.albedo), (pass ? out.variantPbr : out.pbr) = image8(from.rough);
            if (in.height)
                (pass ? out.variantNormal : out.normal) = image8(from.normal);
            if (extra)
                (pass ? out.variantExtra : out.extra) = image8(from.extra);
            if (heights)
                (pass ? out.variantHeight : out.height) = numbers(from.height);
        }
        out.masks = image8(places[0].last);
        if (placed)
            out.placement = numbers(places[1].last);
        return out;
    }

    static constexpr int kSpare = 15;       // the texture unit nothing is drawn from
    static constexpr int kLongRows = 64;    // of a stage that looks at a lot round each texel

    Context& g;
    const Input& in;
    const int W, H;
    unsigned m_framebuffer = 0, m_attached = 0, m_program = 0;
    int m_unit = 0;
    std::set<unsigned> m_textures;
    Texture m_position, m_normal, m_uv, m_charts, m_maps, m_nodes, m_tris, m_out;
    bool m_anything = false;
    std::vector<int> m_layers;      // each map's layer, and its layer with the placement neutral (-1: 0 everywhere)
    std::vector<char> m_drawn;      // stages
    size_t m_across = 1;            // images in a row of m_out
};

} // namespace

bool Ready() { return bool(Lease()); }

bool Can(const PlannedStage& stage) {
    return stage.kind != PlannedStage::Drawn || (stage.generator->type != "flow" && stage.generator->type != "flecks");
}

std::optional<Baked> Bake(const Input& in, std::string& why) {
    const Lease context;
    if (!context)
        return std::nullopt;
    for (int i = 0; i < 100 && (*context).GetError(); ++i) {
        // (what the host left; a lost context gives an error once)
    }
    try {
        Baked out = Bakery(*context, in).bake();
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

uint64_t Bakes() { return s_bakes; }
uint64_t Reads() { return s_reads; }

} // namespace patina::gl
