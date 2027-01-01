#include "generators.hpp"
#include "bands.hpp"
#include "texel_hooks.hpp"

namespace patina::detail {

namespace shared {
namespace {

struct Scratches : TexelHooks {
#include "gpu/shaders/scratches.glsl"
#include "gpu/shaders/piece.glsl"
#include "gpu/shaders/scratch_sides.glsl"
};

struct Branches : TexelHooks {
    const Most &settled, &lines;
    const std::vector<float> &flaws, &speeds;   // (empty: 0, and 1)
    float Taken(uint i) const { return max(settled.at(i), lines.at(i)); }
    float Flaw(uint i) const { return flaws.empty() ? 0 : flaws[i]; }
    float Speed(uint i) const { return speeds.empty() ? 1 : speeds[i]; }
#include "gpu/shaders/branch.glsl"
#include "gpu/shaders/branch_trace.glsl"
#include "gpu/shaders/branch_path.glsl"
#include "gpu/shaders/branch_tree.glsl"
#include "gpu/shaders/branch_walk.glsl"
#include "gpu/shaders/piece.glsl"
#include "gpu/shaders/branch_sides.glsl"
};

// (as if they started everywhere, and forked wherever they may: their lengths, which no imperfection or growth changes)
struct BranchLengths : TexelHooks {
    float Density(uint) const { return 1; }
    float Flaw(uint) const { return 1; }
    float Speed(uint) const { return 1; }
#include "gpu/shaders/branch.glsl"
#include "gpu/shaders/branch_trace.glsl"
#include "gpu/shaders/branch_path.glsl"
#include "gpu/shaders/branch_tree.glsl"
};

struct FleckDraws : TexelHooks {
    std::vector<std::atomic<uint>>& covers;
    void Cover(uint i, uint much) { covers[i].fetch_add(much, std::memory_order_relaxed); }
#include "gpu/shaders/flecks.glsl"
};

struct Open {
    const std::vector<Vec3>& ways;
    const Occluders* occluders;
    vec3 WayAt(uint k) const { return ways[k]; }
    bool Stopped(vec3 origin, vec3 way, float least, float most) const { return occluders && occluders->hit(origin, way, least, most); }
#include "gpu/shaders/exposure.glsl"
};

struct Blur : SurfaceHooks {
    const TexelGrid& grid;   // (the texels', or the squares')
    const std::vector<float>& values;
    bool many;
    CellRuns::Run run{};
    uint Bucket(ivec3 cell, uint) { return run = grid.run(cell), 0; }
    uint BucketFrom(uint) const { return static_cast<uint>(run.first); }
    uint BucketTo(uint) const { return static_cast<uint>(run.second); }
    vec4 TexelAt(uint k) const { return {grid.position(grid.texel(k)), values[grid.texel(k)]}; }
    float ValueBy(float value) const { return value; }
    vec3 PointNormalAt(uint k) const { return grid.normal(grid.texel(k)); }
    bool ForMany() const { return many; }
#include "gpu/shaders/blur.glsl"
};

struct Squares : SurfaceHooks {
    const std::vector<float>* source;
    float SourceAt(uint i) const { return source ? (*source)[i] : 0; }
#include "gpu/shaders/blur_points.glsl"
};

} // namespace
} // namespace shared

// Each texel of a chart that a piece (piece.glsl) covers some of, and how much, in 1024ths.
void EachCovered(auto& draw, const auto& p, const SurfaceMaps& surface, int face, float much, const auto& does) {
    const int right = draw.PieceTo(p.from.ax, p.from.bx, p.to.ax, p.to.bx, surface.width), bottom = draw.PieceTo(p.from.ay, p.from.by, p.to.ay, p.to.by, surface.height);
    for (int y = draw.PieceFrom(p.from.ay, p.from.by, p.to.ay, p.to.by); y <= bottom; ++y)
        for (int x = draw.PieceFrom(p.from.ax, p.from.bx, p.to.ax, p.to.bx); x <= right; ++x) {
            const uint32_t at = uint32_t(y) * surface.width + uint32_t(x);
            if (const uint32_t covers = surface.chart[at] == face ? draw.CoverOf(p, x, y, much) : 0)
                does(at, covers);
        }
}

// What was added up of each texel, as how often it is covered, to `most` 1024ths.
void CoversInto(const std::vector<std::atomic<uint32_t>>& covers, uint32_t most, std::vector<float>& out) {
    for (size_t i = 0; i < covers.size(); ++i)
        out[i] = shared::Covered(covers[i].load(std::memory_order_relaxed), most);
}

ScratchSet ScratchesOf(uint64_t seed, float amount, size_t texels, float texel, const BakeOptions::Tile& tile) {
    const uint64_t stream = Mix64(seed ^ 0x5c7a);
    const float perTexel = amount * 0.0016f * (texel * 1000) * (texel * 1000);   // strokes per texel, flat
    const uint32_t images = tile.images * tile.images;
    const float own = float(tile.pixels ? size_t(tile.pixels) * tile.pixels : texels);
    return {stream, Rng{stream}.next() * 3.14159f, static_cast<uint32_t>(std::clamp(own * perTexel * 8, 0.0f, 4e9f / float(images))) * images};
}

void DrawScratches(const SurfaceMaps& surface, const Atlas& atlas, float amount, const Expr& density,
                   float width, ExprContext context, std::vector<float>& out) {
    const size_t N = size_t(surface.width) * surface.height;
    // an empty surface (the atlas found no layout: W = H = 0, texel infinite) has nothing to
    // scratch; its stroke count would be inf * 0
    if (N == 0 || surface.chart.size() < N || atlas.charts.empty() || !std::isfinite(surface.texel))
        return;
    context.maps = &surface;
    const ScratchSet set = ScratchesOf(context.seed, amount, N, surface.texel, surface.tile);
    std::vector<std::atomic<uint32_t>> covers(N);
    ParallelBlocks(set.candidates, 4096, [&](size_t from, size_t to) {
        shared::Scratches draw{{{surface}, atlas, density, context}};
        for (size_t s = from; s < to; ++s) {
            const auto k = draw.StrokeOf(static_cast<uint32_t>(s), set.stream, set.sweep);
            if (!k.pieces)
                continue;
            auto next = draw.StrokeSides(k, 0, width);
            for (int i = 0; i < k.pieces; ++i) {
                const auto was = next;
                next = draw.StrokeSides(k, shared::Div(float(i + 1), float(k.pieces)), width);
                EachCovered(draw, shared::Scratches::Piece{was, next}, surface, k.face, k.depth,
                            [&](uint32_t at, uint32_t much) { covers[at].fetch_add(much, std::memory_order_relaxed); });
            }
        }
    });
    CoversInto(covers, 1024, out);
}

// An expression at each texel inside its face; `gutter`: and round it.
std::vector<float> ValuesOf(const SurfaceMaps& surface, const Expr& source, ExprContext context, bool gutter = true) {
    const uint32_t W = surface.width, H = surface.height;
    context.maps = &surface;
    std::vector<float> in(size_t(W) * H, 0.0f);
    ParallelRows(H, [&](uint32_t y) {
        ExprContext c = context;
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            if (surface.chart[idx] < 0 || surface.dist[idx] >= kInside)
                continue;
            c.index = idx;
            c.position = FromFloat(surface.position[idx]);
            c.normal = FromFloat(surface.normal[idx]);
            in[idx] = OverBands(source, c);
        }
    });
    if (gutter)
        FillGutter(surface, in);
    return in;
}

BranchSet BranchSetOf(uint64_t seed, const BranchOptions& o, size_t texels, float texel) {
    const int strokes = 1 + o.kind.splits + o.kind.splits * o.kind.twigs;
    const float area = float(texels) * (texel * 100) * (texel * 100);
    return {Mix64(seed ^ 0xb4a2c), static_cast<uint32_t>(std::clamp(area * o.amount, 0.0f, 4e9f / float(strokes))), strokes};
}

std::vector<BranchRun> BranchList(const SurfaceMaps& surface, const Atlas& atlas, const BranchOptions& o, const BranchSet& set, std::vector<std::array<uint32_t, 3>>& list) {
    const Expr none;
    const size_t strokes = size_t(set.trees) * set.strokes;
    std::vector<int> steps(strokes, 0);
    shared::BranchKind kind = o.kind;
    kind.follow = 0;   // (none is left out for want of an imperfection: that is known only once they are walked)
    ParallelBlocks(set.trees, 256, [&](size_t from, size_t to) {
        shared::BranchLengths of{{{surface}, atlas, none, {}}, {}};
        for (size_t s = from; s < to; ++s) {
            int* out = &steps[s * set.strokes];
            const uint64_t tree = of.TreeDraws(static_cast<uint32_t>(s), set.stream);
            const auto stem = of.StemOf(tree, kind);
            out[0] = stem.steps;
            for (int b = 0; stem.steps && b < kind.splits; ++b) {
                const uint64_t own = of.SideDraws(tree, b);
                const auto branch = of.SideOf(stem, own, b, kind.splits, kind);
                out[1 + b] = branch.steps;
                for (int c = 0; c < kind.twigs; ++c)
                    out[1 + kind.splits + b * kind.twigs + c] = of.SideOf(branch, of.SideDraws(own, c), c, kind.twigs, kind).steps;
            }
        }
    });
    // By level, and in each by the power of two their steps come to.
    const auto of = [&](size_t n) {
        const int j = static_cast<int>(n % set.strokes);
        return (j == 0 ? 0 : j <= o.kind.splits ? 1 : 2) * 32 + std::bit_width(static_cast<uint32_t>(steps[n]));
    };
    std::array<uint32_t, 97> many{};
    for (size_t n = 0; n < strokes; ++n)
        if (steps[n])
            ++many[of(n) + 1];
    std::vector<BranchRun> runs;
    for (int b = 0; b < 96; ++b) {
        if (many[b + 1])
            runs.push_back({b / 32, many[b], many[b + 1], (1 << b % 32)});
        many[b + 1] += many[b];
    }
    std::vector<uint32_t> place(strokes);
    list.resize(many[96]);
    for (size_t n = 0; n < strokes; ++n)
        if (steps[n]) {
            const int j = static_cast<int>(n % set.strokes);
            const size_t tree = n - j, leaves = j <= o.kind.splits ? tree : tree + 1 + (j - 1 - o.kind.splits) / o.kind.twigs;
            place[n] = many[of(n)]++;
            list[place[n]] = {uint32_t(n / set.strokes), uint32_t(j), place[leaves]};   // (what it leaves is before it in the tree)
        }
    return runs;
}

void DrawBranches(const SurfaceMaps& surface, const Atlas& atlas, const Expr& source, ExprContext context, const BranchOptions& o,
                  std::vector<float>& out, std::vector<float>& cover) {
    const size_t N = size_t(surface.width) * surface.height;
    if (N == 0 || surface.chart.size() < N || atlas.charts.empty() || !std::isfinite(surface.texel))
        return;
    context.maps = &surface;
    const BranchSet set = BranchSetOf(context.seed, o, N, surface.texel);
    shared::Most most(N), lines(N);
    std::vector<std::atomic<uint32_t>> covers(N);
    const shared::BranchKind& kind = o.kind;
    std::vector<int> stops(size_t(set.trees) * set.strokes);   // how many of a stroke's steps are drawn
    const std::vector<float> flaws = o.imperfections ? ValuesOf(surface, *o.imperfections, context) : std::vector<float>(),
                             speeds = o.growth ? ValuesOf(surface, *o.growth, context) : std::vector<float>();
    // Each stroke of a level, walked; what it leaves is walked once for all of them.
    const auto each = [&](int level, const auto& does) {
        ParallelBlocks(set.trees, 64, [&](size_t from, size_t to) {
            shared::Branches draw{{{surface}, atlas, source, context}, most, lines, flaws, speeds, {}};
            const auto walk = [&](const auto& k) { draw.Trace(k, kind.follow, shared::kMostLegs); };
            for (size_t s = from; s < to; ++s) {
                int* stop = &stops[s * set.strokes];
                const uint64_t tree = draw.TreeDraws(static_cast<uint32_t>(s), set.stream);
                const auto stem = draw.StemOf(tree, kind);
                if (!stem.steps)
                    continue;
                walk(stem);
                if (level == 0) {
                    does(draw, stem, stop[0], 1);
                    continue;
                }
                const auto stemNodes = std::to_array(draw.cNodes);
                for (int b = 0; b < kind.splits; ++b) {
                    const uint64_t own = draw.SideDraws(tree, b);
                    std::copy(stemNodes.begin(), stemNodes.end(), draw.cNodes);
                    const auto branch = draw.SideOf(stem, own, b, kind.splits, kind);
                    if (!branch.steps)
                        continue;
                    walk(branch);
                    if (level == 1) {
                        does(draw, branch, stop[1 + b], stop[0]);
                        continue;
                    }
                    const auto branchNodes = std::to_array(draw.cNodes);
                    for (int c = 0; stop[1 + b] && c < kind.twigs; ++c) {
                        std::copy(branchNodes.begin(), branchNodes.end(), draw.cNodes);
                        const auto twig = draw.SideOf(branch, draw.SideDraws(own, c), c, kind.twigs, kind);
                        if (!twig.steps)
                            continue;
                        walk(twig);
                        does(draw, twig, stop[1 + kind.splits + b * kind.twigs + c], stop[1 + b]);
                    }
                }
            }
        });
    };
    // The stems, the branches, the twigs.
    for (int level = 0; level < 3; ++level) {
        lines.clear();
        each(level, [&](auto& draw, const auto& k, int& stop, int left) {
            stop = !level || k.from * float(k.left) < float(left) ? draw.StepsFree(k) : 0;   // (what it leaves got that far)
            for (int i = 0; i < stop; ++i)
                lines.cover(static_cast<uint32_t>(draw.BranchTexel(k, i)), draw.EarlyAt(k, i));
        });
        each(level, [&](auto& draw, const auto& k, int& stop, int) { if (stop) stop = draw.StepsTaken(k); });
        each(level, [&](auto& draw, const auto& k, int& stop, int) {
            if (!stop)
                return;
            const float end = shared::Div(float(stop), float(k.steps));
            const auto sides = [&](int i) { return draw.SidesAt(k, shared::Div(float(i), float(k.steps)), end, kind.width); };
            auto next = sides(0);
            for (int i = 0; i < draw.BranchPieces(k, stop); ++i) {
                const auto was = next;
                next = sides(i + 1);
                const typename std::remove_reference_t<decltype(draw)>::Piece p{was, next};
                const float early = std::max(0.02f, draw.EarlyAt(k, i));
                EachCovered(draw, p, surface, k.face, 1, [&](uint32_t at, uint32_t much) { most.cover(at, early), covers[at].fetch_add(much, std::memory_order_relaxed); });
            }
        });
    }
    most.into(out);
    for (size_t i = 0; i < N; ++i)
        cover[i] = shared::Covered(covers[i].load(std::memory_order_relaxed), 2048);
}

std::vector<Vec3> RaysOf(const Vec3& direction, bool aroundNormal, float cone, int rays) {
    // A spiral of directions, evenly spread: (x, y, z) about the cone's axis z.
    const float cosCone = shared::CosTurns(cone / 360);
    const Vec3 t = shared::Aside(direction), b = Cross(direction, t);
    std::vector<Vec3> out;
    float turns = 0;
    for (int k = 0; k < rays; ++k) {
        const float f = (k + 0.5f) / rays;
        const float z = aroundNormal ? std::sqrt(1 - f) : 1 - f * (1 - cosCone);   // cosine weighted, or even in solid angle
        const float r = std::sqrt(std::max(0.0f, 1 - z * z));
        const Vec3 l{r * shared::CosTurns(turns), r * shared::SinTurns(turns), z};
        out.push_back(aroundNormal ? l : t * l.x + b * l.y + direction * l.z);
        turns += 0.381966011f;   // (the golden angle)
        turns -= std::floor(turns);
    }
    return out;
}

void DrawExposure(const SurfaceMaps& surface, const Occluders* occluders, const Vec3& direction, bool aroundNormal,
                  float cone, float reach, int rays, std::vector<float>& out) {
    const uint32_t W = surface.width, H = surface.height;
    const std::vector<Vec3> ways = RaysOf(direction, aroundNormal, cone, rays);
    // off the surface by half a texel (at least 0.3 mm), past the facets round it
    const float lift = RayLift(surface.texel);
    ParallelRows(H, [&](uint32_t y) {
        shared::Open open{ways, occluders};
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            if (surface.chart[idx] < 0)
                continue;
            out[idx] = open.Openness(FromFloat(surface.position[idx]), FromFloat(surface.normal[idx]), static_cast<uint32_t>(rays), aroundNormal, lift, reach);
        }
    });
}

void DrawFacing(const SurfaceMaps& surface, const Vec3& direction, bool side, std::vector<float>& out) {
    ParallelBlocks(out.size(), 65536, [&](size_t from, size_t to) {
        for (size_t idx = from; idx < to; ++idx)
            if (surface.chart[idx] >= 0) {
                out[idx] = shared::Facing(FromFloat(surface.normal[idx]), direction, side);
            }
    });
}

void DrawFlecks(const SurfaceMaps& surface, const Atlas& atlas, float amount, const Expr& density,
                ExprContext context, float sizeMin, float sizeMax, float smear, const Vec3& direction,
                std::vector<float>& out) {
    const uint32_t W = surface.width, H = surface.height;
    context.maps = &surface;
    std::vector<std::atomic<uint32_t>> covers(size_t(W) * H);
    ParallelRows(H, [&](uint32_t y) {
        shared::FleckDraws draw{{{surface}, atlas, density, context}, covers};
        for (uint32_t x = 0; x < W; ++x)
            draw.Flecks(y * W + x, context.seed, {amount, sizeMin, sizeMax, smear, direction});
    });
    CoversInto(covers, 1024, out);
}

BlurSquares SquaresOf(float radius, float texel, const BakeOptions::Tile& tile) {
    BlurSquares out;
    while (out.side < 64 && radius >= float(out.side * 2) * 5.999f * texel)   // (the same however the texel is rounded)
        out.side *= 2;
    // (a tile's repeat with it)
    while (tile.pixels % uint32_t(out.side))
        out.side /= 2;
    if (tile.pixels)
        out.shift = (out.side - int(tile.margin % uint32_t(out.side))) % out.side;
    out.reach = 1.5f * float(out.side - 1) * texel;
    return out;
}

BlurPoints PointsOf(const SurfaceMaps& surface, const BlurSquares& squares, const std::vector<float>* source) {
    const uint32_t W = surface.width, H = surface.height;
    shared::Squares of{{surface}, source};
    BlurPoints out;
    out.side.assign(size_t(W) * H, 0);
    std::vector<uint32_t> before(size_t(H) + 1, 0);
    ParallelRows(H, [&](uint32_t y) {
        for (uint32_t i = y * W; i < (y + 1) * W; ++i)
            if (of.InsideFace(i))
                before[y + 1] += (out.side[i] = static_cast<uint8_t>(of.SquareOf(i, squares.side, squares.shift, squares.reach))) > 0;
    });
    for (uint32_t y = 0; y < H; ++y)
        before[y + 1] += before[y];
    out.first.resize(before[H]), out.position.resize(before[H]), out.normal.resize(before[H]), out.value.resize(source ? before[H] : 0);
    ParallelRows(H, [&](uint32_t y) {
        for (uint32_t i = y * W, k = before[y]; i < (y + 1) * W; ++i) {
            if (!out.side[i])
                continue;
            const shared::Squares::BlurPoint mean = of.MeanOfSquare(i, out.side[i], squares.shift);
            out.first[k] = i, out.position[k] = {mean.at.x, mean.at.y, mean.at.z}, out.normal[k] = {mean.normal.x, mean.normal.y, mean.normal.z};
            if (source)
                out.value[k] = mean.value;
            ++k;
        }
    });
    return out;
}

void DrawBlur(const SurfaceMaps& surface, const Expr& source, ExprContext context, float radius,
              std::vector<float>& out) {
    const uint32_t W = surface.width, H = surface.height;
    context.maps = &surface;
    const std::vector<float> in = ValuesOf(surface, source, context, false);
    const float r = BlurRadius(radius, surface.texel);
    const BlurSquares squares = SquaresOf(r, surface.texel, surface.tile);
    const bool many = squares.side > 1;
    const BlurPoints points = many ? PointsOf(surface, squares, &in) : BlurPoints{};
    const TexelGrid grid = many ? TexelGrid(points.position, points.normal, r, [](size_t) { return true; }) : TexelGrid(surface, r);
    ParallelRows(H, [&](uint32_t y) {
        shared::Blur blur{{surface}, grid, many ? points.value : in, many};
        for (uint32_t x = 0; x < W; ++x)
            if (const uint32_t idx = y * W + x; blur.InsideFace(idx))
                out[idx] = blur.Blurred(blur.PositionOf(idx), blur.NormalOf(idx), in[idx], grid.perCell(), r, 0);
    });
    FillGutter(surface, out);
}

} // namespace patina::detail
