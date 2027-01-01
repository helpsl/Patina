#include <patina/bake.hpp>

#include "bake_inputs.hpp"
#include "float_image.hpp"
#include "flow.hpp"
#include "generators.hpp"
#ifdef PATINA_WEBGL2
#include "gl/gl_bake.hpp"
#endif
#include "images.hpp"
#include "material_impl.hpp"
#include "plan.hpp"
#include "shared_shaders.hpp"
#include "surface.hpp"
#include "texel_shader.hpp"
#include "texelgrid.hpp"

#include <format>
#include <optional>
#include <stdexcept>

namespace patina {

using namespace detail;

namespace detail::shared {
namespace {

struct HeightNormals : SurfaceHooks {
    const std::vector<float>& heights;
    float HeightAt(uint i) const { return heights[i]; }
#include "gpu/shaders/normal.glsl"
};

} // namespace
} // namespace detail::shared

// The material's parameters with the part's overrides.
std::vector<Val> detail::ParamsOf(const Material::Impl& m, const Look& look) {
    std::vector<Val> out = m.defaults;
    for (const auto& [name, value] : look.params) {
        size_t i = 0;
        while (i < m.params.size() && m.params[i].name != name)
            ++i;
        if (i == m.params.size())
            throw std::runtime_error(m.name + " has no parameter \"" + name + "\"");
        if (value.size() != out[i].n)
            throw std::runtime_error(m.name + ": \"" + name + "\" takes " + std::to_string(out[i].n) +
                                     (out[i].n == 1 ? " value" : " values"));
        for (size_t k = 0; k < value.size(); ++k)
            out[i].v[k] = value[k];
    }
    return out;
}

StockFrame detail::StockOf(const Material::Impl& m, const std::vector<Val>& params, const Pose& pose) {
    const Val *at = &params[m.stock], *axis = at + 1, *along = at + 2, *scale = at + 3;
    auto vec = [](const Val* v) { return Vec3{v->v[0], v->v[1], v->v[2]}; };
    const Vec3 z = Normalised(vec(axis)), a = vec(along), x = Normalised(a - z * Dot(a, z)), y = Cross(z, x);
    if (!(Length(z) > 0.5f) || !(Length(x) > 0.5f) || !(scale->v[0] > 0))
        throw std::runtime_error(m.name + ": stockAxis and stockAlong must be two directions, stockScale over 0");
    StockFrame stock;
    // the part's own axes in the scene (its scale is in the metres already)
    const Vec3 rows[3] = {x, y, z};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            stock.turn[3 * r + c] = rows[r].x * pose.r[c][0] + rows[r].y * pose.r[c][1] + rows[r].z * pose.r[c][2];
    stock.scale = scale->v[0];
    stock.from = pose.t;
    stock.at = vec(at);
    return stock;
}

Vec3 detail::DirectionOf(const Material::Impl::Generator& g, const BakeOptions& options) {
    const Weathering& w = options.weathering;
    const std::array<float, 9>& r = g.partFrame ? options.partTurn : options.bodyTurn;
    const Vec3& v = g.vector;
    return g.direction == "up"     ? w.up
           : g.direction == "rain" ? w.rain
           : g.direction == "sun"  ? w.sun
                                   : Vec3{r[0] * v.x + r[1] * v.y + r[2] * v.z, r[3] * v.x + r[4] * v.y + r[5] * v.z,
                                          r[6] * v.x + r[7] * v.y + r[8] * v.z};
}

const Material::Impl& detail::MaterialOf(const Look& look) {
    return (look.material ? look.material : Material::Builtin("worn_paint"))->impl();
}

BranchOptions detail::BranchOptionsOf(const Material::Impl::Generator& g, const BakeOptions& options, const ExprContext& once) {
    const Vec3 way = g.direction.empty() ? Vec3{} : Normalised(DirectionOf(g, options));
    return {g.amount.eval(once).v[0],
            {.way = way, .least = g.sizeMin, .most = g.sizeMax, .turn = g.angle * 0.017453293f, .width = g.width, .wander = g.meander,
             .spread = g.uneven, .side = g.sideways, .jagged = g.jagged, .follow = g.follow, .splits = g.splits, .twigs = g.splits ? g.twigs : 0},
            g.imperfections ? &*g.imperfections : nullptr, g.growth ? &*g.growth : nullptr};
}

float detail::OfParams(const Expr& e, const std::vector<Val>& params) {
    ExprContext c;
    c.params = params.data();
    return e.eval(c).v[0];
}

namespace {

// A part's maps: measured, then drawn stage by stage as planned (plan.hpp). For the wear split, each map also as it is with
// the placement neutral.
class PartMaps {
public:
    PartMaps(const Mesh& mesh, const Atlas& atlas, const Pose& pose, const Material::Impl& material, const std::vector<Val>& params,
             const PointCloud& scene, const std::vector<Contact>& contacts, const BakeOptions& options, std::vector<uint32_t> images, uint64_t seed, StageTimer& timer)
      : surface(SurfaceOf(atlas, pose)), plan(PlanOf(material, options, !contacts.empty(), surface.texel)), m_mesh(mesh), m_atlas(atlas), m_pose(pose), m_scene(scene),
        m_contacts(contacts), m_options(options), m_timer(timer) {
        surface.tile = options.tile;
        surface.images = std::move(images);
        points.emplace(PointsOf(mesh, pose, surface.texel, options.clip, seed));
        timer.lap(std::format("points {}+{}", points->fine.size(), points->broad.size()));

        m_placed.params = params.data();
        m_placed.maps = &surface;
        m_placed.seed = seed;
        if (material.stock >= 0) {
            stock = StockOf(material, params, pose);
            m_placed.stock = &*stock;
        }
        neutralValues.resize(plan.maps.size());
        m_neutral = m_placed;
        m_drawn.assign(plan.stages.size(), 0);
    }
    PartMaps(const PartMaps&) = delete;   // (the contexts point into it)

    // Where its texels are on the solid, and room for its maps: what is done on the CPU needs them.
    const SurfaceMaps& traced() {
        if (!surface.chart.empty())
            return surface;
        m_timer.last = std::chrono::steady_clock::now();   // (WebGL2's stages before it have a timer of their own)
        TraceTexels(surface, m_mesh, m_atlas, m_pose);
        for (size_t i = surface.maps.size(); i < plan.maps.size(); ++i)
            surface.add(plan.maps[i]);
        for (size_t i = 0; i < plan.maps.size(); ++i) {
            const bool changes = plan.neutral[i] != PlannedStage::Same;
            if (changes)
                neutralValues[i].assign(surface.chart.size(), 0.0f), m_changing.push_back(i);
            m_neutralMaps.push_back(changes ? &neutralValues[i] : &surface.maps[i].values);
        }
        m_neutral.mapValues = m_neutralMaps.data();
        m_timer.lap(std::format("trace {}x{}", surface.width, surface.height));
        return surface;
    }

    // Those stages, but for what is drawn already.
    void draw(const std::vector<char>& which) {
        for (size_t i = 0; i < plan.stages.size(); ++i)
            if (!m_drawn[i] && which[i]) {
                traced();
                draw(plan.stages[i]);
                m_drawn[i] = 1;
                m_timer.lap(plan.stages[i].name);
            }
    }

    // What an expression reads: the part as placed, and with the placement neutral.
    const ExprContext& placed() const { return m_placed; }
    const ExprContext& neutral() const { return m_neutral; }
    // Whether the placement changes a map at this texel (else the two are the same, bit for bit).
    bool placementReaches(size_t texel) const {
        for (const size_t i : m_changing)
            if (surface.maps[i].values[texel] != neutralValues[i][texel])
                return true;
        return false;
    }

    SurfaceMaps surface;
    const BakePlan plan;
    std::optional<OwnPoints> points;
    std::optional<StockFrame> stock;
    std::vector<std::vector<float>> neutralValues;   // (empty for a map that is the same)

private:
    const Mesh& m_mesh;
    const Atlas& m_atlas;
    const Pose m_pose;
    const PointCloud& m_scene;
    const std::vector<Contact>& m_contacts;
    const BakeOptions& m_options;
    StageTimer& m_timer;
    ExprContext m_placed, m_neutral;
    std::vector<const std::vector<float>*> m_neutralMaps;
    std::vector<size_t> m_changing;   // the maps that the placement changes
    std::vector<char> m_drawn;

    void draw(const PlannedStage& stage) {
        if (stage.left)
            return;
        if (stage.kind == PlannedStage::Edges)
            return MeasureEdges(surface, *points);
        if (stage.kind == PlannedStage::BroadEdges)
            return MeasureBroadEdges(surface, *points);
        if (stage.kind == PlannedStage::Enclosure)
            return MeasureEnclosure(surface, m_scene);
        if (stage.kind == PlannedStage::Contact)
            return MeasureContacts(surface, m_contacts);
        const int first = stage.map, second = stage.map + 1;
        drawInto(stage, m_placed, m_options.intrinsic, surface.maps[first].values, stage.maps > 1 ? &surface.maps[second].values : nullptr);
        if (stage.neutral == PlannedStage::Again)
            drawInto(stage, m_neutral, true, neutralValues[first], stage.maps > 1 ? &neutralValues[second] : nullptr);
    }
    void drawInto(const PlannedStage& stage, const ExprContext& ctx, bool neutral, std::vector<float>& out, std::vector<float>* second) {
        const Material::Impl::Generator& g = *stage.generator;
        const Vec3 toward = Normalised(g.type == GeneratorType::Flow && g.direction.empty() ? m_options.weathering.up : DirectionOf(g, m_options));
        if (g.type == GeneratorType::Scratches)
            DrawScratches(surface, m_atlas, g.amount.eval(m_placed).v[0], g.density, g.width, ctx, out);
        else if (g.type == GeneratorType::Branches)
            DrawBranches(surface, m_atlas, g.density, ctx, BranchOptionsOf(g, m_options, m_placed), out, *second);
        else if (g.type == GeneratorType::Blur)
            DrawBlur(surface, g.density, ctx, g.radius, out);
        else if (g.type == GeneratorType::Flecks)
            DrawFlecks(surface, m_atlas, g.amount.eval(m_placed).v[0], g.density, ctx, g.sizeMin, g.sizeMax, g.smear,
                       neutral && stage.placed ? Vec3{} : toward, out);
        else if (g.type == GeneratorType::Flow)
            DrawFlow(surface, m_atlas, m_options.occluders, g.density, ctx,
                     {.up = g.direction.empty() ? toward : toward * -1, .seeds = g.seeds, .length = g.length, .width = g.width,
                      .meander = g.meander, .spread = g.spread},
                     out, *second);
        else if (g.type == GeneratorType::Facing)
            DrawFacing(surface, toward, g.side, out);
        else
            DrawExposure(surface, m_options.occluders, toward, g.direction == "normal", g.cone, g.reach, g.rays, out);
    }
};

// What a part's texels are, in floats. The variant (the wear split): as placed, below the placement mask.
struct TexelImages {
    std::vector<uint8_t> covered;   // by a face
    FloatImage albedo, pbr, masks, extra;
    std::vector<float> height;
    FloatImage variantAlbedo, variantPbr, variantExtra;
    std::vector<float> variantHeight;
    std::vector<float> placement;   // the placement mask's
    std::vector<uint8_t> differs;   // the variant from the rest
};
TexelImages ShadeTexels(const Material::Impl& m, const TexelShader& shader, const PartMaps& maps, const DrawnParts& parts, bool split) {
    const uint32_t W = maps.surface.width, H = maps.surface.height;
    const size_t N = size_t(W) * H;
    TexelImages out;
    out.covered.assign(N, 0);
    out.albedo.resize(N), out.pbr.resize(N), out.masks.resize(N), out.extra.resize(parts.secondLook() ? N : 0);
    out.height.assign(parts.height ? N : 0, 0.0f);
    if (split) {
        out.variantAlbedo.resize(N), out.variantPbr.resize(N), out.variantExtra.resize(parts.secondLook() ? N : 0);
        out.variantHeight.assign(parts.height ? N : 0, 0.0f), out.placement.assign(m.mask.on ? N : 0, 0.0f);
        out.differs.assign(N, 0);
    }
    ParallelRows(H, [&](uint32_t y) {
        std::vector<Val> lets(m.letCount);
        ExprContext placed = maps.placed(), neutral = maps.neutral();
        placed.samples = neutral.samples = m.samples;
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            if (maps.surface.chart[idx] < 0)
                continue;
            out.covered[idx] = 1;
            placed.index = neutral.index = idx;
            placed.position = neutral.position = FromFloat(maps.surface.position[idx]);
            placed.normal = neutral.normal = FromFloat(maps.surface.normal[idx]);
            const TexelShader::Steps along = shader.stepsAt(x, y);

            const bool reached = split && maps.placementReaches(idx);
            float placement = 0;
            float* const toPlacement = split && m.mask.on ? &placement : nullptr;
            const TexelLook own = shader.shade(split ? neutral : placed, lets.data(), along, reached ? nullptr : toPlacement);
            out.albedo[idx] = own.albedo, out.pbr[idx] = own.pbr, out.masks[idx] = own.masks;
            if (parts.height)
                out.height[idx] = own.height;
            if (parts.secondLook())
                out.extra[idx] = own.extra;
            if (!split)
                continue;
            const TexelLook variant = reached ? shader.shade(placed, lets.data(), along, toPlacement) : own;
            out.variantAlbedo[idx] = variant.albedo, out.variantPbr[idx] = variant.pbr;
            if (parts.height)
                out.variantHeight[idx] = variant.height;
            if (parts.secondLook())
                out.variantExtra[idx] = variant.extra;
            if (m.mask.on)
                out.placement[idx] = shared::Clamp01(placement);
            out.differs[idx] = reached;
        }
    });
    return out;
}

// The heights' slopes as normals: differences across each texel within its chart, one-sided at the chart's edge.
Image NormalsOf(const std::vector<float>& heights, const SurfaceMaps& surface, const Atlas& atlas, const std::vector<uint8_t>& covered) {
    const uint32_t W = surface.width, H = surface.height;
    FloatImage normal(heights.size());
    ParallelRows(H, [&](uint32_t y) {
        shared::HeightNormals from{{surface}, heights};
        for (uint32_t x = 0; x < W; ++x) {
            const uint32_t idx = y * W + x;
            const int32_t c = surface.chart[idx];
            if (c < 0)
                continue;
            const Vec3 n = from.NormalFrom(idx, {x, y}, surface.texel / atlas.charts[c].scale);
            normal[idx] = {n.x, n.y, n.z, 1};
        }
    });
    FillUncovered(normal, covered, W, H);
    return ToBytes(normal, W, H);
}

Textures ToTextures(TexelImages& images, const Material::Impl& m, const SurfaceMaps& surface, const Atlas& atlas, const DrawnParts& parts, const BakeOptions& options) {
    const uint32_t W = surface.width, H = surface.height;
    if (options.masksAsAlbedo)
        for (size_t i = 0; i < images.albedo.size(); ++i)
            if (images.covered[i])
                images.albedo[i] = {images.masks[i][0] * 0.8f, images.masks[i][1] * 0.8f, images.masks[i][2] * 0.8f, 1};
    const auto filled = [&](FloatImage& image) -> const FloatImage& {
        FillUncovered(image, images.covered, W, H);
        return image;
    };
    Textures out;
    out.albedo = ToSrgbBytes(filled(images.albedo), W, H);
    out.pbr = ToBytes(filled(images.pbr), W, H);
    out.masks = ToBytes(images.masks, W, H);
    if (parts.height)
        out.normal = NormalsOf(images.height, surface, atlas, images.covered);
    if (parts.secondLook())
        out.filmOrGrowth = ToBytes(filled(images.extra), W, H);

    // The variant, if any texel of it still differs once in 8 bits.
    if (std::find(images.differs.begin(), images.differs.end(), 1) != images.differs.end()) {
        Image albedo = ToSrgbBytes(filled(images.variantAlbedo), W, H), pbr = ToBytes(filled(images.variantPbr), W, H), normal, extra;
        if (parts.height)
            normal = NormalsOf(images.variantHeight, surface, atlas, images.covered);
        if (parts.secondLook())
            extra = ToBytes(filled(images.variantExtra), W, H);
        if (albedo.rgba != out.albedo.rgba || pbr.rgba != out.pbr.rgba || normal.rgba != out.normal.rgba || extra.rgba != out.filmOrGrowth.rgba) {
            out.variantAlbedo = std::move(albedo), out.variantPbr = std::move(pbr);
            out.variantNormal = std::move(normal), out.variantFilmOrGrowth = std::move(extra);
        }
    }
    if (parts.light)
        SeparateTransmission(out, parts.extra);
    if (options.split && m.mask.on)
        out.placementMask = HalfMask(W, H, surface.chart, surface.dist, images.placement);
    if (parts.height && options.height)
        KeepHeights(out, images.height, out.variantAlbedo.rgba.empty() ? std::vector<float>{} : images.variantHeight, images.covered, W, H);
    return out;
}

#ifdef PATINA_WEBGL2
// On the host's WebGL2 context: from the first stage it can do to the last 8 bits, read back once. None: it failed, and why.
std::optional<Textures> BakeInWebGL2(PartMaps& maps, const Material::Impl& m, const std::vector<Val>& params, const Mesh& mesh, const Atlas& atlas, const Pose& pose, const PointCloud& scene,
                                     const std::vector<Contact>& contacts, const DrawnParts& parts, const BakeOptions& options, uint64_t seed, std::string& why) {
    const std::vector<char> here = maps.plan.here(gl::Can);
    maps.draw(here);
    std::optional<gl::Baked> baked = gl::Bake({.m = m, .params = params, .surface = maps.surface, .traced = [&]() -> const SurfaceMaps& { return maps.traced(); },
                                               .mesh = mesh, .atlas = atlas, .pose = pose, .plan = maps.plan,
                                               .here = here, .neutralValues = maps.neutralValues, .points = *maps.points, .scene = scene,
                                               .contacts = contacts, .options = options, .stock = maps.stock ? &*maps.stock : nullptr,
                                               .seed = seed, .detailed = parts.detailed, .fine = parts.fine, .masked = parts.masked, .height = parts.height, .light = parts.light}, why);
    if (!baked)
        return {};
    Textures out;
    out.backend = "webgl2";
    out.albedo = std::move(baked->albedo), out.pbr = std::move(baked->pbr), out.masks = std::move(baked->masks);
    out.normal = std::move(baked->normal), out.filmOrGrowth = std::move(baked->filmOrGrowth);
    if (options.split && !(baked->variantAlbedo.rgba == out.albedo.rgba && baked->variantPbr.rgba == out.pbr.rgba &&
                           baked->variantNormal.rgba == out.normal.rgba && baked->variantFilmOrGrowth.rgba == out.filmOrGrowth.rgba)) {
        out.variantAlbedo = std::move(baked->variantAlbedo), out.variantPbr = std::move(baked->variantPbr);
        out.variantNormal = std::move(baked->variantNormal), out.variantFilmOrGrowth = std::move(baked->variantFilmOrGrowth);
    }
    if (parts.light)
        SeparateTransmission(out, parts.extra);
    if (options.split && m.mask.on)
        out.placementMask = HalfMask(atlas.width, atlas.height, baked->charts, baked->dist, baked->placement);
    if (!baked->height.empty()) {
        std::vector<uint8_t> covered;
        for (size_t i = 3; i < out.masks.rgba.size(); i += 4)
            covered.push_back(out.masks.rgba[i] != 0);
        KeepHeights(out, baked->height, out.variantAlbedo.rgba.empty() ? std::vector<float>{} : baked->variantHeight, covered, atlas.width, atlas.height);
    }
    return out;
}
#endif

} // namespace

void detail::SeparateTransmission(Textures& textures, bool hasFilmOrGrowth) {
    const auto separate = [&](Image& both, Image& light) {
        light = both;
        for (size_t i = 0; i < both.rgba.size(); i += 4) {
            uint8_t *from = &both.rgba[i], *to = &light.rgba[i];
            to[0] = from[3], to[1] = from[2], to[2] = 0, to[3] = 255;
            from[2] = 0, from[3] = 255;
        }
        if (!hasFilmOrGrowth)
            both = {};
    };
    separate(textures.filmOrGrowth, textures.transmission);
    separate(textures.variantFilmOrGrowth, textures.variantTransmission);
}

Textures Bake(const Mesh& mesh, const Atlas& atlas, const Pose& pose, const Look& look, const PointCloud& scene,
              const std::vector<Contact>& contacts, const BakeOptions& options) {
    const Material::Impl& m = MaterialOf(look);
    const std::vector<Val> params = ParamsOf(m, look);
    const DrawnParts parts = DrawnPartsOf(m, look, options);
    const uint64_t seed = Mix64(look.seed);
    StageTimer timer{options.name ? options.name : ""};
    PartMaps maps(mesh, atlas, pose, m, params, scene, contacts, options, ImageWords(m, look), seed, timer);
    std::string why;
#ifdef PATINA_WEBGL2
    if (gl::Ready() && atlas.width && atlas.height && !options.masksAsAlbedo)
        if (std::optional<Textures> out = BakeInWebGL2(maps, m, params, mesh, atlas, pose, scene, contacts, parts, options, seed, why)) {
            timer.lap("webgl2");
            return std::move(*out);
        }
#endif
    const TexelShader shader(m, params, maps.traced(), parts);
    maps.draw(maps.plan.read(shader.mapsRead()));
    TexelImages images = ShadeTexels(m, shader, maps, parts, options.split);
    timer.lap("material");
    Textures out = ToTextures(images, m, maps.surface, atlas, parts, options);
    out.fallbackReason = std::move(why);
    timer.lap("normal + 8-bit");
    return out;
}

} // namespace patina
