#include "prepared.hpp"
#include "images.hpp"

#include "../detail.hpp"
#include "../generators.hpp"
#include "../plan.hpp"
#include "part_data.hpp"
#include "shaders.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace patina::gpu {

using namespace detail;

namespace {

// How many 16 x 16 tiles a triangle may reach: tris.comp's and bin.comp's sums.
uint64_t TilesOf(const Mesh& mesh, const Atlas& atlas, uint32_t firstIndex) {
    float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
    for (int k = 0; k < 3; ++k) {
        const Vertex& v = mesh.vertices[mesh.indices[firstIndex + k]];
        const float at[2] = {v.uv[0] * atlas.width, v.uv[1] * atlas.height};
        for (int a = 0; a < 2; ++a)
            lo[a] = std::min(lo[a], at[a]), hi[a] = std::max(hi[a], at[a]);
    }
    const int x0 = std::max(0, int(std::floor(lo[0])) - kGutter), x1 = std::min(int(atlas.width) - 1, int(std::ceil(hi[0])) + kGutter);
    const int y0 = std::max(0, int(std::floor(lo[1])) - kGutter), y1 = std::min(int(atlas.height) - 1, int(std::ceil(hi[1])) + kGutter);
    return x0 <= x1 && y0 <= y1 ? uint64_t(x1 / 16 - x0 / 16 + 1) * uint64_t(y1 / 16 - y0 / 16 + 1) : 0;
}

void PrepareCharts(Prepared& out, const PartInput& in) {
    out.triChart.assign(in.mesh.indices.size() / 3, 0xffffffffu);
    const float texel = 1 / in.atlas.texelsPerUnit * in.pose.scale;
    for (uint32_t c = 0; c < in.atlas.charts.size(); ++c) {
        const Atlas::Chart& chart = in.atlas.charts[c];
        out.chartScale.push_back(chart.scale);
        out.chartTexel.push_back(texel / chart.scale);
        out.chartAngle.push_back(chart.angle);
        for (uint32_t i : chart.triangles) {
            out.triChart[i / 3] = c;
            out.tileTrianglePairs += TilesOf(in.mesh, in.atlas, i);
        }
    }
}

std::vector<float> AreasOf(const Mesh& mesh, const Pose& pose) {
    std::vector<Vec3> posed(mesh.vertices.size());
    for (size_t i = 0; i < posed.size(); ++i)
        posed[i] = pose.point(mesh.vertices[i].position);
    std::vector<float> out(mesh.indices.size() / 3);
    for (size_t i = 0; i < out.size(); ++i) {
        const Vec3 &a = posed[mesh.indices[3 * i]], &b = posed[mesh.indices[3 * i + 1]], &c = posed[mesh.indices[3 * i + 2]];
        out[i] = shared::AreaOf(a, b, c);
    }
    return out;
}

// What spirv_graph.cpp can't write is only this part's failure.
template <class Write>
Shader Written(const Write& write) {
    try {
        return write();
    } catch (const std::runtime_error& e) {
        throw GpuError(e.what());
    }
}

Shader WrittenInto(const Spirv& shader, const Expr& expression, const std::vector<Val>& params) {
    return Written([&] { return WriteExpression(shader.code, shader.words, expression, params); });
}

// The shader a generator's expression goes into (null: it has none).
const Spirv* ShaderOf(GeneratorType type, bool repeating) {
    switch (type) {
    case GeneratorType::Scratches: return repeating ? &kScratches_REPEAT : &kScratches;
    case GeneratorType::Flecks: return repeating ? &kFlecks_REPEAT : &kFlecks;
    case GeneratorType::Blur: return repeating ? &kSource_REPEAT : &kSource;
    case GeneratorType::Branches: return &kBranch_lines;
    case GeneratorType::Flow: return &kFlow_starts;
    case GeneratorType::Exposure:
    case GeneratorType::Facing: return nullptr;
    }
    return nullptr;
}

Prepared::Generator PrepareGenerator(const Device& device, const PartInput& in, const PlannedStage& stage, const std::vector<Val>& params) {
    const Material::Impl::Generator& gen = *stage.generator;
    ExprContext parametersOnly;
    parametersOnly.params = params.data();
    Prepared::Generator out;
    out.map = stage.map;
    out.placed = stage.placed;
    out.readsPlacement = stage.neutral != PlannedStage::Same;
    if (gen.type == GeneratorType::Branches)
        out.branches = BranchOptionsOf(gen, in.options, parametersOnly);
    if (gen.type == GeneratorType::Scratches || gen.type == GeneratorType::Flecks)
        out.amount = gen.amount.eval(parametersOnly).v[0];
    if (const Spirv* shader = ShaderOf(gen.type, in.options.tile.pixels))
        out.shader = WrittenInto(*shader, gen.density, params);
    if (gen.type == GeneratorType::Branches) {
        out.stops = WrittenInto(kBranch_stops, gen.density, params);
        out.drawn = WrittenInto(kBranch_draw, gen.density, params);
        if (gen.imperfections)
            out.flaws = WrittenInto(kSource, *gen.imperfections, params);
        if (gen.growth)
            out.speeds = WrittenInto(kSource, *gen.growth, params);
    }
    if (gen.type == GeneratorType::Flow && !device.atomics64)
        throw GpuError("no 64-bit atomics for the flow");
    return out;
}

} // namespace

Prepared Prepare(const Device& device, const PartInput& in) {
    Prepared out{.material = MaterialOf(in.look)};
    const Material::Impl& m = out.material;
    out.params = ParamsOf(m, in.look);
    PrepareCharts(out, in);
    out.triArea = AreasOf(in.mesh, in.pose);
    for (const Contact& c : in.contacts)
        out.contacts.insert(out.contacts.end(), {c.centre.x, c.centre.y, c.centre.z, c.radius, c.strength});
    out.images = ImageWords(m, in.look);

    const BakeOptions& options = in.options;
    const bool fine = in.look.detail && m.fineDetail.on;
    out.split = options.split;
    out.masked = (options.split || options.intrinsic) && m.mask.on;
    out.extra = m.extra.what != Material::Impl::SecondLook::None || in.look.transmission;
    // (bake.cpp keeps heights it isn't asked for as well: only time is lost there)
    out.hasHeight = m.hasHeight && (in.normals || options.height) && !(fine && !m.fineDetail.normals);
    out.graph = {.detailed = in.look.detail && !m.detailLayers.empty(), .fine = fine, .masked = out.masked, .height = out.hasHeight, .light = in.look.transmission};
    out.look = Written([&] {
        const Spirv& shader = options.tile.pixels ? kMaterial_REPEAT : kMaterial;
        return WriteMaterial(shader.code, shader.words, m, out.graph, out.params);
    });

    const BakePlan plan = PlanOf(m, options, !in.contacts.empty(), 1 / in.atlas.texelsPerUnit * in.pose.scale);
    out.maps = static_cast<int>(plan.maps.size());
    if (out.maps > 32)
        throw GpuError("a material of too many maps");
    const std::vector<char> read = plan.read(out.look.maps);
    bool needsRays = false;
    for (size_t s = 0; s < plan.stages.size(); ++s) {
        const PlannedStage& stage = plan.stages[s];
        for (int i = stage.map; read[s] && i < stage.map + stage.maps; ++i)
            out.readMaps |= 1u << i, out.placedMaps |= uint32_t(plan.neutral[i] != PlannedStage::Same) << i;
        if (stage.kind == PlannedStage::Drawn && !read[s])
            out.generators.push_back({.read = false});
        else if (stage.kind == PlannedStage::Drawn) {
            out.generators.push_back(PrepareGenerator(device, in, stage, out.params));
            needsRays = needsRays || stage.generator->type == GeneratorType::Flow || stage.generator->type == GeneratorType::Exposure;
        }
    }
    if (needsRays && in.reach > 0 && !device.rays) {
        Occluders occluders;
        occluders.add(in.mesh, in.pose);
        occluders.build();
        out.nodes = occluders.nodes();
        out.tris = occluders.triangles();
    }
    return out;
}

} // namespace patina::gpu
