#include "recorder.hpp"

#include "../detail.hpp"
#include "../flow.hpp"
#include "../generators.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <format>
#include <utility>

namespace patina::gpu {

using namespace detail;

namespace {

constexpr uint32_t kMostDrops = 1 << 19;   // of a flow at once
constexpr uint32_t kMostTeams = 4096;      // and where each has a group of invocations to itself (more keep a card busy by one each)
constexpr uint32_t kPointsAtOnce = 4;      // of a texel's, in one dispatch of the material
constexpr uint64_t kTexelsAtOnce = 1 << 18;   // whose points are worked out a few at a time, at least

Spirv SpirvOf(const Shader& s) { return {s.code.data(), s.code.size()}; }

} // namespace

Recorder::Recorder(Recording& recording, Device& device, const PartInput& in, const Prepared& prepared)
  : recording(recording), device(device), in(in), prepared(prepared), width(in.atlas.width), height(in.atlas.height),
    texels(uint64_t(width) * height), texel(1 / in.atlas.texelsPerUnit * in.pose.scale),
    ofTexel(std::format(" /{}", std::lround(std::log2(texel)))) { }

Outputs Recorder::record(uint64_t uploadBytes) {
    recording.begin(uploadBytes);
    uploadPart();
    allocateMaps();
    Outputs out = allocateOutputs();
    describePart();
    partAddress = partFor({});

    const uint64_t working = recording.mark();
    clear(data.flags, sizeof(FlagData) / 4);
    measure();
    recording.freeSince(working);
    generate();
    recording.freeSince(working);
    shade(out);
    writePartCopies();
    recording.end();
    return out;
}

// ---- The part

void Recorder::uploadPart() {
    static_assert(sizeof(Vertex) == 32);
    data.vertices = recording.upload(in.mesh.vertices);
    data.faceUV = recording.upload(in.atlas.faceUV);
    data.indices = recording.upload(in.mesh.indices);
    data.triChart = recording.upload(prepared.triChart);
    data.chartScale = recording.upload(prepared.chartScale);
    data.chartTexel = recording.upload(prepared.chartTexel);
    data.chartAngle = recording.upload(prepared.chartAngle);
    data.contacts = recording.upload(prepared.contacts);
    if (!prepared.images.empty())
        data.images = recording.upload(prepared.images);
    data.contactCount = static_cast<uint32_t>(in.contacts.size());
    data.triCount = static_cast<uint32_t>(in.mesh.indices.size() / 3);
}

void Recorder::allocateMaps() {
    data.tris = recording.memory(uint64_t(data.triCount) * sizeof(TriData));
    data.position = recording.memory(texels * 12);
    data.normal = recording.memory(texels * 12);
    data.uv = recording.memory(texels * 8);
    data.dist = recording.memory(texels * 4);
    data.chart = recording.memory(texels * 4);
    for (int i = 0; i < prepared.maps; ++i)
        if (prepared.readMaps >> i & 1)
            data.maps[i] = data.neutral[i] = recording.memory(texels * 4);

    // With the placement neutral, a map that reads it is 0 everywhere, or drawn again.
    for (int i = 0; i < prepared.maps; ++i)
        if (prepared.placedMaps >> i & 1)
            data.neutral[i] = 0;
    for (size_t i = 0; i < prepared.generators.size(); ++i) {
        const GeneratorType type = prepared.material.generators[i].type;
        const Prepared::Generator& stage = prepared.generators[i];
        // (a placed one is 0, but flecks keep their pattern)
        const bool again = stage.readsPlacement && (type == GeneratorType::Scratches || type == GeneratorType::Flecks || type == GeneratorType::Blur ||
                                                    ((type == GeneratorType::Flow || type == GeneratorType::Branches) && !stage.placed));
        for (int k = 0; again && k < (SecondMap(NameOf(type)) ? 2 : 1); ++k)
            data.neutral[stage.map + k] = recording.memory(texels * 4);
    }
}

Outputs Recorder::allocateOutputs() {
    const auto image = [&](uint64_t& address) {
        const Recording::Output out = recording.output(texels * 4);
        address = out.address;
        return out;
    };
    Outputs out;
    out.flags = recording.output(sizeof(FlagData));
    data.flags = out.flags.address;
    out.albedo = image(data.outAlbedo);
    out.rough = image(data.outRough);
    out.mask = image(data.outMask);
    if (prepared.hasHeight)
        out.normal = image(data.outNormal);
    if (prepared.extra)
        out.extra = image(data.outExtra);
    if (!prepared.split)
        return out;
    out.vAlbedo = image(data.outVAlbedo);
    out.vRough = image(data.outVRough);
    if (prepared.hasHeight)
        out.vNormal = image(data.outVNormal);
    if (prepared.extra)
        out.vExtra = image(data.outVExtra);
    if (prepared.material.mask.on) {
        out.halfWidth = std::max(1u, width / 2), out.halfHeight = std::max(1u, height / 2);
        out.placement = recording.output(uint64_t(out.halfWidth) * out.halfHeight * 4);
        data.outPlacement = out.placement.address;
    }
    return out;
}

void Recorder::describePart() {
    const Material::Impl& m = prepared.material;
    data.seed = Mix64(in.look.seed);
    std::memcpy(data.poseR, in.pose.r, sizeof data.poseR);
    data.poseT[0] = in.pose.t.x, data.poseT[1] = in.pose.t.y, data.poseT[2] = in.pose.t.z;
    data.poseScale = in.pose.scale;
    if (m.stock >= 0) {
        const StockFrame s = StockOf(m, prepared.params, in.pose);
        std::copy(s.turn, s.turn + 9, data.stockTurn);
        data.stockFrom[0] = s.from.x, data.stockFrom[1] = s.from.y, data.stockFrom[2] = s.from.z;
        data.stockAt[0] = s.at.x, data.stockAt[1] = s.at.y, data.stockAt[2] = s.at.z;
        data.stockScale = s.scale;
    }
    data.texel = texel;
    data.wide[0] = EdgeReach(texel).share, data.wide[1] = BroadReach(texel).share, data.wide[2] = EnclosureReach(texel).share;
    const BakeOptions::Tile& tile = in.options.tile;
    data.tile = tile.metres, data.tilePixels = tile.pixels, data.tileMargin = tile.margin, data.tileImages = tile.images, data.tileFacing = static_cast<uint32_t>(tile.facing);
    data.width = width, data.height2 = height;
    data.mapCount = static_cast<uint32_t>(prepared.maps), data.placedMaps = prepared.placedMaps;
    data.samples = static_cast<uint32_t>(m.samples), data.hasHeight = prepared.hasHeight;
    data.split = prepared.split, data.maskOn = prepared.split && m.mask.on;
}

uint64_t Recorder::partFor(const Shader& shader) {
    static_assert(sizeof(Noise) == sizeof(NoiseCall));
    PartCopy copy{nullptr, recording.upload(shader.uniforms), recording.upload(shader.noises), static_cast<uint32_t>(shader.noises.size())};
    const uint64_t at = recording.upload(sizeof(PartData), &copy.written);
    partCopies.push_back(copy);
    return at;
}

void Recorder::writePartCopies() const {
    for (const PartCopy& copy : partCopies)
        if (copy.written) {
            PartData own = data;
            own.uniforms = copy.uniforms, own.noises = copy.noises, own.noiseCount = copy.noiseCount;
            std::memcpy(copy.written, &own, sizeof own);
        }
}

// ---- Shared by the stages

void Recorder::sumBefore(const std::string& stage, uint64_t address, uint32_t count) {
    constexpr uint32_t kBlock = 512;   // (scan.comp's)
    struct Level {
        uint64_t numbers;
        uint32_t count;
        uint32_t blocks() const { return (count + kBlock - 1) / kBlock; }
    };
    const uint64_t mark = recording.mark();
    // The sums of blocks, and of blocks of those, until one block holds them all; then back down.
    std::vector<Level> levels = {{address, count}};
    while (levels.back().count > kBlock) {
        const Level level = levels.back();
        const uint64_t sums = recording.memory(uint64_t(level.blocks()) * 4);
        recording.dispatchItems(stage, kScan_SUM, with(ScanParameters{level.numbers, sums, level.count}), level.blocks(), 32);
        recording.barrier();
        levels.push_back({sums, level.blocks()});
    }
    for (size_t k = levels.size(); k-- > 0;) {
        const uint64_t sums = k + 1 < levels.size() ? levels[k + 1].numbers : 0;
        recording.dispatchItems(stage, kScan, with(ScanParameters{levels[k].numbers, sums, levels[k].count}), levels[k].blocks(), 32);
        recording.barrier();
    }
    recording.freeSince(mark);
}

void Recorder::sortByCell(const std::string& stage, const std::string& sumStage, const Spirv& counting, const Spirv& sorting, const HashParameters& by) {
    recording.dispatchItems(stage, counting, with(by), by.count);
    recording.barrier();
    sumBefore(sumStage, by.ends, by.mask + 1);
    recording.dispatchItems(stage, sorting, with(by), by.count);
    recording.barrier();
}

void Recorder::gutter(uint64_t first, uint64_t second) {
    const uint64_t mark = recording.mark();
    const uint64_t rings = recording.memory(texels * 4);
    for (uint32_t ring = 0; ring <= uint32_t(kGutter) + 1; ++ring) {
        everyTexel("gutter", kGutterFill, with(GutterParameters{rings, first, second, ring}));
        recording.barrier();
    }
    recording.freeSince(mark);
}

// ---- What is measured of the solid

void Recorder::measure() {
    const uint64_t before = recording.mark();
    findTexels();
    recording.freeSince(before);

    const auto measureRound = [&](const std::string& stage, const Spirv& shader, const Reach& reach, uint64_t seed, const PointCloud::Box& box,
                                  uint64_t first, uint64_t second) {
        if (!first)   // (nothing reads it)
            return;
        const Cloud points = cloud(reach.spacing, reach.radius, seed, box);
        recording.lap("clouds");
        everyTexel(stage + ofTexel, shader, with(NeighboursParameters{points.ends, points.points, points.normals, first, second, points.perCell, reach.radius, points.mask}));
        recording.barrier();
        recording.lap(stage);
        recording.freeSince(before);
    };
    measureRound("edges", kNeighbours, EdgeReach(texel), data.seed ^ 0x51, in.clip, data.maps[0], data.maps[1]);
    measureRound("broad edges", kNeighbours, BroadReach(texel), data.seed ^ 0x52, in.clip, data.maps[2], 0);
    measureRound("enclosure", kNeighbours_ENCLOSURE, EnclosureReach(texel), in.nearSeed, in.near, data.maps[3], 0);
    if (!data.maps[4])
        return;
    everyTexel("contacts", kContact, with(ContactParameters{data.maps[4]}));
    recording.barrier();
    recording.lap("contacts");
}

// Which triangle each texel is of: the triangles by tile of the atlas, then each texel among its tile's.
void Recorder::findTexels() {
    recording.dispatchItems("triangles", kTris, with(NoParameters{}), data.triCount);
    recording.barrier();
    const uint32_t across = (width + 15) / 16, tiles = across * ((height + 15) / 16);
    const uint64_t ends = recording.memory(uint64_t(tiles) * 4), list = recording.memory(std::max<uint64_t>(1, prepared.tileTrianglePairs) * 4);
    clear(ends, tiles);
    recording.barrier();
    recording.dispatchItems("tiles", kBin_COUNT, with(BinParameters{ends, list, across}), data.triCount);
    recording.barrier();
    sumBefore("tiles sum", ends, tiles);
    recording.dispatchItems("tiles", kBin, with(BinParameters{ends, list, across}), data.triCount);
    recording.barrier();
    recording.lap("triangles");
    everyTexel("texels", kRaster, with(RasterParameters{ends, list, across}));
    recording.barrier();
    recording.lap("texels");
}

Recorder::Cloud Recorder::cloud(float spacing, float radius, uint64_t seed, const PointCloud::Box& box) {
    const float perArea = 1 / (spacing * spacing);
    uint64_t most = 16;
    for (const float area : prepared.triArea)
        most += static_cast<uint64_t>(area * perArea) + 1;
    if (most > 1u << 30)
        throw GpuError("too many points");
    const uint32_t bound = static_cast<uint32_t>(most), buckets = std::bit_ceil(std::max(16u, bound / 4));
    Cloud out;
    out.mask = buckets - 1;
    out.perCell = shared::PerCell(radius);
    out.ends = recording.memory(uint64_t(buckets) * 4);
    out.points = recording.memory(uint64_t(bound) * 12);
    out.normals = recording.memory(uint64_t(bound) * 12);

    const uint64_t mark = recording.mark();
    const uint64_t firstOfTriangle = recording.memory(uint64_t(data.triCount + 1) * 4);
    const uint64_t points = recording.memory(uint64_t(bound) * 12), normals = recording.memory(uint64_t(bound) * 12);
    const uint64_t bounds = recording.upload(std::vector<float>{box.lo.x, box.lo.y, box.lo.z, box.hi.x, box.hi.y, box.hi.z});
    clear(firstOfTriangle, data.triCount + 1);
    clear(out.ends, buckets);
    recording.barrier();
    const Push make = with(PointsParameters{firstOfTriangle, points, normals, seed, bounds, perArea, bound});
    recording.dispatchItems("cloud count", kPoints_COUNT, make, data.triCount);
    recording.barrier();
    sumBefore("cloud sum", firstOfTriangle, data.triCount + 1);
    recording.dispatchItems("cloud points", kPoints, make, bound);
    recording.barrier();
    sortByCell("cloud hash", "cloud sum", kHash_COUNT, kHash, {out.ends, points, normals, out.points, out.normals, 0, out.perCell, bound, out.mask});
    recording.freeSince(mark);
    return out;
}

// ---- The generators' stages

void Recorder::generate() {
    const std::vector<Generator>& generators = prepared.material.generators;
    // (first: they stay for all the generators)
    for (size_t i = 0; i < generators.size(); ++i)
        if (const Generator& gen = generators[i]; prepared.generators[i].read && (gen.type == GeneratorType::Exposure || gen.type == GeneratorType::Flow) &&
                                                  !(in.options.intrinsic && Material::Impl::Placed(gen)))
            prepareRays();
    for (size_t i = 0; i < generators.size(); ++i) {
        if (!prepared.generators[i].read)
            continue;
        const uint64_t mark = recording.mark();
        draw(generators[i], prepared.generators[i]);
        recording.barrier();
        recording.lap(NameOf(generators[i].type));
        recording.freeSince(mark);
    }
}

void Recorder::draw(const Generator& gen, const Prepared::Generator& stage) {
    const uint64_t own = data.maps[stage.map], neutral = stage.readsPlacement ? data.neutral[stage.map] : 0;
    const bool leftOut = in.options.intrinsic && stage.placed;
    if (gen.type == GeneratorType::Scratches) {
        scratches(gen, stage, own, false);
        if (neutral)
            scratches(gen, stage, neutral, true);
    } else if (gen.type == GeneratorType::Flecks) {
        flecks(gen, stage, own, false, leftOut);
        if (neutral)
            flecks(gen, stage, neutral, true, stage.placed);
    } else if (gen.type == GeneratorType::Blur) {
        blur(gen, stage, own, false);
        if (neutral)
            blur(gen, stage, neutral, true);
    } else if (leftOut) {
        clear(own, texels);
        if (SecondMap(NameOf(gen.type)))
            clear(data.maps[stage.map + 1], texels);
    } else if (gen.type == GeneratorType::Branches) {
        branches(stage, own, data.maps[stage.map + 1], false);
        if (neutral)
            branches(stage, neutral, data.neutral[stage.map + 1], true);
    } else if (gen.type == GeneratorType::Flow) {
        flow(gen, stage, own, data.maps[stage.map + 1], false);
        if (neutral)
            flow(gen, stage, neutral, data.neutral[stage.map + 1], true);
    } else if (gen.type == GeneratorType::Facing)
        facing(gen, own);
    else if (gen.type == GeneratorType::Exposure)
        exposure(gen, own);
    else
        throw GpuError(std::string("a generator the shaders don't know: ") + NameOf(gen.type));
}

// The part's triangles for rays: a structure of the device's own, or the CPU's.
void Recorder::prepareRays() {
    if (rayScene || in.reach <= 0)
        return;
    if (!device.rays) {
        if (!prepared.tris.empty())
            rayScene = recording.upload(prepared.nodes), rayTris = recording.upload(prepared.tris);
        return;
    }
    const uint64_t corners = recording.memory(uint64_t(data.triCount) * 36);
    recording.dispatchItems("rays", kSoup, with(SoupParameters{corners}), data.triCount);
    recording.barrier();
    VkAccelerationStructureGeometryKHR faces{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    faces.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    faces.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    auto& triangles = faces.geometry.triangles = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR};
    triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    triangles.vertexData.deviceAddress = corners;
    triangles.vertexStride = 12;
    triangles.maxVertex = data.triCount * 3 - 1;
    triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    uint64_t bottom = 0;
    buildStructure(faces, data.triCount, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &bottom);

    VkAccelerationStructureInstanceKHR instance{};
    instance.transform.matrix[0][0] = instance.transform.matrix[1][1] = instance.transform.matrix[2][2] = 1;
    instance.mask = 0xff;
    instance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
    instance.accelerationStructureReference = bottom;
    VkAccelerationStructureGeometryKHR instances{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    instances.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    instances.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    instances.geometry.instances = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR};
    instances.geometry.instances.data.deviceAddress = recording.upload(std::vector<VkAccelerationStructureInstanceKHR>{instance});
    buildStructure(instances, 1, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &rayScene);
    recording.lap("rays' triangles");
}

void Recorder::buildStructure(const VkAccelerationStructureGeometryKHR& geometry, uint32_t count, VkAccelerationStructureTypeKHR type, uint64_t* reference) {
    VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    info.type = type;
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = 1;
    info.pGeometries = &geometry;
    VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    device.vk.GetAccelerationStructureBuildSizesKHR(device.handle, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &count, &sizes);
    const uint64_t at = recording.memory(sizes.accelerationStructureSize, 256);
    const uint64_t mark = recording.mark();
    info.scratchData.deviceAddress = recording.memory(sizes.buildScratchSize, device.scratchAlignment);
    if (recording.dry())
        *reference = at;
    else {
        recording.expectUnknown();
        info.dstAccelerationStructure = recording.structure(at, sizes.accelerationStructureSize, type, reference);
        const VkAccelerationStructureBuildRangeInfoKHR range{count, 0, 0, 0};
        const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
        device.vk.CmdBuildAccelerationStructuresKHR(recording.commands(), 1, &info, &ranges);
    }
    recording.barrier();
    recording.freeSince(mark);
}

Recorder::Cloud Recorder::gridOf(uint64_t points, uint64_t normals, float each, float radius, uint64_t values, bool withNormals) {
    const float ofCell = std::max(each, (radius / texel) * (radius / texel) / 4);
    const uint32_t count = static_cast<uint32_t>(texels), buckets = std::bit_ceil(std::max(16u, static_cast<uint32_t>(count / ofCell)));
    Cloud out;
    out.mask = buckets - 1;
    out.perCell = shared::PerCell(radius);
    out.ends = recording.memory(uint64_t(buckets) * 4);
    out.points = recording.memory(texels * sizeof(TexelPoint));
    out.normals = withNormals ? recording.memory(texels * 12) : 0;
    clear(out.ends, buckets);
    recording.barrier();
    sortByCell("grid", "grid sum", kHash_COUNT_TEXELS, kHash_TEXELS_IN,
               {out.ends, points, normals, out.points, out.normals, values, out.perCell, count, out.mask});
    return out;
}

void Recorder::keepCover(const char* stage, uint64_t covers, uint32_t most) {
    recording.barrier();
    everyTexel(stage, kCovered, with(CoveredParameters{covers, most}));
}

// The same steps as DrawScratches (generators.cpp).
void Recorder::scratches(const Generator& gen, const Prepared::Generator& stage, uint64_t to, bool neutral) {
    const ScratchSet set = ScratchesOf(data.seed, stage.amount, texels, texel, in.options.tile);
    clear(to, texels);
    recording.barrier();
    recording.dispatchItems("scratches " + prepared.material.name + ofTexel, SpirvOf(stage.shader),
                            with(stage.shader, ScratchParameters{to, set.stream, set.sweep, gen.width, set.candidates, neutral}), set.candidates, 16);
    keepCover("scratches' cover", to, 1024);
}

void Recorder::flecks(const Generator& gen, const Prepared::Generator& stage, uint64_t to, bool neutral, bool undirected) {
    const Vec3 direction = undirected ? Vec3{} : Normalised(DirectionOf(gen, in.options));
    const uint64_t kind = recording.upload(std::vector<shared::FleckKind>{{stage.amount, gen.sizeMin, gen.sizeMax, gen.smear, direction}});
    clear(to, texels);
    recording.barrier();
    everyTexel("flecks " + prepared.material.name + ofTexel, SpirvOf(stage.shader), with(stage.shader, FleckParameters{to, kind, neutral}));
    keepCover("flecks' cover", to, 1024);
}

void Recorder::blur(const Generator& gen, const Prepared::Generator& stage, uint64_t to, bool neutral) {
    const uint64_t mark = recording.mark();
    const uint64_t values = recording.memory(texels * 4);
    everyTexel("blur source " + prepared.material.name, SpirvOf(stage.shader), with(stage.shader, SourceParameters{values, neutral}));
    recording.barrier();
    const float radius = BlurRadius(gen.radius, texel);
    const BlurSquares squares = SquaresOf(radius, texel, in.options.tile);
    const bool many = squares.side > 1;
    Cloud grid;
    if (many) {
        const uint64_t points = recording.memory(texels * 12), normals = recording.memory(texels * 12), means = recording.memory(texels * 4);
        everyTexel("blur points", kBlur_points, with(BlurPointsParameters{values, points, normals, means, squares.side, squares.shift, squares.reach}));
        recording.barrier();
        grid = gridOf(points, normals, float(squares.side * squares.side), radius, means, true);
    } else
        grid = texelGrid(radius, values, true);
    recording.lap("blur grid");
    everyTexel(std::format("blur {:.4f} {}", radius / texel, squares.side), kBlur,
               with(BlurParameters{grid.ends, grid.points, grid.normals, values, to, grid.perCell, radius, grid.mask, many}));
    recording.barrier();
    gutter(to, 0);
    recording.freeSince(mark);
}

// The same steps as DrawBranches (generators.cpp).
void Recorder::branches(const Prepared::Generator& stage, uint64_t reached, uint64_t covers, bool neutral) {
    const shared::BranchKind& kind = stage.branches.kind;
    const BranchSet set = BranchSetOf(data.seed, stage.branches, texels, texel);
    clear(reached, texels);
    clear(covers, texels);
    if (!set.trees)
        return;
    BranchParameters by{};
    by.kind = recording.upload(std::vector<shared::BranchKind>{kind});
    by.stream = set.stream, by.trees = set.trees, by.neutral = neutral;
    by.reached = reached, by.covers = covers;
    by.steps = recording.memory(uint64_t(set.trees) * set.strokes * 4);
    by.lines = recording.memory(texels * 4);
    const auto drawSurface = [&](const Shader& shader) -> uint64_t {
        if (shader.code.empty())
            return 0;
        const uint64_t map = recording.memory(texels * 4);
        everyTexel("branches' surface", SpirvOf(shader), with(shader, SourceParameters{map, neutral}));
        recording.barrier();
        gutter(map, 0);
        return map;
    };
    by.flaws = drawSurface(stage.flaws);
    by.speeds = drawSurface(stage.speeds);

    const uint32_t ends[4] = {0, 1, 1u + kind.splits, uint32_t(set.strokes)};   // the stems, the branches, the twigs
    for (int level = 0; level < 3; ++level) {
        by.first = set.trees * ends[level], by.count = set.trees * (ends[level + 1] - ends[level]);
        if (!by.count)
            continue;
        clear(by.lines, texels);
        recording.barrier();
        const std::pair<const char*, const Shader*> steps[] = {{"branch lines", &stage.shader}, {"branch stops", &stage.stops}, {"branches", &stage.drawn}};
        for (const auto& [name, shader] : steps) {   // (all of the one expression, so with the first's numbers)
            recording.dispatchItems(name, SpirvOf(*shader), with(stage.shader, by), by.count, 16);
            recording.barrier();
        }
    }
    keepCover("branches' cover", covers, 2048);
}

void Recorder::flow(const Generator& gen, const Prepared::Generator& stage, uint64_t wet, uint64_t deposit, bool neutral) {
    const uint64_t mark = recording.mark();
    const Vec3 up = gen.direction.empty() ? Normalised(in.options.weathering.up) : Normalised(DirectionOf(gen, in.options)) * -1;
    const FlowReach reach = ReachOf({.width = gen.width, .spread = gen.spread}, texel);
    const shared::FlowKind drops{up, gen.seeds, gen.length, reach.trail, reach.pool, gen.meander};
    const auto hashOf = [&](float radius) {
        const Cloud c = texelGrid(radius, 0, false);
        return TexelHash{c.ends, c.points, c.perCell, radius, c.mask, 0};
    };
    std::vector<TexelHash> hashes(2, hashOf(reach.near));
    if (reach.pool > reach.near)
        hashes[1] = hashOf(reach.pool);
    const uint64_t water = recording.memory(texels * 16);
    clear(water, texels * 4);
    const uint64_t starts = recording.memory((texels + 1) * 4);
    clear(starts + texels * 4, 1);
    recording.barrier();
    const uint64_t kind = recording.upload(std::vector<shared::FlowKind>{drops});
    everyTexel("flow starts " + prepared.material.name + ofTexel, SpirvOf(stage.shader), with(stage.shader, FlowStartParameters{kind, starts, neutral}));
    recording.barrier();
    sumBefore("flow starts' sum", starts, static_cast<uint32_t>(texels + 1));
    recording.lap("flow starts");

    // As many at once as there are where the source is 1 all over, and some more; then the steps of all, a few at a time.
    double area = 0;
    for (const float a : prepared.triArea)
        area += a;
    const double expected = area * 10000 * gen.seeds;
    const uint32_t slots = static_cast<uint32_t>(std::clamp(1.25 * expected + 256, 256.0, double(kMostDrops)));
    const uint32_t most = static_cast<uint32_t>(3 * gen.length / texel) + 1;   // (MostSteps)
    const float wider = reach.near / (1.5f * texel);
    const bool teams = slots <= kMostTeams;
    const uint32_t atOnce = teams ? 24 : static_cast<uint32_t>(std::clamp(24 / (wider * wider), 4.0f, 24.0f));
    FlowStepParameters by{kind, starts, recording.upload(hashes), water, rayScene, rayTris, recording.memory(uint64_t(slots) * sizeof(shared::Drop)), slots, 0, 0, 0};
    const Spirv& steps = teams ? (device.rays ? kFlow_steps_TEAM_RAYS : kFlow_steps_TEAM) : device.rays ? kFlow_steps_RAYS : kFlow_steps;
    const auto run = [&](const std::string& name) {
        recording.dispatchItems(name, steps, with(by), slots, teams ? 1 : 64);
        recording.barrier();
    };
    for (; by.first == 0 || by.first < 1.25 * expected; by.first += slots)
        for (by.from = 0; by.from < most; by.from = by.to) {
            by.to = std::min(most, by.from + atOnce);
            run(std::format("flow {} {}{}", teams ? "teams" : "steps", std::bit_width(by.from / atOnce), ofTexel));   // (fewer and fewer have water left)
        }
    by.from = by.to = 0;
    run(teams ? "flow teams' rest" : "flow rest");
    everyTexel("dried", kDried, with(DriedParameters{water, wet, deposit}));
    recording.barrier();
    gutter(wet, deposit);
    recording.freeSince(mark);
}

void Recorder::facing(const Generator& gen, uint64_t to) {
    everyTexel("facing", kFacing, with(FacingParameters{to, Normalised(DirectionOf(gen, in.options)), gen.side}));
}

void Recorder::exposure(const Generator& gen, uint64_t to) {
    const Vec3 direction = Normalised(DirectionOf(gen, in.options));
    const bool aroundNormal = gen.direction == "normal";
    const uint64_t ways = recording.upload(RaysOf(direction, aroundNormal, gen.cone, gen.rays));
    everyTexel(std::format("exposure {}{}", gen.rays, ofTexel), device.rays && rayScene ? kExposure_RAYS : kExposure,
               with(ExposureParameters{to, rayScene, rayTris, ways, RayLift(texel), gen.reach, static_cast<uint32_t>(gen.rays), aroundNormal}), Always, 65536);
}

// ---- The look

void Recorder::shade(Outputs& out) {
    allocateLook(out);
    material();
    recording.lap("material");

    allocatePyramid();
    fill(data.albedo16, out.albedo, true, Always);
    fill(data.rough16, out.rough, false, Always);
    if (prepared.extra)
        fill(data.extra16, out.extra, false, Always);
    if (prepared.hasHeight) {
        normals(data.height, out.normal, 0, Always);
        fill(normal16, out.normal, false, Always);
    }
    recording.lap("fill");
    if (prepared.split)
        finishVariant(out);
    if (prepared.split && prepared.material.mask.on)
        finishPlacementMask(out);
}

// Coarse texels near an edge are judged at many times the points of the others (bands.glsl). All of them in one dispatch, and it
// would take as long as they do, however few texels it had: so each texel's points go over several, and only those of a part of
// the atlas at a time, for what is kept of them in between.
void Recorder::material() {
    const auto pointsOf = [&](int samples) { return samples * samples + (data.maskOn && samples > 1); };
    const int samples = static_cast<int>(data.samples);
    const uint32_t points = static_cast<uint32_t>(data.wide[0] < 1 ? 3 * pointsOf(std::max(samples, 4)) + pointsOf(samples) : pointsOf(samples));
    const std::string stage = std::format("material {} {}{}{} {}{}", prepared.material.name, prepared.graph.detailed, prepared.graph.fine,
                                          prepared.graph.masked, points, ofTexel);
    if (points <= kPointsAtOnce) {
        everyTexel(stage, SpirvOf(prepared.look), with(prepared.look, MaterialParameters{0, 0, 0, points, 0, 0}), Always, 65536);
        recording.barrier();
        return;
    }
    const uint64_t mark = recording.mark();
    const uint32_t rows = (height + 7) / 8, ofRow = width * 8, stride = data.split ? 8 : 4;
    const uint32_t atOnce = std::clamp(static_cast<uint32_t>(std::max<uint64_t>(kTexelsAtOnce, texels / 8) / ofRow), 1u, rows);
    const uint64_t kept = uint64_t(atOnce) * ofRow;
    MaterialParameters by{recording.memory(kept * stride * 16), recording.memory(kept * 4), 0, 0, 0, stride};
    const uint64_t part = partFor(prepared.look);
    for (uint32_t row = 0; row < rows; row += atOnce) {
        by.firstTexel = row * ofRow;
        for (by.from = 0; by.from < points; by.from = by.to) {
            by.to = std::min(points, by.from + kPointsAtOnce);
            recording.dispatchTexels(std::format("{} {}", stage, by.from), SpirvOf(prepared.look), PushOf(part, by), width, height, Always, 65536, row, atOnce);
            recording.barrier();
        }
    }
    recording.freeSince(mark);
}

void Recorder::allocateLook(Outputs& out) {
    data.albedo16 = recording.memory(texels * 8), data.rough16 = recording.memory(texels * 8);
    if (prepared.hasHeight)
        normal16 = recording.memory(texels * 8), data.height = recording.memory(texels * 4);
    if (prepared.extra)
        data.extra16 = recording.memory(texels * 8);
    if (prepared.split) {
        data.vAlbedo16 = recording.memory(texels * 8), data.vRough16 = recording.memory(texels * 8);
        if (prepared.hasHeight)
            data.vHeight = recording.memory(texels * 4);
        if (prepared.extra)
            data.vExtra16 = recording.memory(texels * 8);
        if (prepared.material.mask.on)
            data.placement = recording.memory(texels * 4);
    }
    if (prepared.hasHeight && in.options.height) {
        out.height = recording.outputCopyOf(data.height, texels * 4);
        if (prepared.split)
            out.vHeight = recording.outputCopyOf(data.vHeight, texels * 4);
    }
}

void Recorder::allocatePyramid() {
    uint64_t smaller = 1;
    for (uint32_t w = width, h = height; w > 1 || h > 1;)
        w = (w + 1) / 2, h = (h + 1) / 2, smaller += uint64_t(w) * h;
    pyramidCovers = recording.memory(smaller * 4), pyramid = recording.memory(smaller * 16);
}

void Recorder::halveRepeatedly(const Halved& from, bool markCovered, Condition when) {
    const Spirv* shader = from.oneNumber ? &kPyramid_ONE : &kPyramid_HALVES;
    uint32_t w = from.width, h = from.height;
    uint64_t source = from.image, covers = from.rings, texelsBefore = 0;
    while (w > 1 || h > 1) {
        const uint64_t smaller = pyramid + texelsBefore * (from.oneNumber ? 4 : 16), smallerCovers = pyramidCovers + texelsBefore * 4;
        const PyramidParameters by{source, smaller, covers, markCovered ? smallerCovers : 0, w, h};
        w = (w + 1) / 2, h = (h + 1) / 2;
        recording.dispatchTexels("smaller", *shader, with(by), w, h, when);
        recording.barrier();
        texelsBefore += uint64_t(w) * h;
        source = smaller, covers = smallerCovers;
        if (!from.oneNumber)
            shader = &kPyramid;   // (the smaller ones are of four floats, so nothing is lost on the way)
    }
}

// An image's 8 bits, with the texels no face covers filled from its smaller ones.
void Recorder::fill(uint64_t image, const Recording::Output& to, bool srgb, Condition when) {
    halveRepeatedly({image, width, height}, !coversMarked, when);
    coversMarked = true;
    everyTexel("fill", kFill, with(FillParameters{pyramid, pyramidCovers, to.address, srgb}), when);
    recording.barrier();
}

void Recorder::normals(uint64_t heights, const Recording::Output& to, uint64_t other, Condition when) {
    everyTexel("normals", kNormal, with(NormalParameters{heights, to.address, normal16, other}), when);
    recording.barrier();
}

void Recorder::only(Condition when) {
    recording.dispatch(kCondition, with(ConditionParameters{recording.indirectOf(when), static_cast<uint32_t>(when), Recording::kMostIndirect}), 1);
    recording.barrier();
}

void Recorder::finishVariant(const Outputs& out) {
    if (prepared.hasHeight) {
        only(Reached);
        normals(data.vHeight, out.vNormal, out.normal.address, Reached);
    }
    only(Differs);
    fill(data.vAlbedo16, out.vAlbedo, true, Differs);
    fill(data.vRough16, out.vRough, false, Differs);
    if (prepared.extra)
        fill(data.vExtra16, out.vExtra, false, Differs);
    if (prepared.hasHeight)
        fill(normal16, out.vNormal, false, Differs);
    recording.lap("variant");
}

void Recorder::finishPlacementMask(const Outputs& out) {
    only(Placed);
    const uint32_t w = out.halfWidth, h = out.halfHeight;
    const uint64_t half = recording.memory(uint64_t(w) * h * 4), charts = recording.memory(uint64_t(w) * h * 4), rings = recording.memory(uint64_t(w) * h * 4);
    recording.dispatchTexels("half", kHalf_mean, with(HalfParameters{half, charts, rings, 0}), w, h, Placed);
    recording.barrier();
    for (uint32_t ring = 1; ring <= 8; ++ring) {
        recording.dispatchTexels("half", kHalf_spread, with(HalfParameters{half, charts, rings, ring}), w, h, Placed);
        recording.barrier();
    }
    halveRepeatedly({half, w, h, true, rings}, true, Placed);
    recording.dispatchTexels("fill", kHalf_bytes, with(HalfBytesParameters{half, rings, pyramid, pyramidCovers, out.placement.address, w, h}), w, h, Placed);
    recording.barrier();
    recording.lap("placement mask");
}

} // namespace patina::gpu
